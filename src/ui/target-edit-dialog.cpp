#include "ui/target-edit-dialog.hpp"

#include "core/diagnostics.hpp"
#include "core/experimental-features.hpp"
#include "core/oauth-provider.hpp"
#include "ui/localized-text.hpp"
#include "ui/stream-display-text.hpp"
#include "ui/youtube-thumbnail-image.hpp"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <algorithm>
#include <QDesktopServices>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QPixmap>
#include <QScreen>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>

#include <utility>

namespace dsk {

namespace {

// Stands for the saved, hidden "?..." part of a server URL.
constexpr QLatin1StringView ServerParamsMark("?***");
constexpr int WindowsCredentialValueLimitBytes = 2560;
constexpr int TargetFormHorizontalSpacing = 12;
constexpr int TargetFormVerticalSpacing = 8;
constexpr int TargetDialogPreferredHeight = 680;

QWidget *youtubeThumbnailPicker(QWidget *parent, YouTubeThumbnail &selection, QPushButton *save = nullptr)
{
	auto *picker = new QWidget(parent);
	auto *layout = new QVBoxLayout(picker);
	layout->setContentsMargins(0, 0, 0, 0);
	auto *preview = new QLabel(picker);
	preview->setObjectName(QStringLiteral("dskYouTubeThumbnailPreview"));
	preview->setAlignment(Qt::AlignCenter);
	preview->setAccessibleName(localizedText("YouTubeThumbnail.Preview", "Thumbnail preview"));
	preview->hide();
	layout->addWidget(preview);
	auto *controls = new QHBoxLayout;
	auto *choose = new QPushButton(localizedText("YouTubeThumbnail.Choose", "Choose image"), picker);
	auto *clear = new QPushButton(localizedText("YouTubeThumbnail.Clear", "Remove selection"), picker);
	choose->setObjectName(QStringLiteral("dskYouTubeThumbnailChoose"));
	choose->setAutoDefault(false);
	clear->setObjectName(QStringLiteral("dskYouTubeThumbnailClear"));
	clear->setAutoDefault(false);
	clear->hide();
	controls->addWidget(choose);
	controls->addWidget(clear);
	controls->addStretch();
	layout->addLayout(controls);
	auto *error = new QLabel(picker);
	error->setObjectName(QStringLiteral("dskYouTubeThumbnailError"));
	error->setWordWrap(true);
	error->hide();
	layout->addWidget(error);
	if (save)
		save->setEnabled(false);
	QObject::connect(choose, &QPushButton::clicked, picker, [picker, preview, clear, error, save, &selection]() {
		const auto path = QFileDialog::getOpenFileName(picker,
			localizedText("YouTubeThumbnail.Choose", "Choose image"), {}, QStringLiteral("JPEG / PNG (*.jpg *.jpeg *.png)"));
		if (path.isEmpty())
			return;
		QFile file(path);
		YouTubeThumbnail candidate;
		if (QFileInfo(file).isFile() && file.open(QIODevice::ReadOnly) && !file.isSequential()) {
			const auto size = file.size();
			if (size > 0 && size <= MaxYouTubeThumbnailBytes) {
				auto bytes = file.read(MaxYouTubeThumbnailBytes + 1);
				if (file.error() == QFileDevice::NoError && bytes.size() == size && file.size() == size)
					candidate.bytes = std::move(bytes);
			}
		}
		const auto image = candidate.bytes.isEmpty() ? QImage{} : readYouTubeThumbnailImage(candidate.bytes, &candidate.mimeType);
		if (image.isNull() || !candidate.valid()) {
			QString message = localizedText("YouTubeThumbnail.Invalid", "Choose a readable JPEG or PNG image up to 2 MiB.");
			if (selection.valid())
				message += QLatin1Char('\n') + localizedText("YouTubeThumbnail.Kept", "The previous image shown in the preview will be used.");
			error->setText(message);
			error->show();
			return;
		}
		selection = std::move(candidate);
		preview->setPixmap(QPixmap::fromImage(image));
		preview->show();
		clear->show();
		error->hide();
		if (save)
			save->setEnabled(true);
	});
	QObject::connect(clear, &QPushButton::clicked, picker, [preview, clear, error, save, &selection]() {
		selection = {};
		preview->clear();
		preview->hide();
		clear->hide();
		error->hide();
		if (save)
			save->setEnabled(false);
	});
	return picker;
}

void configureTargetForm(QFormLayout *form)
{
	if (!form)
		return;
	form->setContentsMargins(0, 0, 0, 0);
	form->setHorizontalSpacing(TargetFormHorizontalSpacing);
	form->setVerticalSpacing(TargetFormVerticalSpacing);
	form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	form->setFormAlignment(Qt::AlignTop);
	form->setRowWrapPolicy(QFormLayout::DontWrapRows);
}

QString comboDataOr(const QComboBox *combo, const QString &fallback)
{
	if (!combo)
		return fallback;
	const QVariant data = combo->currentData();
	if (!data.isValid())
		return fallback;
	const QString value = data.toString();
	return value.isEmpty() ? fallback : value;
}

QString lineTextOrEmpty(const QLineEdit *line)
{
	return line ? line->text() : QString();
}

QString detachedString(QString value)
{
	value.detach();
	return value;
}

struct OAuthClientFields {
	QString clientId;
	QString clientSecret;
	bool parsedJson = false;
	bool droppedOversizedSecret = false;
};

QJsonObject oauthClientObjectFromJson(const QString &text)
{
	const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
	if (!document.isObject())
		return {};

	const QJsonObject root = document.object();
	const QJsonObject installed = root.value(QStringLiteral("installed")).toObject();
	if (!installed.isEmpty())
		return installed;
	const QJsonObject web = root.value(QStringLiteral("web")).toObject();
	if (!web.isEmpty())
		return web;
	return root;
}

OAuthClientFields normalizeOAuthClientFields(QString clientId, QString clientSecret)
{
	clientId = clientId.trimmed();
	clientSecret = clientSecret.trimmed();

	for (const QString &candidate : {clientId, clientSecret}) {
		if (!candidate.trimmed().startsWith(QLatin1Char('{')))
			continue;
		const QJsonObject object = oauthClientObjectFromJson(candidate);
		const QString parsedId = object.value(QStringLiteral("client_id")).toString().trimmed();
		const QString parsedSecret = object.value(QStringLiteral("client_secret")).toString().trimmed();
		if (parsedId.isEmpty() && parsedSecret.isEmpty())
			continue;
		if (!parsedId.isEmpty())
			clientId = parsedId;
		if (!parsedSecret.isEmpty())
			clientSecret = parsedSecret;
		return {detachedString(clientId), detachedString(clientSecret), true, false};
	}

	const bool oversized =
		!clientSecret.isEmpty() && clientSecret.toUtf8().size() > WindowsCredentialValueLimitBytes;
	if (oversized)
		clientSecret.clear();
	return {detachedString(clientId), detachedString(clientSecret), false, oversized};
}

bool checkedOr(const QCheckBox *box, bool fallback)
{
	return box ? box->isChecked() : fallback;
}

int spinValueOr(const QSpinBox *spin, int fallback)
{
	return spin ? spin->value() : fallback;
}

int boundedDialogHeight(QWidget *parent)
{
	QScreen *screen = parent && parent->screen() ? parent->screen() : QGuiApplication::primaryScreen();
	const int availableHeight = screen ? screen->availableGeometry().height() : 720;
	return qBound(420, availableHeight - 120, 760);
}

bool isPublisherManagedAuth(TargetAuthMode mode)
{
	return mode == TargetAuthMode::TwitchOAuth || mode == TargetAuthMode::KickOAuth;
}

QString text(const char *key, const char *englishFallback)
{
	return localizedText(key, englishFallback);
}

QString authModeDisplayName(TargetAuthMode mode)
{
	switch (mode) {
	case TargetAuthMode::ManualRtmp:
		return text("TargetEdit.ManualRtmp", "Manual RTMP");
	case TargetAuthMode::TwitchOAuth:
		return text("TargetEdit.LoginTwitch", "Log in with Twitch");
	case TargetAuthMode::YouTubeOAuth:
		return text("TargetEdit.LoginYouTube", "Log in with YouTube");
	case TargetAuthMode::KickOAuth:
		return text("TargetEdit.LoginKick", "Log in with Kick");
	}
	return targetAuthModeDisplayName(mode);
}

QString broadcastModeDisplayName(YouTubeBroadcastMode mode)
{
	return mode == YouTubeBroadcastMode::ArchiveRotation
		       ? text("TargetEdit.BroadcastArchive", "Archive rotation")
		       : text("TargetEdit.BroadcastNormal", "Normal");
}

QString sceneModeDisplayName(TargetSceneMode mode)
{
	switch (mode) {
	case TargetSceneMode::FollowObs:
		return text("TargetEdit.SceneFollowObs", "Follow OBS Program");
	case TargetSceneMode::FixedScene:
		return text("TargetEdit.SceneFixed", "Fixed OBS scene");
	case TargetSceneMode::LinkedScene:
		return text("TargetEdit.SceneLinked", "Linked OBS scenes");
	}
	return targetSceneModeDisplayName(mode);
}

QString platformDisplayName(const PlatformPreset &preset)
{
	return preset.id == QStringLiteral("custom")
		       ? text("TargetEdit.PlatformManualRtmp", "Manual RTMP")
		       : preset.displayName;
}


} // namespace

TargetEditDialog::TargetEditDialog(const PlatformPresetRegistry &platforms, QWidget *parent,
				   OAuthConnector::RequestSender youtubeRequestSender, QString youtubeReservationDirectory)
	: QDialog(parent),
	  platforms_(platforms)
{
	setWindowTitle(text("TargetEdit.Title", "Edit Destination"));
	setMinimumWidth(540);

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(10, 10, 10, 10);
	layout->setSpacing(8);

	auto *content = new QWidget(this);
	content->setObjectName(QStringLiteral("dskTargetContent"));
	auto *contentLayout = new QVBoxLayout(content);
	contentLayout->setContentsMargins(0, 0, 0, 0);
	contentLayout->setSpacing(8);
	contentLayout->setAlignment(Qt::AlignTop);

	auto *intro = new QLabel(text("TargetEdit.Intro",
				     "Configure one streaming destination."),
				 this);
	intro->setObjectName(QStringLiteral("dskTargetIntro"));
	intro->setWordWrap(true);
	intro->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	intro->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	contentLayout->addWidget(intro);

	auto *basicForm = new QFormLayout();
	basicForm->setObjectName(QStringLiteral("dskTargetBasicForm"));
	configureTargetForm(basicForm);

	name_ = new QLineEdit(this);
	name_->setPlaceholderText(text("TargetEdit.NamePlaceholder", "Example: YouTube vertical"));
	platform_ = new QComboBox(this);
	platform_->setObjectName(QStringLiteral("dskTargetPlatform"));
	for (const auto &preset : platforms_.presets())
		platform_->addItem(platformDisplayName(preset), preset.id);
	authMode_ = new QComboBox(this);
	youtubeBroadcastMode_ = new QComboBox(this);
	youtubeBroadcastMode_->setObjectName(QStringLiteral("dskYouTubeBroadcastMode"));
	youtubeBroadcastMode_->addItem(broadcastModeDisplayName(YouTubeBroadcastMode::Normal),
				       youtubeBroadcastModeToString(YouTubeBroadcastMode::Normal));
	youtubeBroadcastMode_->addItem(broadcastModeDisplayName(YouTubeBroadcastMode::ArchiveRotation),
				       youtubeBroadcastModeToString(YouTubeBroadcastMode::ArchiveRotation));
	youtubeBroadcastMode_->setToolTip(text(
		"TargetEdit.YouTubeBroadcastTooltip",
		"Archive splitting keeps the RTMP upload running and changes YouTube broadcasts every 11 hours 30 minutes."));
	youtubeStream_ = new QComboBox(this);
	youtubeStream_->setObjectName(QStringLiteral("dskYouTubeStream"));
	youtubeStream_->addItem(text("TargetEdit.YouTubeManualKey",
				     "Manual key (including single-use streams)"),
			       -1);
	youtubeStream_->setToolTip(text(
		"TargetEdit.YouTubeStreamTooltip",
		"YouTube returns reusable saved RTMP streams here. Single-use streams can still be entered in the Stream key field."));
	youtubeVerticalStream_ = new QComboBox(this);
	youtubeVerticalStream_->setObjectName(QStringLiteral("dskYouTubeVerticalStream"));
	youtubeDualHorizontalSource_ = new QComboBox(this);
	youtubeDualHorizontalSource_->setObjectName(QStringLiteral("dskYouTubeDualHorizontalSource"));
	youtubeDualHorizontalSource_->addItem(
		text("TargetEdit.YouTubeDualHorizontalMain", "OBS Main (shared output)"),
		encoderGroupToString(EncoderGroup::DskHorizontal));
	youtubeDualHorizontalSource_->addItem(
		text("TargetEdit.YouTubeDualHorizontalCanvas", "DSK Horizontal (separate scene)"),
		encoderGroupToString(EncoderGroup::DskHorizontalCanvas));
	youtubeDualHorizontalSource_->setToolTip(text(
		"TargetEdit.YouTubeDualHorizontalSourceTooltip",
		"Choose OBS Main to share compatible live OBS video. DSK Horizontal keeps its separate scene. Vertical always uses separate video."));
	youtubeDualHint_ = new QLabel(text("TargetEdit.YouTubeDualHint",
		"Set the vertical preview to Encoder in YouTube Studio and assign these two keys to the same event. "
		"Enable Auto-start in YouTube Studio before sending to go live automatically. "
		"If Auto-start is off, check both previews and start the broadcast in Studio. "
		"Archive splitting is unavailable in this mode."), this);
	youtubeDualHint_->setWordWrap(true);
	youtubeDualHint_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	authStatus_ = new QLabel(this);
	authStatus_->setTextFormat(Qt::PlainText);
	authStatus_->setObjectName(QStringLiteral("dskTargetAuthStatus"));
	authStatus_->setWordWrap(true);
	authStatus_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	authStatus_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	youtubeLegalLinks_ = new QLabel(
		text("TargetEdit.YouTubeLegalLinks",
		     "DSK reads and manages YouTube Live broadcasts and streams for this account. Before connecting, "
		     "review the <a href=\"https://dsk.dasoku.org/privacy\">DSK Privacy Policy</a>, "
		     "<a href=\"https://www.youtube.com/t/terms\">YouTube Terms of Service</a>, "
		     "<a href=\"https://policies.google.com/privacy\">Google Privacy Policy</a>, and "
		     "<a href=\"https://security.google.com/settings/security/permissions\">Google permissions</a>."),
		this);
	youtubeLegalLinks_->setObjectName(QStringLiteral("dskYouTubeLegalLinks"));
	youtubeLegalLinks_->setTextFormat(Qt::RichText);
	youtubeLegalLinks_->setTextInteractionFlags(Qt::TextBrowserInteraction);
	youtubeLegalLinks_->setOpenExternalLinks(true);
	youtubeLegalLinks_->setWordWrap(true);
	youtubeLegalLinks_->setVisible(false);
	useCustomOAuthApp_ =
		new QCheckBox(text("TargetEdit.CustomOAuth", "Use custom Google OAuth app"), this);
	useCustomOAuthApp_->setObjectName(QStringLiteral("dskUseCustomOAuthApp"));
	useCustomOAuthApp_->setToolTip(text(
		"TargetEdit.CustomOAuthTooltip",
		"Use your own Google OAuth Client ID and Client Secret instead of the DSK publisher app."));
	oauthClientId_ = new QLineEdit(this);
	oauthClientId_->setObjectName(QStringLiteral("dskOAuthClientId"));
	oauthClientId_->setPlaceholderText(text("TargetEdit.OAuthClientIdPlaceholder",
						"OAuth app Client ID"));
	oauthClientSecret_ = new QLineEdit(this);
	oauthClientSecret_->setObjectName(QStringLiteral("dskOAuthClientSecret"));
	oauthClientSecret_->setEchoMode(QLineEdit::Password);
	oauthClientSecret_->setPlaceholderText(text("TargetEdit.OAuthClientSecretPlaceholder",
						    "Optional client secret"));
	connectOAuthButton_ = new QPushButton(text("TargetEdit.Connect", "Connect"), this);
	connectOAuthButton_->setObjectName(QStringLiteral("dskConnectOAuth"));
	connect(connectOAuthButton_, &QPushButton::clicked, this, &TargetEditDialog::toggleOAuthConnection);
	refreshYouTubeStreamsButton_ =
		new QPushButton(text("TargetEdit.YouTubeRefreshStreams", "Refresh YouTube stream keys"), this);
	refreshYouTubeStreamsButton_->setObjectName(QStringLiteral("dskRefreshYouTubeStreams"));
	connect(refreshYouTubeStreamsButton_, &QPushButton::clicked, this, [this]() { refreshSavedYouTubeStreams(true); });
	reuseYouTubeTemplateButton_ = new QPushButton(text("TargetEdit.YouTubeReuse", "Prepare a reservation"), this);
	reuseYouTubeTemplateButton_->setObjectName(QStringLiteral("dskYouTubeReuseTemplate"));
	connect(reuseYouTubeTemplateButton_, &QPushButton::clicked, this, &TargetEditDialog::prepareYouTubeTemplate);
	oauthConnector_ = new OAuthConnector(this, std::move(youtubeRequestSender), std::move(youtubeReservationDirectory));
	connect(oauthConnector_, &OAuthConnector::finished, this, &TargetEditDialog::handleOAuthFinished);
	connect(oauthConnector_, &OAuthConnector::youtubeTemplateReady, this, &TargetEditDialog::confirmYouTubeTemplate);
	connect(oauthConnector_, &OAuthConnector::youtubeTemplateFinished, this, &TargetEditDialog::showYouTubeTemplateResult);
	platformHint_ = new QLabel(this);
	platformHint_->setObjectName(QStringLiteral("dskPlatformHint"));
	platformHint_->setWordWrap(true);
	platformHint_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	platformHint_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);

	server_ = new QLineEdit(this);
	server_->setObjectName(QStringLiteral("dskTargetServer"));
	server_->setPlaceholderText(text("TargetEdit.ServerPlaceholder",
					 "rtmp:// or rtmps:// server URL"));
	presetServerButton_ = new QPushButton(text("TargetEdit.UsePreset", "Use preset"), this);
	presetServerButton_->setObjectName(QStringLiteral("dskUsePresetServer"));
	connect(presetServerButton_, &QPushButton::clicked, this, &TargetEditDialog::usePresetServer);
	auto *serverRow = new QHBoxLayout();
	serverRow->setContentsMargins(0, 0, 0, 0);
	serverRow->addWidget(server_, 1);
	serverRow->addWidget(presetServerButton_);

	streamKey_ = new QLineEdit(this);
	streamKey_->setObjectName(QStringLiteral("dskTargetStreamKey"));
	streamKey_->setEchoMode(QLineEdit::Password);
	streamKey_->setPlaceholderText(text("TargetEdit.StreamKeyPlaceholder", "Enter stream key"));
	showStreamKey_ = new QCheckBox(text("TargetEdit.ShowKey", "Show key"), this);
	showStreamKey_->setObjectName(QStringLiteral("dskShowStreamKey"));
	connect(showStreamKey_, &QCheckBox::toggled, this, &TargetEditDialog::updateStreamKeyVisibility);
	auto *keyRow = new QHBoxLayout();
	keyRow->setContentsMargins(0, 0, 0, 0);
	keyRow->addWidget(streamKey_, 1);
	keyRow->addWidget(showStreamKey_);

	encoderGroup_ = new QComboBox(this);
	encoderGroup_->setObjectName(QStringLiteral("dskOutputDirection"));
	encoderGroup_->addItem(text("TargetEdit.OutputMain", "OBS Main"),
			      encoderGroupToString(EncoderGroup::DskHorizontal));
	encoderGroup_->addItem(text("TargetEdit.OutputHorizontalCanvas", "DSK Horizontal (16:9)"),
			      encoderGroupToString(EncoderGroup::DskHorizontalCanvas));
	encoderGroup_->addItem(text("TargetEdit.OutputVertical", "Vertical (9:16)"),
			      encoderGroupToString(EncoderGroup::DskVertical));

	videoEncoder_ = new QComboBox(this);
	videoEncoder_->setObjectName(QStringLiteral("dskTargetVideoEncoder"));
	videoEncoder_->addItem(text("TargetEdit.AutoEncoder", "Auto (recommended - H.264)"), QString());
	videoEncoder_->addItem("NVIDIA NVENC H.264", QStringLiteral("obs_nvenc_h264_tex"));
	videoEncoder_->addItem("NVIDIA NVENC HEVC", QStringLiteral("obs_nvenc_hevc_tex"));
	videoEncoder_->addItem("NVIDIA NVENC H.264 (fallback)", QStringLiteral("ffmpeg_nvenc"));
	videoEncoder_->addItem("AMD AMF H.264", QStringLiteral("h264_texture_amf"));
	videoEncoder_->addItem("Intel QSV H.264", QStringLiteral("obs_qsv11_v2"));
	videoEncoder_->addItem("x264 (CPU)", QStringLiteral("obs_x264"));
	videoEncoder_->setToolTip(text(
		"TargetEdit.AutoEncoderTooltip",
		"With sharing on, OBS Main reuses compatible live OBS video. Otherwise Auto chooses a separate DSK encoder for H.264. Vertical always uses separate video."));

	sceneMode_ = new QComboBox(this);
	sceneMode_->addItem(sceneModeDisplayName(TargetSceneMode::FollowObs),
			   targetSceneModeToString(TargetSceneMode::FollowObs));
	sceneMode_->addItem(sceneModeDisplayName(TargetSceneMode::FixedScene),
			   targetSceneModeToString(TargetSceneMode::FixedScene));
	sceneMode_->addItem(sceneModeDisplayName(TargetSceneMode::LinkedScene),
			   targetSceneModeToString(TargetSceneMode::LinkedScene));
	sceneMode_->setToolTip(text(
		"TargetEdit.SceneRoutingTooltip",
		"Choose whether this DSK output follows OBS Program or uses a separate OBS scene."));
	sceneName_ = new QLineEdit(this);
	sceneName_->setPlaceholderText(text(
		"TargetEdit.ScenePlaceholder",
		"OBS scene name for Fixed mode, or fallback scene for Linked mode"));

	useSharedEncoder_ = new QCheckBox(
		text("TargetEdit.ShareEncoder", "Share video encoder when compatible"), this);
	autoStartWithObs_ = new QCheckBox(
		text("TargetEdit.AutoStartObs", "Start this destination when OBS starts streaming"), this);
	autoStopWithObs_ = new QCheckBox(
		text("TargetEdit.AutoStopObs", "Stop this destination when OBS stops streaming"), this);
	reconnectEnabled_ =
		new QCheckBox(text("TargetEdit.AutoReconnect", "Auto reconnect"), this);

	reconnectMaxRetries_ = new QSpinBox(this);
	reconnectMaxRetries_->setRange(0, 100);
	reconnectMaxRetries_->setSuffix(text("TargetEdit.ReconnectRetrySuffix", " retries"));
	reconnectDelaySeconds_ = new QSpinBox(this);
	reconnectDelaySeconds_->setRange(1, 60);
	reconnectDelaySeconds_->setSuffix(text("TargetEdit.SecondsSuffix", " sec"));
	videoBitrateKbps_ = new QSpinBox(this);
	videoBitrateKbps_->setRange(0, 100000);
	videoBitrateKbps_->setSingleStep(500);
	videoBitrateKbps_->setSuffix(text("TargetEdit.KbpsSuffix", " kbps"));
	videoBitrateKbps_->setSpecialValueText(text("TargetEdit.DefaultValue", "Default"));
	audioBitrateKbps_ = new QSpinBox(this);
	audioBitrateKbps_->setRange(0, 1024);
	audioBitrateKbps_->setSingleStep(32);
	audioBitrateKbps_->setSuffix(text("TargetEdit.KbpsSuffix", " kbps"));
	audioBitrateKbps_->setSpecialValueText(text("TargetEdit.DefaultValue", "Default"));
	keyframeSeconds_ = new QSpinBox(this);
	keyframeSeconds_->setRange(1, 10);
	keyframeSeconds_->setSuffix(text("TargetEdit.SecondsSuffix", " sec"));

	enabled_ =
		new QCheckBox(text("TargetEdit.AllowBulk", "Allow automatic and bulk starts"), this);
	enabled_->setObjectName(QStringLiteral("dskAllowBulk"));
	enabled_->setToolTip(text(
		"TargetEdit.AllowBulkTooltip",
		"Controls Start All and OBS-linked automatic starts. Individual Start remains available."));
	startWithAll_ =
		new QCheckBox(text("TargetEdit.IncludeStartAll", "Include in Start All"), this);
	startWithAll_->setToolTip(text(
		"TargetEdit.IncludeStartAllTooltip",
		"When enabled, DSK Streaming includes this destination in Start All."));
	enabled_->setChecked(true);
	startWithAll_->setChecked(true);
	useSharedEncoder_->setChecked(true);
	autoStartWithObs_->setChecked(false);
	autoStopWithObs_->setChecked(true);
	reconnectEnabled_->setChecked(true);
	reconnectMaxRetries_->setValue(20);
	reconnectDelaySeconds_->setValue(2);
	keyframeSeconds_->setValue(2);

	connect(platform_, &QComboBox::currentIndexChanged, this, &TargetEditDialog::applyPlatformDefaults);
	connect(platform_, &QComboBox::currentIndexChanged, this, &TargetEditDialog::updateAuthModes);
	connect(platform_, &QComboBox::currentIndexChanged, this, &TargetEditDialog::updatePlatformHint);
	connect(authMode_, &QComboBox::currentIndexChanged, this, &TargetEditDialog::updatePlatformHint);
	connect(youtubeBroadcastMode_, &QComboBox::currentIndexChanged, this, [this]() {
		youtubeBroadcastModeValue_ = comboDataOr(
			youtubeBroadcastMode_, youtubeBroadcastModeToString(YouTubeBroadcastMode::Normal));
	});
	connect(youtubeStream_, &QComboBox::currentIndexChanged, this, &TargetEditDialog::applySelectedYouTubeStream);
	const auto selectVertical = [this](int) {
		youtubeReselectVertical_ = false;
		updatePlatformHint();
	};
	connect(youtubeVerticalStream_, &QComboBox::currentIndexChanged, this, selectVertical);
	// Activating the already highlighted "keep saved" entry is also an explicit choice.
	connect(youtubeVerticalStream_, &QComboBox::activated, this, selectVertical);
	connect(useCustomOAuthApp_, &QCheckBox::toggled, this, &TargetEditDialog::updatePlatformHint);
	connect(useCustomOAuthApp_, &QCheckBox::toggled, this, [this](bool checked) {
		if (checked && advancedSettingsToggle_)
			advancedSettingsToggle_->setChecked(true);
	});
	connect(oauthClientId_, &QLineEdit::textChanged, this, &TargetEditDialog::updatePlatformHint);
	connect(name_, &QLineEdit::textChanged, this, [this](const QString &text) {
		nameValue_ = text.trimmed();
	});
	connect(platform_, &QComboBox::currentIndexChanged, this, [this]() {
		platformIdValue_ = comboDataOr(platform_, QStringLiteral("custom"));
	});
	connect(authMode_, &QComboBox::currentIndexChanged, this, [this]() {
		authModeValue_ = comboDataOr(authMode_, targetAuthModeToString(TargetAuthMode::ManualRtmp));
	});
	connect(oauthClientId_, &QLineEdit::textChanged, this, [this](const QString &text) {
		oauthClientIdValue_ = text.trimmed();
	});
	connect(oauthClientSecret_, &QLineEdit::textChanged, this, [this](const QString &text) {
		oauthClientSecretValue_ = text;
	});
	connect(server_, &QLineEdit::textChanged, this, [this](const QString &text) {
		serverUrlValue_ = text.trimmed();
		updateKeyHint();
	});
	connect(server_, &QLineEdit::textEdited, this, [this]() {
		serverFollowsPlatform_ = false;
	});
	connect(streamKey_, &QLineEdit::textChanged, this, [this](const QString &text) {
		streamKeyValue_ = text;
	});
	connect(streamKey_, &QLineEdit::textEdited, this, [this]() {
		if (youtubeStream_ && youtubeStream_->currentIndex() > 0) {
			const QSignalBlocker blocker(youtubeStream_);
			youtubeStream_->setCurrentIndex(0);
		}
	});
	connect(encoderGroup_, &QComboBox::currentIndexChanged, this, [this]() {
		encoderGroupValue_ = comboDataOr(encoderGroup_, encoderGroupToString(EncoderGroup::DskHorizontal));
		updatePlatformHint();
	});
	connect(videoEncoder_, &QComboBox::currentIndexChanged, this, [this]() {
		videoEncoderId_ = comboDataOr(videoEncoder_, QString());
	});
	connect(sceneMode_, &QComboBox::currentIndexChanged, this, [this]() {
		sceneModeValue_ = comboDataOr(sceneMode_, targetSceneModeToString(TargetSceneMode::FollowObs));
	});
	connect(sceneName_, &QLineEdit::textChanged, this, [this](const QString &text) {
		sceneNameValue_ = text.trimmed();
	});
	connect(useSharedEncoder_, &QCheckBox::toggled, this, [this](bool checked) { useSharedEncoderValue_ = checked; });
	connect(autoStartWithObs_, &QCheckBox::toggled, this, [this](bool checked) { autoStartWithObsValue_ = checked; });
	connect(autoStopWithObs_, &QCheckBox::toggled, this, [this](bool checked) { autoStopWithObsValue_ = checked; });
	connect(enabled_, &QCheckBox::toggled, startWithAll_, &QCheckBox::setEnabled);
	connect(enabled_, &QCheckBox::toggled, autoStartWithObs_, &QCheckBox::setEnabled);
	connect(reconnectEnabled_, &QCheckBox::toggled, this, [this](bool checked) {
		reconnectEnabledValue_ = checked;
		reconnectMaxRetries_->setEnabled(checked);
		reconnectDelaySeconds_->setEnabled(checked);
	});
	connect(reconnectMaxRetries_, &QSpinBox::valueChanged, this, [this](int value) { reconnectMaxRetriesValue_ = value; });
	connect(reconnectDelaySeconds_, &QSpinBox::valueChanged, this, [this](int value) { reconnectDelaySecondsValue_ = value; });
	connect(videoBitrateKbps_, &QSpinBox::valueChanged, this, [this](int value) { videoBitrateKbpsValue_ = value; });
	connect(audioBitrateKbps_, &QSpinBox::valueChanged, this, [this](int value) { audioBitrateKbpsValue_ = value; });
	connect(keyframeSeconds_, &QSpinBox::valueChanged, this, [this](int value) { keyframeSecondsValue_ = value; });
	connect(enabled_, &QCheckBox::toggled, this, [this](bool checked) { enabledValue_ = checked; });
	connect(startWithAll_, &QCheckBox::toggled, this, [this](bool checked) { startWithAllValue_ = checked; });

	auto *connectionRow = new QHBoxLayout();
	connectionRow->setContentsMargins(0, 0, 0, 0);
	connectionRow->addWidget(authMode_, 1);
	connectionRow->addWidget(connectOAuthButton_);

	basicForm->addRow(text("TargetEdit.Name", "Destination name"), name_);
	basicForm->addRow(text("TargetEdit.Platform", "Platform"), platform_);
	basicForm->addRow(text("TargetEdit.Connection", "Connection"), connectionRow);
	basicForm->addRow(text("TargetEdit.OutputMode", "Output direction"), encoderGroup_);
	basicForm->addRow(text("TargetEdit.YouTubeDualHorizontalSource", "Horizontal video source"), youtubeDualHorizontalSource_);
	youtubeDualHorizontalSourceLabel_ = basicForm->labelForField(youtubeDualHorizontalSource_);
	basicForm->addRow(text("TargetEdit.YouTubeBroadcast", "YouTube broadcast"),
			  youtubeBroadcastMode_);
	youtubeBroadcastModeLabel_ = basicForm->labelForField(youtubeBroadcastMode_);
	basicForm->addRow(text("TargetEdit.YouTubeStream", "YouTube stream"), youtubeStream_);
	youtubeStreamLabel_ = basicForm->labelForField(youtubeStream_);
	basicForm->addRow(text("TargetEdit.YouTubeVerticalStream", "Vertical YouTube stream"), youtubeVerticalStream_);
	youtubeVerticalStreamLabel_ = basicForm->labelForField(youtubeVerticalStream_);
	basicForm->addRow(refreshYouTubeStreamsButton_);
	basicForm->addRow(reuseYouTubeTemplateButton_);
	basicForm->addRow(youtubeDualHint_);
	basicForm->addRow(authStatus_);
	basicForm->addRow(youtubeLegalLinks_);
	basicForm->addRow(platformHint_);
	basicForm->addRow(text("TargetEdit.Server", "Server"), serverRow);
	basicForm->addRow(text("TargetEdit.StreamKey", "Stream key"), keyRow);
	basicForm->addRow(QString(), startWithAll_);
	contentLayout->addLayout(basicForm);

	advancedSettingsToggle_ = new QToolButton(content);
	advancedSettingsToggle_->setObjectName(QStringLiteral("dskAdvancedSettingsToggle"));
	advancedSettingsToggle_->setText(text("TargetEdit.Advanced", "Advanced settings"));
	advancedSettingsToggle_->setCheckable(true);
	advancedSettingsToggle_->setChecked(false);
	advancedSettingsToggle_->setArrowType(Qt::RightArrow);
	advancedSettingsToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	contentLayout->addWidget(advancedSettingsToggle_);

	advancedSettingsPanel_ = new QWidget(content);
	advancedSettingsPanel_->setObjectName(QStringLiteral("dskAdvancedSettingsPanel"));
	auto *advancedForm = new QFormLayout(advancedSettingsPanel_);
	advancedForm->setObjectName(QStringLiteral("dskTargetAdvancedForm"));
	configureTargetForm(advancedForm);
	advancedForm->addRow(QString(), useCustomOAuthApp_);
	advancedForm->addRow(text("TargetEdit.OAuthClientId", "OAuth Client ID"), oauthClientId_);
	oauthClientIdLabel_ = advancedForm->labelForField(oauthClientId_);
	advancedForm->addRow(text("TargetEdit.OAuthClientSecret", "OAuth Client Secret"),
			     oauthClientSecret_);
	oauthClientSecretLabel_ = advancedForm->labelForField(oauthClientSecret_);
	advancedForm->addRow(text("TargetEdit.VideoEncoder", "Video encoder"), videoEncoder_);
	advancedForm->addRow(text("TargetEdit.SceneRouting", "Scene routing"), sceneMode_);
	advancedForm->addRow(text("TargetEdit.Scene", "Scene"), sceneName_);
	const bool showExperimentalSceneRouting = experimentalSceneRoutingEnabled();
	advancedForm->setRowVisible(sceneMode_, showExperimentalSceneRouting);
	advancedForm->setRowVisible(sceneName_, showExperimentalSceneRouting);
	advancedForm->addRow(QString(), useSharedEncoder_);
	advancedForm->addRow(QString(), enabled_);
	advancedForm->addRow(QString(), autoStartWithObs_);
	advancedForm->addRow(QString(), autoStopWithObs_);
	advancedForm->addRow(QString(), reconnectEnabled_);
	advancedForm->addRow(text("TargetEdit.ReconnectRetries", "Reconnect retries"),
			     reconnectMaxRetries_);
	advancedForm->addRow(text("TargetEdit.ReconnectDelay", "Reconnect delay"),
			     reconnectDelaySeconds_);
	advancedForm->addRow(text("TargetEdit.VideoBitrate", "Video bitrate"),
			     videoBitrateKbps_);
	advancedForm->addRow(text("TargetEdit.AudioBitrate", "Audio bitrate"),
			     audioBitrateKbps_);
	advancedForm->addRow(text("TargetEdit.Keyframe", "Keyframe interval"),
			     keyframeSeconds_);
	advancedSettingsPanel_->setVisible(false);
	contentLayout->addWidget(advancedSettingsPanel_);
	connect(advancedSettingsToggle_, &QToolButton::toggled, this, [this](bool expanded) {
		advancedSettingsPanel_->setVisible(expanded);
		advancedSettingsToggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
	});

	auto *scrollArea = new QScrollArea(this);
	scrollArea->setObjectName(QStringLiteral("dskTargetScrollArea"));
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scrollArea->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	scrollArea->setWidget(content);
	const int dialogHeight = boundedDialogHeight(parent);
	scrollArea->setMaximumHeight(qMax(280, dialogHeight - 96));
	layout->addWidget(scrollArea, 1);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
	saveButton_ = buttons->button(QDialogButtonBox::Ok);
	saveButton_->setText(text("TargetEdit.Save", "Save"));
	if (auto *cancelButton = buttons->button(QDialogButtonBox::Cancel))
		cancelButton->setText(text("TargetEdit.Cancel", "Cancel"));
	connect(buttons, &QDialogButtonBox::accepted, this, &TargetEditDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

	auto *line = new QFrame(this);
	line->setFrameShape(QFrame::HLine);
	layout->addWidget(line);
	layout->addWidget(buttons);
	resize(qMax(620, minimumWidth()), qMin(dialogHeight, TargetDialogPreferredHeight));
}

void TargetEditDialog::setTarget(const OutputTarget &target)
{
	loading_ = true;
	savedVerticalServer_ = target.youtubeVerticalServer.isEmpty() ? target.recoveryVerticalServer : target.youtubeVerticalServer;
	savedVerticalKey_ = target.youtubeVerticalKey;
	savedVerticalKeyRef_ = target.youtubeVerticalKeyRef;
	resetYouTubeStreamOptions();
	youtubeReselectKey_ = false;
	targetId_ = target.id;
	authAccountName_ = target.authAccountName;
	authCredentialRef_ = target.authCredentialRef;
	// Never show the secret part of a server URL again. The mark means "keep the saved one".
	savedKeyServer_ = target.serverUrl.trimmed();
	if (target.serverParams && !savedKeyServer_.isEmpty())
		savedKeyServer_ += ServerParamsMark;
	loadedServerParams_ = serverParamsOnly(target.streamKey);
	loadedStreamKey_ = streamKeyOnly(target.streamKey).trimmed();
	oauthClientSecretRef_ = target.oauthClientSecretRef;
	oauthRefreshToken_ = target.oauthRefreshToken;
	oauthRefreshTokenRef_ = target.oauthRefreshTokenRef;
	oauthClientIdValue_ = target.oauthClientId.trimmed();
	loadedOAuthClientId_ = target.oauthClientId.trimmed();
	oauthClientSecretValue_ = target.oauthClientSecret;
	useCustomOAuthApp_->setChecked(!target.oauthClientId.trimmed().isEmpty() ||
				      !target.oauthClientSecret.trimmed().isEmpty() ||
				      !target.oauthClientSecretRef.trimmed().isEmpty());
	if (advancedSettingsToggle_)
		advancedSettingsToggle_->setChecked(useCustomOAuthApp_->isChecked());
	oauthClientId_->setText(target.oauthClientId);
	oauthClientSecret_->setText(target.oauthClientSecret);
	videoEncoderId_ = target.videoEncoderId;
	const int videoEncoderIndex = videoEncoder_->findData(videoEncoderId_);
	if (videoEncoderIndex < 0 && !videoEncoderId_.trimmed().isEmpty())
		videoEncoder_->addItem(text("TargetEdit.CustomEncoder", "Custom: %1").arg(videoEncoderId_),
				      videoEncoderId_);
	videoEncoder_->setCurrentIndex(videoEncoder_->findData(videoEncoderId_));
	audioEncoderId_ = target.audioEncoderId;
	sceneModeValue_ = targetSceneModeToString(target.sceneMode);
	const int sceneModeIndex = sceneMode_->findData(sceneModeValue_);
	sceneMode_->setCurrentIndex(sceneModeIndex >= 0 ? sceneModeIndex : 0);
	sceneModeValue_ = comboDataOr(sceneMode_, targetSceneModeToString(TargetSceneMode::FollowObs));
	sceneNameValue_ = target.sceneName.trimmed();
	sceneUuidValue_ = target.sceneUuid.trimmed();
	sceneName_->setText(target.sceneName);
	sceneRoutesValue_ = target.sceneRoutes;
	targetState_ = target.state;
	loadedAuthMode_ = target.authMode;
	loadedInactiveYouTube_ = !target.enabled && target.authMode == TargetAuthMode::YouTubeOAuth;
	connectedAuthMode_ = TargetAuthMode::ManualRtmp;
	oauthConnectedThisEdit_ = false;
	disconnectedMode_ = TargetAuthMode::ManualRtmp;
	lastError_ = target.lastError;
	nameValue_ = target.name.trimmed();
	name_->setText(target.name);
	serverUrlValue_ = target.serverUrl.isEmpty() ? target.recoveryServerUrl : savedKeyServer_;
	server_->setText(serverUrlValue_);
	const PlatformPreset loadedPreset = platforms_.presetById(target.platformId);
	serverFollowsPlatform_ = serverUrlValue_.isEmpty() || serverUrlValue_ == loadedPreset.defaultServer;
	// A recovery URL is only a draft. No active endpoint binds the previous key to it.
	if (savedKeyServer_.isEmpty() && !target.recoveryServerUrl.isEmpty())
		loadedStreamKey_.clear();
	streamKey_->setText(loadedStreamKey_);
	streamKeyValue_ = streamKey_->text();
	useSharedEncoder_->setChecked(target.useSharedEncoder);
	useSharedEncoderValue_ = target.useSharedEncoder;
	autoStartWithObs_->setChecked(target.autoStartWithObs);
	autoStartWithObsValue_ = target.autoStartWithObs;
	autoStopWithObs_->setChecked(target.autoStopWithObs);
	autoStopWithObsValue_ = target.autoStopWithObs;
	reconnectEnabled_->setChecked(target.reconnectEnabled);
	reconnectEnabledValue_ = target.reconnectEnabled;
	reconnectMaxRetries_->setValue(target.reconnectMaxRetries);
	reconnectMaxRetriesValue_ = target.reconnectMaxRetries;
	reconnectDelaySeconds_->setValue(target.reconnectDelaySeconds);
	reconnectDelaySecondsValue_ = target.reconnectDelaySeconds;
	videoBitrateKbps_->setValue(target.videoBitrateKbps);
	videoBitrateKbpsValue_ = target.videoBitrateKbps;
	audioBitrateKbps_->setValue(target.audioBitrateKbps);
	audioBitrateKbpsValue_ = target.audioBitrateKbps;
	keyframeSeconds_->setValue(target.keyframeSeconds);
	keyframeSecondsValue_ = target.keyframeSeconds;
	enabled_->setChecked(target.enabled);
	enabledValue_ = target.enabled;
	startWithAll_->setChecked(target.startWithAll);
	startWithAllValue_ = target.startWithAll;

	const int platformIndex = platform_->findData(target.platformId);
	platform_->setCurrentIndex(platformIndex >= 0 ? platformIndex : platform_->findData("custom"));
	savedKeyPlatform_ = comboDataOr(platform_, QStringLiteral("custom"));
	platformIdValue_ = comboDataOr(platform_, QStringLiteral("custom"));
	updateAuthModes();
	const int authIndex = authMode_->findData(targetAuthModeToString(target.authMode));
	authMode_->setCurrentIndex(authIndex >= 0 ? authIndex : 0);
	authModeValue_ = comboDataOr(authMode_, targetAuthModeToString(TargetAuthMode::ManualRtmp));
	const int youtubeModeIndex = youtubeBroadcastMode_->findData(
		youtubeBroadcastModeToString(target.youtubeBroadcastMode));
	youtubeBroadcastMode_->setCurrentIndex(youtubeModeIndex >= 0 ? youtubeModeIndex : 0);
	youtubeBroadcastModeValue_ = comboDataOr(
		youtubeBroadcastMode_, youtubeBroadcastModeToString(YouTubeBroadcastMode::Normal));

	updatePlatformHint();
	youtubeDualHorizontalSource_->setCurrentIndex(
		target.youtubeDualOutput && target.encoderGroup == EncoderGroup::DskHorizontalCanvas ? 1 : 0);
	const int encoderIndex = encoderGroup_->findData(target.youtubeDualOutput ? QStringLiteral("youtube-dual")
										   : encoderGroupToString(target.encoderGroup));
	encoderGroup_->setCurrentIndex(encoderIndex >= 0 ? encoderIndex : 0);
	encoderGroupValue_ = comboDataOr(encoderGroup_, encoderGroupToString(EncoderGroup::DskHorizontal));
	updatePlatformHint();
	loading_ = false;
	refreshStreamsOnShow_ = target.authMode == TargetAuthMode::YouTubeOAuth;
}

void TargetEditDialog::showEvent(QShowEvent *event)
{
	QDialog::showEvent(event);
	if (refreshStreamsOnShow_) {
		refreshStreamsOnShow_ = false;
		refreshSavedYouTubeStreams();
	}
}

void TargetEditDialog::setNewTargetDefaults(const QString &targetId)
{
	loadedInactiveYouTube_ = false;
	refreshStreamsOnShow_ = false;
	loading_ = true;
	youtubeDualHorizontalSource_->setCurrentIndex(0);
	savedVerticalServer_.clear();
	savedVerticalKey_.clear();
	savedVerticalKeyRef_.clear();
	resetYouTubeStreamOptions();
	youtubeReselectKey_ = false;
	targetId_ = targetId;
	authAccountName_.clear();
	authCredentialRef_.clear();
	savedKeyServer_.clear();
	savedKeyPlatform_.clear();
	loadedStreamKey_.clear();
	oauthClientSecretRef_.clear();
	oauthRefreshToken_.clear();
	oauthRefreshTokenRef_.clear();
	oauthClientIdValue_.clear();
	loadedOAuthClientId_.clear();
	oauthClientSecretValue_.clear();
	useCustomOAuthApp_->setChecked(false);
	if (advancedSettingsToggle_)
		advancedSettingsToggle_->setChecked(false);
	oauthClientId_->clear();
	oauthClientSecret_->clear();
	videoEncoderId_.clear();
	videoEncoder_->setCurrentIndex(videoEncoder_->findData(QString()));
	audioEncoderId_.clear();
	sceneModeValue_ = targetSceneModeToString(TargetSceneMode::FollowObs);
	sceneMode_->setCurrentIndex(sceneMode_->findData(sceneModeValue_));
	sceneNameValue_.clear();
	sceneUuidValue_.clear();
	sceneName_->clear();
	sceneRoutesValue_.clear();
	lastError_.clear();
	targetState_ = TargetState::Stopped;
	loadedAuthMode_ = TargetAuthMode::ManualRtmp;
	connectedAuthMode_ = TargetAuthMode::ManualRtmp;
	oauthConnectedThisEdit_ = false;
	disconnectedMode_ = TargetAuthMode::ManualRtmp;
	youtubeBroadcastModeValue_ = youtubeBroadcastModeToString(YouTubeBroadcastMode::Normal);
	youtubeBroadcastMode_->setCurrentIndex(
		youtubeBroadcastMode_->findData(youtubeBroadcastModeValue_));
	nameValue_ = text("TargetEdit.NewTarget", "New Target");
	name_->setText(nameValue_);
	serverUrlValue_ = QStringLiteral("rtmp://live.twitch.tv/app");
	server_->setText("rtmp://live.twitch.tv/app");
	serverFollowsPlatform_ = true;
	streamKeyValue_.clear();
	streamKey_->clear();
	streamKey_->setPlaceholderText(text("TargetEdit.StreamKeyPlaceholder", "Enter stream key"));
	useSharedEncoder_->setChecked(true);
	useSharedEncoderValue_ = true;
	autoStartWithObs_->setChecked(false);
	autoStartWithObsValue_ = false;
	autoStopWithObs_->setChecked(true);
	autoStopWithObsValue_ = true;
	reconnectEnabled_->setChecked(true);
	reconnectEnabledValue_ = true;
	reconnectMaxRetries_->setValue(20);
	reconnectMaxRetriesValue_ = 20;
	reconnectDelaySeconds_->setValue(2);
	reconnectDelaySecondsValue_ = 2;
	videoBitrateKbps_->setValue(0);
	videoBitrateKbpsValue_ = 0;
	audioBitrateKbps_->setValue(0);
	audioBitrateKbpsValue_ = 0;
	keyframeSeconds_->setValue(2);
	keyframeSecondsValue_ = 2;
	enabled_->setChecked(true);
	enabledValue_ = true;
	startWithAll_->setChecked(true);
	startWithAllValue_ = true;

	const int platformIndex = platform_->findData("twitch");
	platform_->setCurrentIndex(platformIndex >= 0 ? platformIndex : 0);
	platformIdValue_ = comboDataOr(platform_, QStringLiteral("custom"));
	updateAuthModes();
	const int authIndex = authMode_->findData(targetAuthModeToString(TargetAuthMode::ManualRtmp));
	authMode_->setCurrentIndex(authIndex >= 0 ? authIndex : 0);
	authModeValue_ = comboDataOr(authMode_, targetAuthModeToString(TargetAuthMode::ManualRtmp));
	const int encoderIndex = encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskHorizontal));
	encoderGroup_->setCurrentIndex(encoderIndex >= 0 ? encoderIndex : 0);
	encoderGroupValue_ = comboDataOr(encoderGroup_, encoderGroupToString(EncoderGroup::DskHorizontal));
	updatePlatformHint();
	loading_ = false;
}

void TargetEditDialog::fillTarget(OutputTarget &copy) const
{
	const QString nameText = detachedString(lineTextOrEmpty(name_).trimmed());
	const QString authModeText = detachedString(comboDataOr(authMode_, targetAuthModeToString(TargetAuthMode::ManualRtmp)));
	const TargetAuthMode selectedAuthMode = targetAuthModeFromString(
		authModeText.isEmpty() ? targetAuthModeToString(TargetAuthMode::ManualRtmp) : authModeText);
	const bool customYouTubeOAuth = selectedAuthMode == TargetAuthMode::YouTubeOAuth &&
		(!oauthHasBundledClientCredentials(TargetAuthMode::YouTubeOAuth) ||
		 checkedOr(useCustomOAuthApp_, false));
	OAuthClientFields oauthFields;
	if (customYouTubeOAuth) {
		const QString rawOAuthClientIdText = detachedString(lineTextOrEmpty(oauthClientId_).trimmed());
		const QString rawOAuthClientSecretText = detachedString(lineTextOrEmpty(oauthClientSecret_));
		oauthFields = normalizeOAuthClientFields(rawOAuthClientIdText, rawOAuthClientSecretText);
	}
	if (oauthFields.parsedJson)
		logInfo("OAuth client JSON detected; extracted Client ID and Client Secret.");
	if (oauthFields.droppedOversizedSecret)
		logWarning("OAuth Client Secret was too large for Windows Credential Manager; not saving it.");
	const QString serverText = detachedString(lineTextOrEmpty(server_).trimmed());
	const QString streamKeyText = detachedString(lineTextOrEmpty(streamKey_));
	const bool keepSavedStreamKey = streamKeyText.trimmed().isEmpty() && !authCredentialRef_.trimmed().isEmpty();
	const QString platformIdText = detachedString(comboDataOr(platform_, QStringLiteral("custom")));
	const QString encoderGroupText = detachedString(comboDataOr(encoderGroup_, encoderGroupToString(EncoderGroup::DskHorizontal)));
	const QString sceneModeText = detachedString(comboDataOr(sceneMode_, targetSceneModeToString(TargetSceneMode::FollowObs)));
	const QString sceneNameText = detachedString(lineTextOrEmpty(sceneName_).trimmed());

	copy.recoveryServerUrl.clear();
	copy.recoveryVerticalServer.clear();
	copy.serverUrl = serverText;
	copy.serverParams = false;
	copy.streamKey = keepSavedStreamKey ? QString() : streamKeyText;
	copy.id = detachedString(targetId_);
	copy.name = nameText;
	copy.platformId = platformIdText.isEmpty() ? QStringLiteral("custom") : platformIdText;
	copy.authMode = selectedAuthMode;
	if (!platformSupportsAuthMode(copy.platformId, copy.authMode))
		copy.authMode = TargetAuthMode::ManualRtmp;
	copy.youtubeBroadcastMode = copy.platformId == QStringLiteral("youtube") &&
					    copy.authMode == TargetAuthMode::YouTubeOAuth
				    ? youtubeBroadcastModeFromString(detachedString(comboDataOr(
					      youtubeBroadcastMode_, youtubeBroadcastModeValue_)))
				    : YouTubeBroadcastMode::Normal;
	copy.authAccountName = detachedString(authAccountName_);
	if (matchesSavedEndpoint(serverText, copy.platformId)) {
		copy.authCredentialRef = detachedString(authCredentialRef_);
	} else {
		copy.authCredentialRef.clear();
		if (copy.authMode == TargetAuthMode::ManualRtmp) {
			// Pasting the issued URL again changes only the part after "?". The saved key still belongs to that server.
			const bool sameAddress = matchesSavedAddress(serverText, copy.platformId);
			if (sameAddress && copy.streamKey.trimmed().isEmpty())
				copy.streamKey = loadedStreamKey_;
			else if (!sameAddress && copy.streamKey.trimmed() == loadedStreamKey_)
				copy.streamKey.clear();
		}
	}
	// Some services (TwitCasting) issue "rtmp://host/live?key=...". That part is a credential:
	// save it with the stream key instead of in the profile file.
	const int params = serverText.indexOf(QLatin1Char('?'));
	if (copy.authMode == TargetAuthMode::ManualRtmp && params > 0 && !serverText.contains(QLatin1Char('#'))) {
		const bool keep = serverText == savedKeyServer_ && serverText.endsWith(ServerParamsMark);
		const QString value = keep ? loadedServerParams_ : serverText.mid(params);
		// A new key next to an unreadable saved part cannot be joined; validateForSave asks for the full URL.
		if (!serverText.endsWith(ServerParamsMark) || (keep && (copy.streamKey.trimmed().isEmpty() || !value.isEmpty()))) {
			copy.serverUrl = serverText.left(params);
			copy.serverParams = value.size() > 1 || keep;
			if (value.size() > 1)
				copy.streamKey = joinServerParams(copy.streamKey, value);
		}
	}
	copy.oauthClientId = oauthFields.clientId;
	copy.oauthClientSecret = oauthFields.clientSecret;
	copy.oauthClientSecretRef = customYouTubeOAuth ? detachedString(oauthClientSecretRef_) : QString();
	copy.oauthRefreshToken = detachedString(oauthRefreshToken_);
	copy.oauthRefreshTokenRef = detachedString(oauthRefreshTokenRef_);
	const bool publisherManagedAuth = isPublisherManagedAuth(copy.authMode);
	const bool authMatchesLoadedAccount = copy.authMode == loadedAuthMode_ &&
					      (publisherManagedAuth ||
					       copy.oauthClientId.trimmed() == loadedOAuthClientId_.trimmed());
	const bool authConnectedNow = oauthConnectedThisEdit_ && copy.authMode == connectedAuthMode_;
	if (!authMatchesLoadedAccount && !authConnectedNow)
		copy.authAccountName.clear();
	if (copy.authMode == TargetAuthMode::ManualRtmp) {
		copy.authAccountName.clear();
		copy.oauthClientId.clear();
		copy.oauthClientSecret.clear();
		copy.oauthClientSecretRef.clear();
		copy.oauthRefreshToken.clear();
		copy.oauthRefreshTokenRef.clear();
	} else if (isPublisherManagedAuth(copy.authMode)) {
		migratePublisherManagedOAuthCredentials(copy);
		if (needsTitleReconnect(copy.authMode) || (!authMatchesLoadedAccount && !authConnectedNow)) {
			copy.oauthRefreshToken.clear();
			copy.oauthRefreshTokenRef.clear();
		}
	} else if (!authMatchesLoadedAccount && !authConnectedNow) {
		copy.oauthRefreshToken.clear();
		copy.oauthRefreshTokenRef.clear();
	}
	copy.youtubeDualOutput = copy.authMode == TargetAuthMode::YouTubeOAuth &&
				 encoderGroupText == QStringLiteral("youtube-dual");
	if (copy.youtubeDualOutput) {
		copy.encoderGroup = encoderGroupFromString(comboDataOr(
			youtubeDualHorizontalSource_, encoderGroupToString(EncoderGroup::DskHorizontal)));
		copy.youtubeBroadcastMode = YouTubeBroadcastMode::Normal;
	} else {
		copy.encoderGroup = encoderGroupFromString(encoderGroupText);
	}
	const bool keepVertical = copy.authMode == TargetAuthMode::YouTubeOAuth;
	copy.youtubeVerticalServer = keepVertical ? savedVerticalServer_ : QString();
	copy.youtubeVerticalKey = keepVertical ? savedVerticalKey_ : QString();
	copy.youtubeVerticalKeyRef = keepVertical ? savedVerticalKeyRef_ : QString();
	// The first entry always means the original destination, including a reference-only key.
	const auto *vertical = selectedYouTubeVerticalStream();
	if (keepVertical && vertical && vertical->streamKey != savedVerticalKey_) {
		copy.youtubeVerticalServer = vertical->serverUrl;
		copy.youtubeVerticalKey = vertical->streamKey;
		copy.youtubeVerticalKeyRef.clear();
	}
	if (usesSavedYouTubeVerticalOutput(copy) || usesSavedYouTubeHorizontalOutput(copy))
		copy.youtubeBroadcastMode = YouTubeBroadcastMode::Normal;
	copy.sceneMode = targetSceneModeFromString(sceneModeText);
	copy.sceneName = sceneNameText;
	copy.sceneUuid = detachedString(sceneUuidValue_);
	copy.sceneRoutes = sceneRoutesValue_;
	copy.useSharedEncoder = useSharedEncoderValue_;
	copy.autoStartWithObs = autoStartWithObsValue_;
	copy.autoStopWithObs = autoStopWithObsValue_;
	copy.reconnectEnabled = reconnectEnabledValue_;
	copy.reconnectMaxRetries = reconnectMaxRetriesValue_;
	copy.reconnectDelaySeconds = reconnectDelaySecondsValue_;
	copy.videoBitrateKbps = videoBitrateKbpsValue_;
	copy.audioBitrateKbps = audioBitrateKbpsValue_;
	copy.keyframeSeconds = keyframeSecondsValue_;
	const QString videoEncoderText = detachedString(comboDataOr(videoEncoder_, QString()));
	copy.videoEncoderId = videoEncoderText;
	copy.audioEncoderId = detachedString(audioEncoderId_);
	copy.enabled = enabledValue_;
	copy.startWithAll = startWithAllValue_;
	// Keep the checkboxes intact for a reconnect within the same edit.
	if (disconnectedMode_ != TargetAuthMode::ManualRtmp && copy.authMode == disconnectedMode_ &&
	    copy.streamKey.trimmed().isEmpty() && copy.authCredentialRef.isEmpty()) {
		copy.enabled = copy.startWithAll = copy.autoStartWithObs = false;
	}
	copy.state = targetState_;
	copy.lastError = detachedString(lastError_);
	if (copy.name.isEmpty())
		copy.name = platformDisplayName(platforms_.presetById(copy.platformId));
	if (copy.name.isEmpty())
		copy.name = text("TargetEdit.NewTarget", "New Target");
}

OutputTarget TargetEditDialog::acceptedTarget() const
{
	OutputTarget copy;
	fillTarget(copy);
	return copy;
}

QString TargetEditDialog::verticalSelectionWarning(const OutputTarget &target) const
{
	if (!youtubeReselectVertical_ || target.authMode != TargetAuthMode::YouTubeOAuth ||
	    (!target.youtubeDualOutput && target.encoderGroup != EncoderGroup::DskVertical))
		return {};
	return text("TargetEdit.YouTubeReselectVertical",
		    "The selected vertical stream is no longer listed. Choose a vertical stream again before saving or preparing a reservation.");
}

bool TargetEditDialog::validateForSave(QString *errorMessage) const
{
	OutputTarget candidate;
	fillTarget(candidate);
	const auto warning = verticalSelectionWarning(candidate);
	if (!warning.isEmpty()) {
		if (errorMessage)
			*errorMessage = warning;
		return false;
	}
	if (youtubeReselectKey_ && candidate.authMode == TargetAuthMode::YouTubeOAuth &&
	    candidate.streamKey.trimmed().isEmpty()) {
		if (errorMessage)
			*errorMessage = QStringLiteral("Stream key is empty.");
		return false;
	}
	if (candidate.serverUrl.endsWith(ServerParamsMark)) {
		if (errorMessage)
			*errorMessage = QStringLiteral("Server URL needs its hidden part again.");
		return false;
	}
	const bool disconnect = disconnectedMode_ != TargetAuthMode::ManualRtmp && candidate.authMode == disconnectedMode_;
	QString error;
	if (validateOutputTargetConfig(candidate, &error, false, disconnect))
		return true;
	if (error == QStringLiteral("Stream key is empty.") && candidate.authMode == TargetAuthMode::ManualRtmp &&
	    !loadedStreamKey_.isEmpty() && candidate.authCredentialRef.isEmpty() && !authCredentialRef_.isEmpty())
		error = QStringLiteral("Stream key is needed for the new server.");
	if (errorMessage)
		*errorMessage = error;
	return false;
}

void TargetEditDialog::accept()
{
	if (oauthConnector_->isPreparingYouTubeTemplate() || oauthConnector_->isCreatingYouTubeTemplate())
		return;
	logInfo("Target edit accept begin");
	QString errorMessage;
	if (!validateForSave(&errorMessage)) {
		logWarning(QString("Target edit validation failed: %1").arg(errorMessage));
		if ((errorMessage.startsWith(QStringLiteral("Server URL")) ||
		     errorMessage.startsWith(QStringLiteral("The legacy generic RTMP URL"))) &&
		    server_)
			server_->setFocus();
		else if (errorMessage.startsWith(QStringLiteral("Stream key is")) && streamKey_) {
			streamKey_->setFocus();
			streamKey_->selectAll();
		}
		else if (errorMessage == QStringLiteral("Fixed scene mode needs an OBS scene.") && sceneName_)
			sceneName_->setFocus();
		QMessageBox::warning(this, text("TargetEdit.ValidationTitle", "Check destination settings"),
				     validationMessageForDisplay(errorMessage));
		return;
	}
	QDialog::accept();
	logInfo("Target edit accept end");
}

void TargetEditDialog::reject()
{
	if (!oauthConnector_->isCreatingYouTubeTemplate())
		QDialog::reject();
}

void TargetEditDialog::applyPlatformDefaults(int index)
{
	if (loading_ || index < 0 || !server_ || !encoderGroup_ ||
	    (!serverFollowsPlatform_ && !serverUrlValue_.trimmed().isEmpty()))
		return;

	const PlatformPreset preset = platforms_.presetById(platform_->itemData(index).toString());
	serverFollowsPlatform_ = true;
	server_->setText(preset.defaultServer);
	if (preset.verticalCommon) {
		const int verticalIndex = encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskVertical));
		if (verticalIndex >= 0)
			encoderGroup_->setCurrentIndex(verticalIndex);
	}
}

void TargetEditDialog::usePresetServer()
{
	if (!server_ || !name_ || !encoderGroup_)
		return;

	const PlatformPreset preset = platforms_.presetById(platform_->currentData().toString());
	serverFollowsPlatform_ = true;
	server_->setText(preset.defaultServer);
	if (name_->text().trimmed().isEmpty())
		name_->setText(platformDisplayName(preset));
	if (preset.verticalCommon) {
		const int verticalIndex = encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskVertical));
		if (verticalIndex >= 0)
			encoderGroup_->setCurrentIndex(verticalIndex);
	}
}

bool TargetEditDialog::matchesSavedEndpoint(const QString &server, const QString &platform) const
{
	return !savedKeyServer_.isEmpty() && server == savedKeyServer_ && platform == savedKeyPlatform_;
}

bool TargetEditDialog::matchesSavedAddress(const QString &server, const QString &platform) const
{
	const auto address = [](const QString &value) { return value.section(QLatin1Char('?'), 0, 0); };
	return !savedKeyServer_.isEmpty() && address(server) == address(savedKeyServer_) && platform == savedKeyPlatform_;
}

void TargetEditDialog::updateKeyHint()
{
	if (!streamKey_)
		return;
	if (authCredentialRef_.trimmed().isEmpty()) {
		streamKey_->setPlaceholderText(text("TargetEdit.StreamKeyPlaceholder", "Enter stream key"));
		return;
	}
	const QString server = lineTextOrEmpty(server_).trimmed();
	const QString platform = comboDataOr(platform_, QStringLiteral("custom"));
	const bool keep = matchesSavedEndpoint(server, platform) ||
			  (!loadedStreamKey_.isEmpty() && matchesSavedAddress(server, platform));
	streamKey_->setPlaceholderText(keep ? text("TargetEdit.SavedStreamKeyPlaceholder", "Saved stream key exists - leave blank to keep")
					   : text("TargetEdit.ReenterStreamKey", "Confirm the server and select or enter the stream key again"));
}

void TargetEditDialog::updateAuthModes()
{
	if (!authMode_)
		return;

	const QString platformId = platform_->currentData().toString();
	const QString previous = authMode_->currentData().toString();
	authMode_->blockSignals(true);
	authMode_->clear();
	authMode_->addItem(authModeDisplayName(TargetAuthMode::ManualRtmp),
			   targetAuthModeToString(TargetAuthMode::ManualRtmp));
	if (platformSupportsAuthMode(platformId, TargetAuthMode::TwitchOAuth))
		authMode_->addItem(authModeDisplayName(TargetAuthMode::TwitchOAuth),
				   targetAuthModeToString(TargetAuthMode::TwitchOAuth));
	if (platformSupportsAuthMode(platformId, TargetAuthMode::YouTubeOAuth))
		authMode_->addItem(authModeDisplayName(TargetAuthMode::YouTubeOAuth),
				   targetAuthModeToString(TargetAuthMode::YouTubeOAuth));
	if (platformSupportsAuthMode(platformId, TargetAuthMode::KickOAuth))
		authMode_->addItem(authModeDisplayName(TargetAuthMode::KickOAuth),
				   targetAuthModeToString(TargetAuthMode::KickOAuth));
	const int previousIndex = authMode_->findData(previous);
	authMode_->setCurrentIndex(previousIndex >= 0 ? previousIndex : 0);
	authMode_->blockSignals(false);
	authModeValue_ = comboDataOr(authMode_, targetAuthModeToString(TargetAuthMode::ManualRtmp));
}

void TargetEditDialog::updatePlatformHint()
{
	if (!platformHint_)
		return;

	const PlatformPreset preset = platforms_.presetById(platform_->currentData().toString());
	const TargetAuthMode authMode = targetAuthModeFromString(authMode_ ? authMode_->currentData().toString() : QString());
	const bool showYouTubeBroadcastMode = preset.id == QStringLiteral("youtube") &&
					  authMode == TargetAuthMode::YouTubeOAuth;
	const QString dualMode = QStringLiteral("youtube-dual");
	const int dualIndex = encoderGroup_->findData(dualMode);
	if (showYouTubeBroadcastMode && dualIndex < 0) {
		encoderGroup_->addItem(text("TargetEdit.YouTubeDualOutput", "Horizontal + vertical (16:9 + 9:16)"), dualMode);
	} else if (!showYouTubeBroadcastMode && dualIndex >= 0) {
		const QSignalBlocker blocker(encoderGroup_);
		if (encoderGroup_->currentIndex() == dualIndex)
			encoderGroup_->setCurrentIndex(encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskHorizontalCanvas)));
		encoderGroup_->removeItem(dualIndex);
	}
	const bool dual = showYouTubeBroadcastMode && encoderGroup_->currentData().toString() == dualMode;
	const int horizontal = encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskHorizontalCanvas));
	const int vertical = encoderGroup_->findData(encoderGroupToString(EncoderGroup::DskVertical));
	const bool hasVertical = selectedYouTubeVerticalStream() || !savedVerticalKey_.isEmpty() || !savedVerticalKeyRef_.isEmpty();
	const bool pairedVertical = showYouTubeBroadcastMode && encoderGroup_->currentIndex() == vertical && hasVertical;
	const bool pairedHorizontal = showYouTubeBroadcastMode && encoderGroup_->currentIndex() == horizontal && hasVertical;
	youtubeVerticalStream_->setVisible(dual || pairedVertical);
	youtubeVerticalStreamLabel_->setVisible(dual || pairedVertical);
	youtubeVerticalStream_->setToolTip(pairedVertical
		? text("TargetEdit.YouTubeSavedVerticalOnlyHint", "Vertical only uses the saved vertical stream. Start the broadcast in YouTube Studio.")
		: QString());
	youtubeDualHint_->setVisible(dual);
	youtubeDualHorizontalSource_->setVisible(dual);
	youtubeDualHorizontalSourceLabel_->setVisible(dual);
	sceneMode_->setEnabled(!dual);
	sceneName_->setEnabled(!dual);
	if (auto *label = qobject_cast<QLabel *>(youtubeStreamLabel_))
		label->setText(dual ? text("TargetEdit.YouTubeHorizontalStream", "Horizontal YouTube stream")
				    : text("TargetEdit.YouTubeStream", "YouTube stream"));
	if (youtubeBroadcastMode_)
		youtubeBroadcastMode_->setVisible(showYouTubeBroadcastMode && !dual && !pairedVertical && !pairedHorizontal);
	if (youtubeBroadcastModeLabel_)
		youtubeBroadcastModeLabel_->setVisible(showYouTubeBroadcastMode && !dual && !pairedVertical && !pairedHorizontal);
	if (youtubeStream_)
		youtubeStream_->setVisible(showYouTubeBroadcastMode && !pairedVertical);
	if (youtubeStreamLabel_)
		youtubeStreamLabel_->setVisible(showYouTubeBroadcastMode && !pairedVertical);
	const bool manualServer = preset.defaultServer.trimmed().isEmpty();
	const bool reserving = oauthConnector_->isPreparingYouTubeTemplate() || oauthConnector_->isCreatingYouTubeTemplate();
	encoderGroup_->setEnabled(!reserving);
	youtubeBroadcastMode_->setEnabled(!reserving);
	youtubeStream_->setEnabled(!reserving);
	youtubeVerticalStream_->setEnabled(!reserving);
	if (saveButton_)
		saveButton_->setEnabled(!reserving);
	platformHint_->setText(text("TargetEdit.PlatformHintManual",
				   "Paste the RTMP or RTMPS server URL supplied by the platform."));
	platformHint_->setVisible(manualServer && authMode == TargetAuthMode::ManualRtmp);
	if (presetServerButton_) {
		presetServerButton_->setEnabled(!reserving && !manualServer && !pairedVertical);
		presetServerButton_->setToolTip(
			manualServer
				? text("TargetEdit.NoPresetTooltip",
				       "This platform does not have a safe built-in server URL.")
				: text("TargetEdit.RestorePresetTooltip",
				       "Restore the built-in server URL."));
	}
	server_->setEnabled(!reserving && !pairedVertical);
	streamKey_->setEnabled(!reserving && !pairedVertical);
	if (reserving || pairedVertical)
		showStreamKey_->setChecked(false);
	showStreamKey_->setEnabled(!reserving && !pairedVertical);
	updateKeyHint();

	if (!authStatus_)
		return;

	const bool connected = hasConnectedOAuthAccount(authMode);
	const bool loginRunning = oauthConnector_->isRunning();
	youtubeDualHorizontalSource_->setEnabled(!loginRunning);
	const bool hasBundledYouTubeOAuth = oauthHasBundledClientCredentials(TargetAuthMode::YouTubeOAuth);
	const bool useCustomYouTubeOAuth = authMode == TargetAuthMode::YouTubeOAuth &&
		(!hasBundledYouTubeOAuth || checkedOr(useCustomOAuthApp_, false));
	if (oauthConnector_->isUploadingYouTubeThumbnail()) {
		authStatus_->setText(text("YouTubeThumbnail.Uploading", "Uploading the YouTube thumbnail…"));
	} else if (oauthConnector_->isCreatingYouTubeTemplate()) {
		authStatus_->setText(text("TargetEdit.YouTubeReuseCreating", "Creating the YouTube broadcast. Please wait..."));
	} else if (oauthConnector_->isPreparingYouTubeTemplate()) {
		authStatus_->setText(text("TargetEdit.YouTubeReuseSearching", "Looking for the last broadcast that used this horizontal key..."));
	} else if (oauthConnector_->isRefreshingYouTubeStreams()) {
		authStatus_->setText(text("TargetEdit.YouTubeRefreshingStreams", "Loading streams using the saved YouTube login..."));
	} else if (loginRunning && authMode == TargetAuthMode::TwitchOAuth) {
		authStatus_->setText(text(
			"TargetEdit.AuthWaitingTwitch",
			"Waiting for Twitch login. The saved connection remains unchanged until this login succeeds and you press Save."));
	} else if (loginRunning && authMode == TargetAuthMode::YouTubeOAuth) {
		authStatus_->setText(text(
			"TargetEdit.AuthWaitingYouTube",
			"Waiting for YouTube login. The saved connection remains unchanged until this login succeeds and you press Save."));
	} else if (loginRunning && authMode == TargetAuthMode::KickOAuth) {
		authStatus_->setText(text(
			"TargetEdit.AuthWaitingKick",
			"Waiting for Kick login. The saved connection remains unchanged until this login succeeds and you press Save."));
	} else if (authMode == TargetAuthMode::TwitchOAuth) {
		if (connected && needsTitleReconnect(authMode))
			authStatus_->setText(text(
						     "TargetEdit.AuthReconnectForTitles",
						     "Connected as %1. Streaming works as is. To change titles and categories, press Reconnect once, then Save.")
					     .arg(authAccountName_.isEmpty() ? QStringLiteral("Twitch") : authAccountName_));
		else if (connected)
			authStatus_->setText(text(
						     "TargetEdit.AuthConnectedTwitch",
						     "Connected as %1. Use Disconnect to remove this connection.")
					     .arg(authAccountName_.isEmpty() ? QStringLiteral("Twitch") : authAccountName_));
		else
			authStatus_->setText(text(
				"TargetEdit.AuthConnectTwitchHelp",
				"Press Connect. DSK signs in to Twitch through its publisher service and retrieves this account's stream key automatically."));
	} else if (authMode == TargetAuthMode::YouTubeOAuth) {
		if (connected)
			authStatus_->setText(text(
						     "TargetEdit.AuthConnectedYouTube",
						     "Connected as %1. Use Disconnect to remove this connection.")
					     .arg(authAccountName_.isEmpty() ? QStringLiteral("YouTube") : authAccountName_));
		else if (!useCustomYouTubeOAuth)
			authStatus_->setText(text(
				"TargetEdit.AuthConnectYouTubeHelp",
				"Press Connect. DSK signs in to YouTube and retrieves reusable saved streams for selection. Single-use streams can still be entered manually."));
		else
			authStatus_->setText(text(
				"TargetEdit.AuthCustomYouTubeHelp",
				"Enter a Google OAuth Client ID and Client Secret, then press Connect. DSK retrieves reusable saved streams and uses this login to start YouTube Live. Redirect URI: http://localhost:17371/callback"));
	} else if (authMode == TargetAuthMode::KickOAuth) {
		if (connected && needsTitleReconnect(authMode))
			authStatus_->setText(text(
						     "TargetEdit.AuthReconnectForTitles",
						     "Connected as %1. Streaming works as is. To change titles and categories, press Reconnect once, then Save.")
					     .arg(authAccountName_.isEmpty() ? QStringLiteral("Kick") : authAccountName_));
		else if (connected)
			authStatus_->setText(text(
						     "TargetEdit.AuthConnectedKick",
						     "Connected as %1. Use Disconnect to remove this connection.")
					     .arg(authAccountName_.isEmpty() ? QStringLiteral("Kick") : authAccountName_));
		else
			authStatus_->setText(text(
				"TargetEdit.AuthConnectKickHelp",
				"Press Connect. DSK signs in to Kick through its publisher service and retrieves this account's stream URL and key automatically."));
	} else if (preset.id == QStringLiteral("youtube")) {
		authStatus_->setText(text(
			"TargetEdit.AuthManualHelp",
			"Enter the server URL and stream key below. Start the broadcast in YouTube Studio."));
	} else {
		authStatus_->setText(text("TargetEdit.AuthManualDestination", "Check the server URL and enter your stream key."));
	}

	const bool oauthMode = authMode == TargetAuthMode::TwitchOAuth || authMode == TargetAuthMode::YouTubeOAuth ||
			       authMode == TargetAuthMode::KickOAuth;
	const bool showYouTubeDisclosure = authMode == TargetAuthMode::YouTubeOAuth;
	if (youtubeLegalLinks_)
		youtubeLegalLinks_->setVisible(showYouTubeDisclosure);
	if (platform_)
		platform_->setEnabled(!loginRunning);
	if (authMode_)
		authMode_->setEnabled(!loginRunning);
	if (useCustomOAuthApp_) {
		useCustomOAuthApp_->setVisible(authMode == TargetAuthMode::YouTubeOAuth && hasBundledYouTubeOAuth);
		useCustomOAuthApp_->setEnabled(!loginRunning);
	}
	const bool showDeveloperCredentials = useCustomYouTubeOAuth;
	if (showDeveloperCredentials && !hasBundledYouTubeOAuth && advancedSettingsToggle_)
		advancedSettingsToggle_->setChecked(true);
	if (oauthClientId_) {
		oauthClientId_->setVisible(showDeveloperCredentials);
		oauthClientId_->setEnabled(!loginRunning);
	}
	if (oauthClientIdLabel_)
		oauthClientIdLabel_->setVisible(showDeveloperCredentials);
	if (oauthClientSecret_) {
		oauthClientSecret_->setVisible(showDeveloperCredentials);
		oauthClientSecret_->setEnabled(!loginRunning);
	}
	if (oauthClientSecretLabel_)
		oauthClientSecretLabel_->setVisible(showDeveloperCredentials);
	refreshYouTubeStreamsButton_->setVisible(showYouTubeDisclosure && connected);
	refreshYouTubeStreamsButton_->setEnabled(!loginRunning);
	const bool verticalOnly = comboDataOr(encoderGroup_, encoderGroupValue_) == encoderGroupToString(EncoderGroup::DskVertical);
	reuseYouTubeTemplateButton_->setVisible(showYouTubeDisclosure && connected && !verticalOnly);
	reuseYouTubeTemplateButton_->setEnabled(!loginRunning);
	if (connectOAuthButton_) {
		connectOAuthButton_->setEnabled(oauthMode && !loginRunning);
		if (loginRunning)
			connectOAuthButton_->setText(text("TargetEdit.Waiting", "Waiting..."));
		else
			connectOAuthButton_->setText(!connected ? text("TargetEdit.Connect", "Connect")
						       : needsTitleReconnect(authMode)
							       ? text("TargetEdit.Reconnect", "Reconnect")
							       : text("TargetEdit.Disconnect", "Disconnect"));
	}
}

void TargetEditDialog::updateStreamKeyVisibility(bool show)
{
	streamKey_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
}

void TargetEditDialog::toggleOAuthConnection()
{
	if (oauthConnector_->isRunning())
		return;

	const TargetAuthMode authMode = targetAuthModeFromString(authMode_->currentData().toString());
	if (hasConnectedOAuthAccount(authMode) && !needsTitleReconnect(authMode))
		disconnectOAuthAccount();
	else
		connectOAuthAccount();
}

void TargetEditDialog::connectOAuthAccount()
{
	const TargetAuthMode authMode = targetAuthModeFromString(authMode_->currentData().toString());
	if (authMode != TargetAuthMode::TwitchOAuth && authMode != TargetAuthMode::YouTubeOAuth &&
	    authMode != TargetAuthMode::KickOAuth) {
		authStatus_->setText(text("TargetEdit.AuthSelectSupported",
					  "Select a supported account login first."));
		return;
	}
	if (isPublisherManagedAuth(authMode)) {
		const QString providerName = authMode == TargetAuthMode::TwitchOAuth ? QStringLiteral("Twitch")
									       : QStringLiteral("Kick");
		authStatus_->setText(hasConnectedOAuthAccount(authMode)
					     ? text("TargetEdit.AuthOpeningExisting",
						    "Opening %1 login. The saved connection stays unchanged unless the new login succeeds and you press Save.")
						       .arg(providerName)
					     : text("TargetEdit.AuthOpeningNew",
						    "Opening %1 login in your browser...")
						       .arg(providerName));
		if (oauthConnector_->begin(authMode, QString(), QString()))
			updatePlatformHint();
		return;
	}
	const bool useCustomYouTubeOAuth = !oauthHasBundledClientCredentials(TargetAuthMode::YouTubeOAuth) ||
		checkedOr(useCustomOAuthApp_, false);
	OAuthClientCredentials credentials;
	if (useCustomYouTubeOAuth) {
		const OAuthClientFields oauthFields = normalizeOAuthClientFields(oauthClientId_->text(), oauthClientSecret_->text());
		if (oauthFields.parsedJson) {
			oauthClientId_->setText(oauthFields.clientId);
			oauthClientSecret_->setText(oauthFields.clientSecret);
		}
		if (oauthFields.droppedOversizedSecret) {
			authStatus_->setText(text(
				"TargetEdit.AuthSecretTooLarge",
				"OAuth Client Secret is too large. Paste only the client_secret value, or paste the Google OAuth JSON so DSK can extract it."));
			oauthClientSecret_->setFocus();
			return;
		}
		credentials = {oauthFields.clientId, oauthFields.clientSecret};
		if (!credentials.isComplete()) {
			authStatus_->setText(text(
				"TargetEdit.AuthCustomCredentialsRequired",
				"Google Client ID and Client Secret are both required for a custom OAuth app. Redirect URI: http://localhost:17371/callback."));
			(credentials.clientId.isEmpty() ? oauthClientId_ : oauthClientSecret_)->setFocus();
			return;
		}
	} else {
		credentials = oauthBundledClientCredentials(TargetAuthMode::YouTubeOAuth);
		if (!credentials.isComplete()) {
			authStatus_->setText(text(
				"TargetEdit.AuthNoBundledYouTube",
				"This DSK build does not contain a YouTube OAuth application. Enable the custom Google OAuth app option and enter its credentials."));
			return;
		}
	}

	authStatus_->setText(hasConnectedOAuthAccount(authMode)
				     ? text("TargetEdit.AuthOpeningYouTubeExisting",
					    "Opening YouTube login. The saved connection stays unchanged unless the new login succeeds and you press Save.")
				     : text("TargetEdit.AuthOpeningYouTubeNew",
					    "Opening YouTube login in your browser..."));
	if (oauthConnector_->begin(authMode, credentials.clientId, credentials.clientSecret))
		updatePlatformHint();
}

void TargetEditDialog::disconnectOAuthAccount()
{
	if (oauthConnector_->isRunning())
		return;

	const TargetAuthMode authMode = targetAuthModeFromString(authMode_->currentData().toString());
	if (authMode != TargetAuthMode::TwitchOAuth && authMode != TargetAuthMode::YouTubeOAuth &&
	    authMode != TargetAuthMode::KickOAuth)
		return;

	authAccountName_.clear();
	oauthRefreshToken_.clear();
	oauthRefreshTokenRef_.clear();
	savedVerticalServer_.clear();
	savedVerticalKey_.clear();
	savedVerticalKeyRef_.clear();
	oauthConnectedThisEdit_ = false;
	connectedAuthMode_ = TargetAuthMode::ManualRtmp;
	disconnectedMode_ = authMode;
	if (authMode == TargetAuthMode::YouTubeOAuth) {
		resetYouTubeStreamOptions();
		youtubeReselectKey_ = false;
		authCredentialRef_.clear();
		streamKey_->clear();
	}
	if (isPublisherManagedAuth(authMode)) {
		authCredentialRef_.clear();
		oauthClientIdValue_.clear();
		oauthClientSecretValue_.clear();
		oauthClientSecretRef_.clear();
		oauthClientId_->clear();
		oauthClientSecret_->clear();
		streamKeyValue_.clear();
		streamKey_->clear();
		streamKey_->setPlaceholderText(authMode == TargetAuthMode::TwitchOAuth
					       ? text("TargetEdit.ConnectTwitchKeyPlaceholder",
						      "Connect Twitch to retrieve the stream key")
					       : text("TargetEdit.ConnectKickKeyPlaceholder",
						      "Connect Kick to retrieve the stream key"));
	}

	updatePlatformHint();
	if (authMode == TargetAuthMode::TwitchOAuth)
		authStatus_->setText(text(
			"TargetEdit.AuthDisconnectedTwitch",
			"Save to disconnect Twitch, clear the saved key selection and disable automatic starts. Cancel keeps the original settings."));
	else if (authMode == TargetAuthMode::KickOAuth)
		authStatus_->setText(text(
			"TargetEdit.AuthDisconnectedKick",
			"Save to disconnect Kick, clear the saved key selection and disable automatic starts. Cancel keeps the original settings."));
	else
		authStatus_->setText(text(
			"TargetEdit.AuthDisconnectedYouTube",
			"Save to disconnect YouTube, clear the saved key selection and disable automatic starts. Cancel keeps the original settings."));
}

void TargetEditDialog::refreshSavedYouTubeStreams(bool revealSelection)
{
	if (oauthConnector_->isRunning() || authModeValue_ != targetAuthModeToString(TargetAuthMode::YouTubeOAuth) ||
	    (oauthRefreshToken_.isEmpty() && oauthRefreshTokenRef_.isEmpty()))
		return;

	const OutputTarget target = acceptedTarget();
	revealRefreshedStreamSelection_ = revealSelection;
	if (oauthConnector_->refreshYouTubeStreams(target)) {
		if (oauthConnector_->isRunning())
			updatePlatformHint();
	} else {
		revealRefreshedStreamSelection_ = false;
	}
}


void TargetEditDialog::prepareYouTubeTemplate()
{
	const auto target = acceptedTarget();
	const auto warning = verticalSelectionWarning(target);
	if (!warning.isEmpty()) {
		authStatus_->setText(warning);
		youtubeVerticalStream_->setFocus();
		return;
	}
	if (oauthConnector_->prepareYouTubeTemplate(target))
		updatePlatformHint();
}

void TargetEditDialog::confirmYouTubeTemplate(const YouTubeTemplatePreview &preview)
{
	YouTubeThumbnail thumbnail;
	QDialog confirmation(this);
	confirmation.setWindowTitle(text("TargetEdit.YouTubeReuse", "Prepare a reservation"));
	auto *layout = new QVBoxLayout(&confirmation);
	auto *form = new QFormLayout();
	layout->addLayout(form);

	auto *title = new QLineEdit(preview.title, &confirmation);
	title->setObjectName(QStringLiteral("dskReservationTitle"));
	title->setMaxLength(100);
	form->addRow(text("TargetEdit.YouTubeReservationTitle", "Broadcast title"), title);
	auto *stream = new QLabel(preview.horizontalStream, &confirmation);
	stream->setTextFormat(Qt::PlainText);
	stream->setWordWrap(true);
	form->addRow(text("TargetEdit.YouTubeHorizontalStream", "Horizontal YouTube stream"), stream);

	const bool dual = !preview.verticalStream.isEmpty();
	if (dual) {
		auto *vertical = new QLabel(preview.verticalStream, &confirmation);
		vertical->setTextFormat(Qt::PlainText);
		vertical->setWordWrap(true);
		form->addRow(text("TargetEdit.YouTubeVerticalStream", "Vertical stream key"), vertical);
	}

	auto *visibility = new QComboBox(&confirmation);
	visibility->setObjectName(QStringLiteral("dskReservationVisibility"));
	visibility->addItem(text("TargetEdit.YouTubeReusePrivate", "Private"), QStringLiteral("private"));
	visibility->addItem(text("TargetEdit.YouTubeReuseUnlisted", "Unlisted"), QStringLiteral("unlisted"));
	visibility->addItem(text("TargetEdit.YouTubeReusePublic", "Public"), QStringLiteral("public"));
	visibility->setCurrentIndex(qMax(0, visibility->findData(preview.privacy)));
	form->addRow(text("TargetEdit.YouTubeReuseVisibility", "Visibility"), visibility);

	const QString on = text("TargetEdit.YouTubeReuseOn", "On");
	const QString off = text("TargetEdit.YouTubeReuseOff", "Off");
	auto *autoStart = new QCheckBox(&confirmation);
	autoStart->setObjectName(QStringLiteral("dskReservationAutoStart"));
	autoStart->setChecked(preview.autoStart && !dual);
	autoStart->setEnabled(!dual);
	form->addRow(text("TargetEdit.YouTubeReuseAutoStart", "Auto-start"), autoStart);
	form->addRow(text("TargetEdit.YouTubeReuseAutoStop", "Auto-stop"), new QLabel(preview.autoStop ? on : off, &confirmation));

	const auto now = QDateTime::currentDateTime();
	const auto minute = youtubeReservationMinute(now);
	auto *schedule = new QDateTimeEdit(minute.addSecs(15 * 60), &confirmation);
	schedule->setDisplayFormat(QStringLiteral("yyyy/MM/dd HH:mm"));
	// Keep the one-minute lead time without clamping to invisible seconds.
	schedule->setMinimumDateTime(minute.addSecs(now == minute ? 60 : 120));
	schedule->setCalendarPopup(true);
	form->addRow(text("TargetEdit.YouTubeReuseScheduled", "Scheduled start (local time)"), schedule);
	form->addRow(text("YouTubeThumbnail.Optional", "Thumbnail (optional)"),
		     youtubeThumbnailPicker(&confirmation, thumbnail));

	auto *note = new QLabel(dual ? text("TargetEdit.YouTubeReuseConfirmHelp",
						"The horizontal key is assigned automatically. Open the reservation in Studio and select the vertical key shown above before sending.")
				      : text("TargetEdit.YouTubeReservationHorizontalHelp",
					     "The horizontal key is assigned automatically. To show horizontal video only, turn off vertical streaming in YouTube Studio."),
			       &confirmation);
	note->setWordWrap(true);
	layout->addWidget(note);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &confirmation);
	buttons->button(QDialogButtonBox::Ok)->setText(text("TargetEdit.YouTubeReuseCreate", "Create broadcast"));
	buttons->button(QDialogButtonBox::Cancel)->setText(text("TargetEdit.Cancel", "Cancel"));
	connect(buttons, &QDialogButtonBox::accepted, &confirmation, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &confirmation, &QDialog::reject);
	layout->addWidget(buttons);
	auto *create = buttons->button(QDialogButtonBox::Ok);
	create->setEnabled(!title->text().trimmed().isEmpty());
	connect(title, &QLineEdit::textChanged, create, [create](const QString &value) {
		create->setEnabled(!value.trimmed().isEmpty());
	});
	confirmation.resize(490, confirmation.sizeHint().height());
	if (confirmation.exec() != QDialog::Accepted) {
		oauthConnector_->cancelYouTubeTemplate();
		updatePlatformHint();
		return;
	}
	oauthConnector_->createYouTubeTemplate(youtubeReservationMinute(schedule->dateTime()),
					       {title->text(), visibility->currentData().toString(), autoStart->isChecked(), std::move(thumbnail)});
	if (oauthConnector_->isCreatingYouTubeTemplate() || oauthConnector_->isUploadingYouTubeThumbnail())
		updatePlatformHint();
}

void TargetEditDialog::showYouTubeTemplateResult(YouTubeTemplateOutcome outcome, const QString &broadcastId,
						 const QString &verticalStreamLabel)
{
	updatePlatformHint();

	QString message;
	switch (outcome) {
	case YouTubeTemplateOutcome::Created:
		message = text("TargetEdit.YouTubeReuseCreated", "Broadcast created.");
		break;
	case YouTubeTemplateOutcome::InvalidDestination: {
		QString error;
		if (!validateForSave(&error))
			message = validationMessageForDisplay(error);
		else
			message = text("TargetEdit.ValidationTitle", "Check destination settings");
		break;
	}
	case YouTubeTemplateOutcome::InvalidServer:
		message = text("TargetEdit.ValidationDualServer", "Choose YouTube stream keys with an RTMPS server for both outputs.");
		break;
	case YouTubeTemplateOutcome::PendingStreamMissing:
		message = text("TargetEdit.YouTubePendingStreamMissing",
			       "The previous horizontal stream is missing. Check the original channel and reservation in Studio. Only clear this check if the stream has been retired. No broadcast will be deleted.");
		break;
	case YouTubeTemplateOutcome::PendingOtherStream:
		message = text("TargetEdit.YouTubePendingOtherStream",
			       "A previous reservation is unconfirmed. Select its original horizontal key and check the reservation before creating another.");
		break;
	case YouTubeTemplateOutcome::VerticalStreamUnavailable:
		message = text("TargetEdit.YouTubeReservationVerticalUnavailable",
			       "Select an idle vertical stream key from the same YouTube account, different from the horizontal key.");
		break;
	case YouTubeTemplateOutcome::StreamUnavailable:
		message = text("TargetEdit.YouTubeReuseStreamUnavailable",
			       "Select a reusable horizontal key that is not currently receiving video, then try again.");
		break;
	case YouTubeTemplateOutcome::LoginRequired:
		message = text("TargetEdit.YouTubeRefreshLoginRequired",
			       "YouTube authorization has expired or been revoked. Reconnect your YouTube account to load streams.");
		break;
	case YouTubeTemplateOutcome::LookupFailed:
		message = text("TargetEdit.YouTubeReuseLookupFailed", "Could not read your previous broadcasts from YouTube. Try again.");
		break;
	case YouTubeTemplateOutcome::CreateFailed:
		message = text("TargetEdit.YouTubeReuseCreateFailed", "YouTube rejected the reservation. Check the source settings in YouTube Studio.");
		break;
	case YouTubeTemplateOutcome::CreateUnconfirmed:
		message = text("TargetEdit.YouTubeReuseCreateUnconfirmed",
			       "YouTube did not confirm creation. Select Create from previous stream settings again to check upcoming broadcasts before retrying.");
		break;
	case YouTubeTemplateOutcome::BindingUnconfirmed:
		message = text("TargetEdit.YouTubeReuseBindingUnconfirmed",
			       "The broadcast was created. Check the horizontal key and Auto-start in Studio.");
		break;
	case YouTubeTemplateOutcome::PrivacyMismatch:
		message = text("TargetEdit.YouTubeReusePrivacyMismatch",
			       "The broadcast visibility differs from your selection. Check visibility in YouTube Studio immediately, then verify the horizontal key and Auto-start before sending video.");
		break;
	case YouTubeTemplateOutcome::PrivacyUnconfirmed:
		message = text("TargetEdit.YouTubeReusePrivacyUnconfirmed",
			       "YouTube did not confirm the broadcast visibility. Check visibility in YouTube Studio first, then verify the horizontal key and Auto-start before sending video.");
		break;
	case YouTubeTemplateOutcome::AutoStartUnconfirmed:
		message = text("TargetEdit.YouTubeReuseAutoStartUnconfirmed",
			       "The horizontal key is assigned, but Auto-start could not be verified. Check it in Studio before sending video.");
		break;
	case YouTubeTemplateOutcome::ActiveKeyConflict:
		message = text("TargetEdit.YouTubeReuseActiveConflict", "A selected key is already assigned to an active YouTube broadcast. Check Studio and choose another key.");
		break;
	case YouTubeTemplateOutcome::KeyConflict:
		message = text("TargetEdit.YouTubeReuseKeyConflict",
			       "An upcoming broadcast on this horizontal key already has Auto-start on. Open that broadcast in Studio to review it.");
		break;
	case YouTubeTemplateOutcome::VerticalKeyConflict:
		message = text("TargetEdit.YouTubeReuseVerticalKeyConflict",
			       "An upcoming broadcast on this vertical key has Auto-start on. Check it in Studio before sending video.");
		break;
	case YouTubeTemplateOutcome::ExistingReservation:
		message = text("TargetEdit.YouTubeReuseExisting", "A matching reservation already exists. Open it in Studio and check the stream keys and Auto-start.");
		break;
	case YouTubeTemplateOutcome::ExistingAmbiguous:
		message = text("TargetEdit.YouTubeReuseExistingAmbiguous",
			       "Several broadcasts match this minute. No reservation was created. Choose a broadcast to check in YouTube Studio.");
		break;
	case YouTubeTemplateOutcome::RecoveredReservation:
		message = text("TargetEdit.YouTubeReuseRecovered",
			       "The reservation was found. Check visibility, the stream keys and Auto-start in Studio. Then confirm that you checked it here.");
		break;
	case YouTubeTemplateOutcome::RecoveredKeysUnconfirmed:
		message = text("TargetEdit.YouTubeReuseRecoveredKeysUnconfirmed",
			       "The reservation was found, but the current vertical key could not be matched to the original selection. Check both keys and Auto-start in Studio before sending video.");
		break;
	case YouTubeTemplateOutcome::PendingAmbiguous:
		message = text("TargetEdit.YouTubeReuseAmbiguous",
			       "The last reservation could not be identified reliably. Check the title, time and stream keys in Studio before clearing this check.");
		break;
	case YouTubeTemplateOutcome::PendingNotFound:
		message = text("TargetEdit.YouTubeReusePendingNotFound",
			       "The last reservation could not be confirmed. Check YouTube Studio before clearing it and trying again.");
		break;
	case YouTubeTemplateOutcome::PendingOwnerReview:
		message = text("TargetEdit.YouTubeReuseOwnerReview",
			       "This reservation still needs confirmation on the original destination. Use Prepare a reservation there with the original horizontal key.");
		break;
	case YouTubeTemplateOutcome::PendingCleared:
		message = text("TargetEdit.YouTubeReusePendingCleared",
			       "Previous creation check cleared. Select Create from previous stream settings to start again.");
		break;
	case YouTubeTemplateOutcome::ReservationCheckFailed:
		message = text("TargetEdit.YouTubeReuseCheckFailed", "Could not verify your upcoming broadcasts. Try checking again before creating the reservation.");
		break;
	case YouTubeTemplateOutcome::InvalidSchedule:
		message = text("TargetEdit.YouTubeReuseScheduleInvalid", "Choose a future scheduled start time and try again.");
		break;
	case YouTubeTemplateOutcome::PermissionDenied:
		message = text("TargetEdit.YouTubeReusePermissionDenied",
			       "YouTube did not allow this reservation. Check live streaming permissions for this channel in Studio and reconnect if needed.");
		break;
	case YouTubeTemplateOutcome::ReservationLimit:
		message = text("TargetEdit.YouTubeReuseLimit", "YouTube's reservation limit was reached. Review upcoming broadcasts in Studio.");
		break;
	case YouTubeTemplateOutcome::RateLimited:
		message = text("TargetEdit.YouTubeReuseRateLimited", "YouTube's request limit was reached. Wait and try again.");
		break;
	case YouTubeTemplateOutcome::ReservationBusy:
		message = text("TargetEdit.YouTubeReuseBusy", "Another window is checking or creating a reservation for this key. Finish there and try again.");
		break;
	case YouTubeTemplateOutcome::StorageUnavailable:
		message = text("TargetEdit.YouTubeReuseStorageUnavailable",
			       "Could not read or save the reservation check. Make sure OBS can write to its settings folder and try again.");
		break;
	}
	const bool created = outcome == YouTubeTemplateOutcome::Created;
	const bool recovered = outcome == YouTubeTemplateOutcome::RecoveredReservation ||
			       outcome == YouTubeTemplateOutcome::RecoveredKeysUnconfirmed;
	const bool configurationAvailable = created || outcome == YouTubeTemplateOutcome::RecoveredReservation ||
		outcome == YouTubeTemplateOutcome::BindingUnconfirmed || outcome == YouTubeTemplateOutcome::AutoStartUnconfirmed;
	QStringList nextSteps;
	const auto thumbnailStatus = oauthConnector_->youtubeThumbnailStatus(broadcastId);
	if (thumbnailStatus == YouTubeThumbnailStatus::Uploaded)
		nextSteps.append(text("YouTubeThumbnail.Uploaded", "Thumbnail saved."));
	else if (thumbnailStatus == YouTubeThumbnailStatus::Failed)
		nextSteps.append(text("YouTubeThumbnail.Failed", "Thumbnail upload could not be confirmed. The reservation is available. Retry just the image or check it in Studio."));
	if (configurationAvailable && !verticalStreamLabel.isEmpty()) {
		nextSteps.append(text("TargetEdit.YouTubeVerticalName", "Vertical stream key name: %1").arg(verticalStreamLabel));
		nextSteps.append(text("TargetEdit.YouTubeReuseVerticalNext",
				      "Check the vertical key before sending. If needed, set the vertical preview to Encoder in Studio and select the vertical key. Sending early may start horizontal only."));
	}
	if (configurationAvailable)
		nextSteps.append(text("TargetEdit.YouTubeReuseSaveNext",
				      "If you changed a key in this destination editor, save the destination before sending."));

	authStatus_->setText(nextSteps.isEmpty() ? message : message + QLatin1Char('\n') + nextSteps.join(QLatin1Char('\n')));
	const bool retired = outcome == YouTubeTemplateOutcome::PendingStreamMissing;
	const bool reviewPending = outcome == YouTubeTemplateOutcome::PendingNotFound;
	const bool ambiguous = outcome == YouTubeTemplateOutcome::PendingAmbiguous;
	const bool chooseCandidate = ambiguous || outcome == YouTubeTemplateOutcome::ExistingAmbiguous;
	const bool openManage = retired || reviewPending || chooseCandidate ||
		outcome == YouTubeTemplateOutcome::CreateUnconfirmed ||
		outcome == YouTubeTemplateOutcome::ReservationLimit || outcome == YouTubeTemplateOutcome::PermissionDenied;
	if (broadcastId.isEmpty() && !openManage)
		return;
	QMessageBox result(this);
	result.setWindowTitle(text("TargetEdit.YouTubeReuse", "Prepare a reservation"));
	if (outcome == YouTubeTemplateOutcome::PrivacyMismatch || outcome == YouTubeTemplateOutcome::PrivacyUnconfirmed)
		result.setIcon(QMessageBox::Warning);
	result.setTextFormat(Qt::PlainText);
	result.setText(message);
	if (!nextSteps.isEmpty())
		result.setInformativeText(nextSteps.join(QStringLiteral("\n\n")));
	auto *open = result.addButton(text("TargetEdit.YouTubeReuseOpenStudio", "Open in YouTube Studio"), QMessageBox::AcceptRole);
	QPushButton *clear = nullptr;
	if (retired)
		clear = result.addButton(text("TargetEdit.YouTubeRetiredStreamClear", "I checked Studio and the previous stream is retired"),
					 QMessageBox::ActionRole);
	if (reviewPending)
		clear = result.addButton(text("TargetEdit.YouTubeReusePendingClear", "I checked Studio: no reservation"), QMessageBox::ActionRole);
	if (ambiguous)
		clear = result.addButton(text("TargetEdit.YouTubeReuseAmbiguousClear", "I checked the matches in Studio"), QMessageBox::ActionRole);
	auto *acknowledge = recovered ? result.addButton(text("TargetEdit.YouTubeReuseAcknowledge", "I checked this reservation in Studio"),
							 QMessageBox::ActionRole) : nullptr;
	QPushButton *retryThumbnail = nullptr;
	QPushButton *replaceThumbnail = nullptr;
	if (thumbnailStatus == YouTubeThumbnailStatus::Failed)
		retryThumbnail = result.addButton(text("YouTubeThumbnail.Retry", "Retry thumbnail"), QMessageBox::ActionRole);
	if (oauthConnector_->canUploadYouTubeThumbnail(broadcastId) &&
	    (!created || thumbnailStatus == YouTubeThumbnailStatus::Failed))
		replaceThumbnail = result.addButton(text("YouTubeThumbnail.Replace", "Replace thumbnail…"), QMessageBox::ActionRole);
	auto *close = result.addButton(QMessageBox::Close);
	if (created)
		close->setText(text("TargetEdit.YouTubeReuseDone", "Done"));
	result.setDefaultButton(close);
	for (;;) {
		result.exec();
		if (retryThumbnail && result.clickedButton() == retryThumbnail &&
		    oauthConnector_->uploadYouTubeThumbnail(broadcastId)) {
			updatePlatformHint();
			return;
		}
		if (!replaceThumbnail || result.clickedButton() != replaceThumbnail)
			break;
		YouTubeThumbnail image;
		QDialog replacement(this);
		replacement.setWindowTitle(text("YouTubeThumbnail.Replace", "Replace thumbnail…"));
		auto *layout = new QVBoxLayout(&replacement);
		auto *notice = new QLabel(text("YouTubeThumbnail.ReplaceHelp",
					       "This replaces the thumbnail of the reservation you just reviewed."), &replacement);
		notice->setWordWrap(true);
		layout->addWidget(notice);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &replacement);
		auto *save = buttons->button(QDialogButtonBox::Save);
		save->setText(text("YouTubeThumbnail.Save", "Save thumbnail"));
		layout->addWidget(youtubeThumbnailPicker(&replacement, image, save));
		connect(buttons, &QDialogButtonBox::accepted, &replacement, [&replacement, &image]() {
			if (image.valid())
				replacement.accept();
		});
		connect(buttons, &QDialogButtonBox::rejected, &replacement, &QDialog::reject);
		layout->addWidget(buttons);
		if (replacement.exec() == QDialog::Accepted && oauthConnector_->uploadYouTubeThumbnail(broadcastId, image)) {
			updatePlatformHint();
			return;
		}
	}
	oauthConnector_->discardYouTubeThumbnail(broadcastId);
	if (acknowledge && result.clickedButton() == acknowledge) {
		oauthConnector_->acknowledgeYouTubeReservation(broadcastId);
	} else if (clear && result.clickedButton() == clear) {
		const auto review = retired ? YouTubeReservationReview::RetiredStream :
				    ambiguous ? YouTubeReservationReview::Ambiguous : YouTubeReservationReview::Missing;
		if (oauthConnector_->prepareYouTubeTemplate(acceptedTarget(), review))
			updatePlatformHint();
	} else if (result.clickedButton() == open) {
		QString studioId = broadcastId;
		const auto &candidates = oauthConnector_->youtubeReservationCandidates();
		if (chooseCandidate && !candidates.isEmpty()) {
			QStringList choices{text("TargetEdit.YouTubeReuseAllBroadcasts", "All broadcasts in Studio")};
			QStringList ids{QString()};
			for (auto it = candidates.cbegin(); it != candidates.cend(); ++it) {
				choices.append(it.key() + QStringLiteral("  ") + it.value().simplified());
				ids.append(it.key());
			}
			bool selected = false;
			const auto choice = QInputDialog::getItem(this, result.windowTitle(),
				text("TargetEdit.YouTubeReuseChooseBroadcast", "Choose a broadcast to review in Studio"),
				choices, 0, false, &selected);
			if (!selected)
				return;
			// This selection only opens Studio. It never confirms or changes a reservation.
			studioId = ids.value(choices.indexOf(choice));
		}
		const QUrl url(studioId.isEmpty() ? QStringLiteral("https://studio.youtube.com/")
						  : QStringLiteral("https://studio.youtube.com/video/") + studioId + QStringLiteral("/livestreaming"));
		if (!QDesktopServices::openUrl(url))
			authStatus_->setText(text("TargetEdit.YouTubeReuseBrowserFailed", "Could not open Studio. Find the broadcast under Manage."));
		else if (created)
			oauthConnector_->acknowledgeYouTubeReservation(broadcastId, false);
	} else if (created && result.clickedButton() == close) {
		oauthConnector_->acknowledgeYouTubeReservation(broadcastId, false);
	}
}

void TargetEditDialog::handleOAuthFinished(const OAuthConnectionResult &result)
{
	const bool revealSelection = result.youtubeStreamRefresh && std::exchange(revealRefreshedStreamSelection_, false);
	const TargetAuthMode currentAuthMode = targetAuthModeFromString(authMode_->currentData().toString());
	const QString currentPlatformId = platform_->currentData().toString();
	if (result.authMode != currentAuthMode || !platformSupportsAuthMode(currentPlatformId, result.authMode)) {
		updatePlatformHint();
		authStatus_->setText(text(
			"TargetEdit.AuthIgnoredResult",
			"An OAuth result was ignored because the selected platform or login mode changed."));
		return;
	}
	if (result.youtubeStreamRefresh) {
		updatePlatformHint();
		// Only a complete list can establish that a selected entry disappeared.
		if (result.youtubeLoginRequired) {
			authStatus_->setText(text("TargetEdit.YouTubeRefreshLoginRequired",
				"YouTube authorization has expired or been revoked. Reconnect your YouTube account to load streams."));
		} else if (!result.errorMessage.isEmpty() || !result.youtubeStreamLookupWarning.isEmpty()) {
			authStatus_->setText(text("TargetEdit.YouTubeRefreshIncomplete",
				"The YouTube stream key list could not be fully loaded. Use Refresh YouTube stream keys to retry."));
		} else {
			setYouTubeStreamOptions(result.youtubeStreams, true, false);
			const auto warning = verticalSelectionWarning(acceptedTarget());
			if (!warning.isEmpty()) {
				authStatus_->setText(warning);
			} else if (result.youtubeStreams.isEmpty()) {
				authStatus_->setText(text("TargetEdit.YouTubeRefreshEmpty", "No reusable YouTube stream keys were found."));
			} else {
				authStatus_->setText(text("TargetEdit.YouTubeRefreshLoaded",
					"Found %1 reusable YouTube stream keys. Select by name and press Save to keep your choice.")
					.arg(result.youtubeStreams.size()));
			}
			if (revealSelection && !result.youtubeStreams.isEmpty()) {
				auto *selector = !youtubeVerticalStream_->isHidden() &&
						 (!warning.isEmpty() || youtubeStream_->isHidden())
						 ? youtubeVerticalStream_ : youtubeStream_;
				if (isActiveWindow() && selector->isVisible() && selector->isEnabled()) {
					selector->setFocus();
					selector->showPopup();
				}
			}
		}
		return;
	}
	if (!result.errorMessage.isEmpty()) {
		const bool preserved = hasConnectedOAuthAccount(result.authMode);
		const QString message = oauthErrorForDisplay(result.errorMessage);
		updatePlatformHint();
		authStatus_->setText(preserved
					     ? text("TargetEdit.AuthReconnectFailed",
						    "Reconnect failed; the saved connection was not changed. %1")
						       .arg(message)
					     : message);
		return;
	}

	const bool reconnectYouTube = disconnectedMode_ == TargetAuthMode::YouTubeOAuth || loadedInactiveYouTube_;
	authAccountName_ = result.accountName;
	oauthConnectedThisEdit_ = true;
	disconnectedMode_ = TargetAuthMode::ManualRtmp;
	connectedAuthMode_ = result.authMode;
	oauthRefreshToken_ = result.refreshToken;
	if (isPublisherManagedAuth(result.authMode)) {
		// A login without a refresh token must not keep the previous account's one.
		if (oauthRefreshToken_.trimmed().isEmpty())
			oauthRefreshTokenRef_.clear();
		oauthClientIdValue_.clear();
		oauthClientSecretValue_.clear();
		oauthClientSecretRef_.clear();
	}
	if (!result.serverUrl.isEmpty()) {
		serverFollowsPlatform_ = true;
		server_->setText(result.serverUrl);
	}
	if (!result.streamKey.isEmpty())
		streamKey_->setText(result.streamKey);
	if (result.authMode == TargetAuthMode::YouTubeOAuth) {
		const bool preserveExistingKey = reconnectYouTube || !lineTextOrEmpty(streamKey_).trimmed().isEmpty() ||
						 !authCredentialRef_.trimmed().isEmpty();
		// Interactive login may have switched channels. A reference alone is not proof
		// of membership. Only edit local fields here, leaving Cancel and the vault intact.
		showStreamKey_->setChecked(false);
		resetYouTubeStreamOptions();
		const auto listed = [&](const QString &key) {
			return !key.isEmpty() && std::any_of(result.youtubeStreams.cbegin(), result.youtubeStreams.cend(),
				[&](const YouTubeStreamOption &stream) { return stream.streamKey == key; });
		};
		youtubeReselectKey_ = preserveExistingKey && !listed(lineTextOrEmpty(streamKey_).trimmed());
		if (youtubeReselectKey_) {
			authCredentialRef_.clear();
			streamKey_->clear();
		}
		if (!listed(savedVerticalKey_)) {
			savedVerticalKey_.clear();
			savedVerticalKeyRef_.clear();
			savedVerticalServer_.clear();
		}
		setYouTubeStreamOptions(result.youtubeStreams, preserveExistingKey);
	}
	if (name_->text().trimmed().isEmpty() ||
	    name_->text().trimmed() == text("TargetEdit.NewTarget", "New Target"))
		name_->setText(result.accountName.isEmpty()
				       ? platformDisplayName(
						 platforms_.presetById(platform_->currentData().toString()))
				       : result.accountName);
	// Login changes credentials only. Keep both automatic start policies.
	updatePlatformHint();
	const bool hasStreamKey = !lineTextOrEmpty(streamKey_).trimmed().isEmpty() ||
				  (!authCredentialRef_.trimmed().isEmpty() &&
				   matchesSavedEndpoint(lineTextOrEmpty(server_).trimmed(), comboDataOr(platform_, QStringLiteral("custom"))));
	if (result.authMode == TargetAuthMode::YouTubeOAuth && !hasStreamKey) {
		QString message = result.youtubeStreams.isEmpty()
				  ? text("TargetEdit.AuthConnectedNoStreams",
					 "Connected as %1. No reusable RTMP streams were returned; enter a YouTube stream key manually, then Save.")
					    .arg(result.accountName)
				  : text("TargetEdit.AuthConnectedChooseStream",
					 "Connected as %1. Choose a reusable YouTube stream or enter a key manually, then Save.")
					    .arg(result.accountName);
		if (!result.youtubeStreamLookupWarning.isEmpty())
			message += QStringLiteral(" ") + result.youtubeStreamLookupWarning;
		authStatus_->setText(message);
		return;
	}

	QString message = result.authMode == TargetAuthMode::YouTubeOAuth && !result.youtubeStreams.isEmpty()
				  ? text("TargetEdit.AuthConnectedStreamsLoaded",
					 "Connected as %1. %2 reusable YouTube stream(s) loaded; review the selection, then press Save.")
					    .arg(result.accountName)
					    .arg(result.youtubeStreams.size())
				  : text("TargetEdit.AuthConnectedReview",
					 "Connected as %1. Review the settings, then press Save.")
					    .arg(result.accountName);
	if (!result.youtubeStreamLookupWarning.isEmpty())
		message += QStringLiteral(" ") + result.youtubeStreamLookupWarning;
	authStatus_->setText(message);
}

const YouTubeStreamOption *TargetEditDialog::selectedYouTubeVerticalStream() const
{
	const int index = youtubeVerticalStream_->currentIndex() > 0 ? youtubeVerticalStream_->currentData().toInt() : -1;
	return index >= 0 && index < youtubeStreams_.size() ? &youtubeStreams_.at(index) : nullptr;
}

void TargetEditDialog::resetYouTubeStreamOptions()
{
	youtubeReselectVertical_ = false;
	youtubeStreams_.clear();
	if (youtubeVerticalStream_) {
		const QSignalBlocker blocker(youtubeVerticalStream_);
		youtubeVerticalStream_->clear();
		youtubeVerticalStream_->addItem(savedVerticalKey_.isEmpty() && savedVerticalKeyRef_.isEmpty()
			? text("TargetEdit.YouTubeSelectVertical", "Select the vertical stream")
			: text("TargetEdit.YouTubeSavedVertical", "Keep saved vertical stream"), -1);
	}
	if (!youtubeStream_)
		return;
	const QSignalBlocker blocker(youtubeStream_);
	youtubeStream_->clear();
	youtubeStream_->addItem(text("TargetEdit.YouTubeManualKey",
				     "Manual key (including single-use streams)"),
			       -1);
	youtubeStream_->setCurrentIndex(0);
}

void TargetEditDialog::setYouTubeStreamOptions(QVector<YouTubeStreamOption> streams, bool preserveExistingKey,
					      bool applySelection)
{
	const QString existingKey = lineTextOrEmpty(streamKey_);
	const auto *selectedVertical = selectedYouTubeVerticalStream();
	const bool unresolved = youtubeReselectVertical_;
	const bool unsaved = selectedVertical && selectedVertical->streamKey != savedVerticalKey_;
	const QString verticalKey = selectedVertical ? selectedVertical->streamKey : savedVerticalKey_;
	resetYouTubeStreamOptions();
	youtubeStreams_ = streams;
	int matchingIndex = -1;
	{
		const QSignalBlocker blocker(youtubeStream_);
		const QSignalBlocker verticalBlocker(youtubeVerticalStream_);
		for (int i = 0; i < youtubeStreams_.size(); ++i) {
			const YouTubeStreamOption &stream = youtubeStreams_.at(i);
			youtubeStream_->addItem(youtubeStreamOptionLabel(stream), i);
			youtubeVerticalStream_->addItem(youtubeStreamOptionLabel(stream), i);
			if (!unresolved && !verticalKey.isEmpty() && verticalKey == stream.streamKey)
				youtubeVerticalStream_->setCurrentIndex(i + 1);
			if (!existingKey.isEmpty() && stream.streamKey == existingKey)
				matchingIndex = i + 1;
		}
		if (matchingIndex > 0)
			youtubeStream_->setCurrentIndex(matchingIndex);
		else if (!preserveExistingKey && !youtubeStreams_.isEmpty())
			youtubeStream_->setCurrentIndex(1);
		else
			youtubeStream_->setCurrentIndex(0);
	}
	youtubeReselectVertical_ = unresolved || (unsaved && !selectedYouTubeVerticalStream());
	if (applySelection && youtubeStream_->currentIndex() > 0)
		applySelectedYouTubeStream(youtubeStream_->currentIndex());
	updatePlatformHint();
}

void TargetEditDialog::applySelectedYouTubeStream(int index)
{
	if (index <= 0 || !youtubeStream_)
		return;
	const int streamIndex = youtubeStream_->itemData(index).toInt();
	if (streamIndex < 0 || streamIndex >= youtubeStreams_.size())
		return;
	const YouTubeStreamOption &stream = youtubeStreams_.at(streamIndex);
	serverFollowsPlatform_ = true;
	server_->setText(stream.serverUrl);
	streamKey_->setText(stream.streamKey);
}

bool TargetEditDialog::needsTitleReconnect(TargetAuthMode authMode) const
{
	// Connections made before titles used them saved only the stream key.
	return isPublisherManagedAuth(authMode) && hasConnectedOAuthAccount(authMode) &&
	       (!oauthClientIdValue_.isEmpty() ||
		(oauthRefreshToken_.trimmed().isEmpty() && oauthRefreshTokenRef_.trimmed().isEmpty()));
}

bool TargetEditDialog::hasConnectedOAuthAccount(TargetAuthMode authMode) const
{
	if (authMode == TargetAuthMode::TwitchOAuth)
		return !authAccountName_.trimmed().isEmpty() || !authCredentialRef_.trimmed().isEmpty();
	if (authMode == TargetAuthMode::KickOAuth)
		return !authAccountName_.trimmed().isEmpty() || !authCredentialRef_.trimmed().isEmpty();
	if (authMode == TargetAuthMode::YouTubeOAuth)
		return !authAccountName_.trimmed().isEmpty() || !oauthRefreshToken_.trimmed().isEmpty() ||
		       !oauthRefreshTokenRef_.trimmed().isEmpty();
	return false;
}

} // namespace dsk
