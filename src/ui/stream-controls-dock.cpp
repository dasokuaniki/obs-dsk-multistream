#include "ui/stream-controls-dock.hpp"
#include "ui/localized-text.hpp"
#include "ui/stream-display-text.hpp"
#include "ui/youtube-thumbnail-image.hpp"
#include "core/http-client.hpp"

#include "ui/stream-control-visuals.hpp"
#include "ui/button-height-style.hpp"
#include "ui/stream-control-assets.hpp"
#include "ui/stream-controls-state.hpp"

#include "core/diagnostics.hpp"
#include "core/oauth-provider.hpp"
#include "core/youtube-api-warning.hpp"
#include "core/youtube-broadcast-selector.hpp"
#include "core/youtube-start-reservation.hpp"

#include <obs.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <QDateTime>
#include <QComboBox>
#include <QDesktopServices>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QPixmap>
#include <QScrollArea>
#include <QSizePolicy>
#include <QSet>
#include <QShowEvent>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>

namespace dsk {
namespace {

class StreamRowsScrollArea final : public QScrollArea {
public:
	explicit StreamRowsScrollArea(QWidget *parent) : QScrollArea(parent)
	{
		viewport()->installEventFilter(this);
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		if ((watched == viewport() && event->type() == QEvent::Resize) ||
		    (watched == widget() && event->type() == QEvent::LayoutRequest)) {
			if (auto *rows = widget(); rows && rows->layout()) {
				auto *layout = rows->layout();
				const int height = layout->hasHeightForWidth()
							 ? layout->heightForWidth(viewport()->width())
							 : layout->minimumSize().height();
				if (height >= 0 && rows->minimumHeight() != height)
					rows->setMinimumHeight(height);
			}
		}
		return QScrollArea::eventFilter(watched, event);
	}
};

struct ObsNativeStreamInfo {
	bool available = false;
	QString platformId = "custom";
	QString serviceName = "OBS Native Stream";
	QString accountLabel;
	QString detail = "OBS native stream";
};

bool isRunning(const OutputTarget &target)
{
	return target.state == TargetState::Live || target.state == TargetState::Starting;
}

bool isRunning(const OutputTarget &target, const TargetRuntimeStatus &runtime)
{
	return isRunning(target) || runtimeTransportIsRunning(runtime);
}

bool isBusy(const OutputTarget &target, const TargetRuntimeStatus &runtime)
{
	return target.state == TargetState::Starting || target.state == TargetState::Stopping || runtimeTransportIsBusy(runtime);
}

bool hasYouTubeApiLogin(const OutputTarget &target)
{
	return target.authMode == TargetAuthMode::YouTubeOAuth &&
	       oauthHasUsableClientCredentials(target.authMode, target.oauthClientId, target.oauthClientSecret,
					     target.oauthClientSecretRef) &&
	       (!target.oauthRefreshToken.trimmed().isEmpty() || !target.oauthRefreshTokenRef.trimmed().isEmpty());
}

QString rowDetailText(const OutputTarget &target, const TargetRuntimeStatus &runtime, bool suppressIndependentTwitch = false)
{
	if (shouldSuppressIndependentTwitchTarget(target, suppressIndependentTwitch) && !isRunning(target, runtime))
		return localizedText("Controls.TwitchManaged", "Handled by OBS Twitch Dual Format");
	if (runtime.dualOutputHasFailure)
		return streamDetailForDisplay(runtimeStatusDetail(target, runtime));
	if (runtimeHasSession(runtime) || runtimeTransportIsRunning(runtime)) {
		if (target.youtubeDualOutput && runtime.platform == PlatformLiveState::RtmpSignalOnly && !hasStudioBroadcastStatus(runtime))
			return localizedText("Stream.YouTubeDualSending", "Sending both feeds · Check YouTube Studio");
		if (target.youtubeDualOutput || runtime.transport == TransportState::Starting ||
		    runtime.transport == TransportState::Stopping || runtime.transport == TransportState::Reconnecting)
			return streamDetailForDisplay(runtimeStatusDetail(target, runtime));
		if (isYouTubeTarget(target) && runtimeTransportIsRunning(runtime) &&
		    runtimePlatformIsWarning(runtime.platform)) {
			switch (runtime.platform) {
			case PlatformLiveState::AuthExpired:
				return localizedText("Controls.YoutubeExpired", "YouTube preparing - login expired");
			case PlatformLiveState::NeedsManualStart:
				return localizedText("Controls.YoutubeManual", "YouTube preparing - start in Studio");
			case PlatformLiveState::QuotaBlocked:
				return localizedText("Controls.YoutubeQuota", "YouTube preparing - API quota");
			case PlatformLiveState::BroadcastMismatch:
				return localizedText("Controls.YoutubeMismatch", "YouTube preparing - key mismatch");
			case PlatformLiveState::MultipleBroadcasts:
				return localizedText("Controls.YoutubeMultiple", "YouTube preparing - multiple broadcasts");
			case PlatformLiveState::WaitingForSignal:
				return localizedText("Controls.YoutubeSignal", "YouTube preparing - waiting for signal");
			case PlatformLiveState::Failed:
				return localizedText("Controls.YoutubeWarning", "YouTube preparing - API warning");
			case PlatformLiveState::Preparing:
				return localizedText("Controls.YoutubePreparing", "YouTube preparing");
			case PlatformLiveState::RtmpSignalOnly:
				if (hasStudioBroadcastStatus(runtime))
					return streamDetailForDisplay(runtime.platformMessage);
				[[fallthrough]];
			case PlatformLiveState::Unknown:
				return localizedText("Controls.YoutubeChecking", "Checking YouTube Live");
			case PlatformLiveState::NotApplicable:
			case PlatformLiveState::Testing:
			case PlatformLiveState::LiveStarting:
			case PlatformLiveState::Live:
				break;
			}
		}
		return streamDetailForDisplay(runtimeStatusDetail(target, runtime));
	}
	if (target.state == TargetState::Error ||
	    (!target.lastError.trimmed().isEmpty() && !targetHasYouTubeApiWarning(target)))
		return streamDetailForDisplay(target.lastError.isEmpty() ? QStringLiteral("Output error.") : target.lastError);
	if (!target.enabled)
		return localizedText("Status.AutoOff", "Auto start off");
	if (targetHasLiveYouTubeApiWarning(target) || targetHasYouTubeApiWarning(target))
		return targetHasExpiredYouTubeLoginWarning(target)
			       ? localizedText("Controls.LoginAgain", "Log in to YouTube again.")
			       : localizedText("Controls.CheckStudio", "Check YouTube Studio.");
	if (target.state == TargetState::Stopped) {
		QString error;
		if (!validateOutputTargetConfig(target, &error))
			return validationMessageForDisplay(error);
		if (isYouTubeTarget(target) && target.authMode == TargetAuthMode::YouTubeOAuth && !hasYouTubeApiLogin(target))
			return localizedText("Controls.LoginAgain", "Log in to YouTube again.");
		if (!target.startWithAll)
			return localizedText("Controls.StartAllOff", "Start All off");
		return localizedText("Status.Ready", "Ready");
	}
	return streamStatusForDisplay(targetStateToString(target.state));
}

QString compactRowDetail(const OutputTarget &target, const QString &detail)
{
	const QString clean = detail.trimmed();
	if (!isYouTubeTarget(target) || !clean.contains(QStringLiteral("archive"), Qt::CaseInsensitive))
		return clean;

	const QString lower = clean.toLower();
	if (lower.contains(QStringLiteral("retry")))
		return localizedText("Controls.ArchiveRetry", "YouTube Live - retrying");
	if (lower.contains(QStringLiteral("complete")))
		return localizedText("Status.YouTubeLive", "YouTube Live");
	if (lower.contains(QStringLiteral("attention")))
		return localizedText("Controls.ArchiveAttention", "YouTube Live - action needed");
	return localizedText("Controls.ArchiveSwitch", "YouTube Live - switching");
}

QString actionText(const OutputTarget &target, const TargetRuntimeStatus &runtime)
{
	if (target.state == TargetState::Starting || runtime.transport == TransportState::Starting)
		return localizedText("Status.Starting", "Starting");
	if (target.state == TargetState::Stopping || runtime.transport == TransportState::Stopping)
		return localizedText("Status.Stopping", "Stopping");
	return isRunning(target, runtime) ? localizedText("Controls.Stop", "Stop") : localizedText("Controls.Start", "Start");
}

QString youtubePrivacyLabel(const QString &privacy)
{
	if (privacy == QStringLiteral("public"))
		return localizedText("Controls.Public", "Public");
	if (privacy == QStringLiteral("unlisted"))
		return localizedText("Controls.Unlisted", "Unlisted");
	if (privacy == QStringLiteral("private"))
		return localizedText("Controls.Private", "Private");
	return privacy;
}

QUrl youtubeBroadcastThumbnailUrl(const QJsonObject &broadcast)
{
	const auto id = broadcast.value(QStringLiteral("id")).toString();
	if (!validYouTubeBroadcastId(id))
		return {};
	const auto thumbnails = broadcast.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("thumbnails")).toObject();
	const auto pathPrefix = QStringLiteral("/vi/") + id + QLatin1Char('/');
	for (const auto &size : {QStringLiteral("medium"), QStringLiteral("default"), QStringLiteral("high")}) {
		const QUrl url(thumbnails.value(size).toObject().value(QStringLiteral("url")).toString(), QUrl::StrictMode);
		if (url.isValid() && url.scheme() == QStringLiteral("https") && url.host() == QStringLiteral("i.ytimg.com") &&
		    url.port(443) == 443 && url.userInfo().isEmpty() && !url.hasQuery() && !url.hasFragment() &&
		    url.path().startsWith(pathPrefix) && !url.path().mid(pathPrefix.size()).contains(QLatin1Char('/')))
			return url;
	}
	return {};
}

QString youtubeBroadcastChoiceLabel(const QJsonObject &broadcast)
{
	const QJsonObject snippet = broadcast.value(QStringLiteral("snippet")).toObject();
	const QJsonObject status = broadcast.value(QStringLiteral("status")).toObject();
	QString title = snippet.value(QStringLiteral("title")).toString().trimmed();
	if (title.isEmpty())
		title = localizedText("Controls.NoTitle", "Untitled broadcast");

	QStringList details;
	const QDateTime scheduled = QDateTime::fromString(
		snippet.value(QStringLiteral("scheduledStartTime")).toString(), Qt::ISODate);
	if (scheduled.isValid())
		details.push_back(scheduled.toLocalTime().toString(QStringLiteral("M/d HH:mm")));
	const QString privacy = youtubePrivacyLabel(status.value(QStringLiteral("privacyStatus")).toString());
	if (!privacy.isEmpty())
		details.push_back(privacy);

	if (!broadcast.value(QStringLiteral("dskUsesTargetStream")).toBool())
		details.push_back(localizedText("Controls.BroadcastOtherKey", "Different stream key"));
	const auto automatic = broadcast.value(QStringLiteral("contentDetails")).toObject().value(QStringLiteral("enableAutoStart"));
	if (!automatic.isBool())
		details.push_back(localizedText("Controls.BroadcastAutoUnknown", "Auto-start unverified"));
	else if (automatic.toBool())
		details.push_back(localizedText("Controls.BroadcastAutoOn", "Auto-start ON"));
	else
		details.push_back(localizedText("Controls.BroadcastAutoOff", "Auto-start OFF"));

	// Keep visibility and key changes readable even when a long title is clipped.
	return QStringLiteral("%1 — %2").arg(details.join(QStringLiteral(" / ")), title);
}

QString buttonStyle(const OutputTarget &target, const TargetRuntimeStatus &runtime, bool suppressIndependentTwitch = false)
{
	const bool transitioning = target.state == TargetState::Starting || target.state == TargetState::Stopping ||
				   runtimeTransportIsBusy(runtime);
	const QString color = suppressIndependentTwitch ? QStringLiteral("#66717a")
				     : transitioning ? QStringLiteral("#8e979f")
				     : (isRunning(target, runtime) ? QStringLiteral("#ff6c72")
								   : QStringLiteral("#e6e9ec"));
	return QStringLiteral("QPushButton#dskTargetPrimaryAction { color: %1; background: transparent; border: 0; padding: 0; %2 }")
		.arg(color, fixedButtonHeightStyle(30));
}

QString allControlStyle(bool stopMode)
{
	if (stopMode)
		return QStringLiteral("QPushButton#dskAllStreamsToggle { padding: 0; font-family: 'Bahnschrift SemiBold Condensed'; "
				      "font-size: 12px; font-weight: 800; letter-spacing: 1px; background: transparent; border: 0; %1 }")
			.arg(fixedButtonHeightStyle(28));
	return QStringLiteral("QPushButton#dskAllStreamsToggle { padding: 0 7px; font-family: 'Bahnschrift SemiBold Condensed'; "
			      "font-size: 12px; font-weight: 800; letter-spacing: 1px; background: transparent; border: 0; %1 }")
		.arg(fixedButtonHeightStyle(28));
}

QColor statusColor(const OutputTarget &target, const TargetRuntimeStatus &runtime)
{
	if (runtime.dualOutputHasFailure)
		return QColor(runtimeTransportIsRunning(runtime) ? QStringLiteral("#e8bd59") : QStringLiteral("#ff646d"));
	if (target.state == TargetState::Error || !target.lastError.isEmpty())
		return QColor(QStringLiteral("#ff646d"));
	if (runtimePlatformIsWarning(runtime.platform) || runtimeTransportIsBusy(runtime))
		return QColor(QStringLiteral("#e8bd59"));
	if (isRunning(target, runtime))
		return QColor(QStringLiteral("#58e58a"));
	if (!target.enabled)
		return QColor(QStringLiteral("#78828a"));
	return QColor(QStringLiteral("#2ed47a"));
}

QString platformFromService(const QString &serviceName, const QString &server, const QString &type)
{
	const QString probe = QString("%1 %2 %3").arg(serviceName, server, type).toLower();
	if (probe.contains("twitch"))
		return "twitch";
	if (probe.contains("youtube") || probe.contains("youtu.be") || probe.contains("google"))
		return "youtube";
	if (probe.contains("kick"))
		return "kick";
	if (probe.contains("tiktok"))
		return "tiktok";
	return "custom";
}

ObsNativeStreamInfo obsNativeStreamInfo()
{
	ObsNativeStreamInfo info;
	// The frontend API returns a borrowed service pointer. Do not release it.
	obs_service_t *service = obs_frontend_get_streaming_service();
	if (!service)
		return info;

	obs_data_t *settings = obs_service_get_settings(service);
	const auto setting = [settings](const char *name) {
		return settings ? QString::fromUtf8(obs_data_get_string(settings, name)).trimmed() : QString();
	};
	const QString serviceName = setting("service");
	const QString server = setting("server");
	const QString name = setting("name");
	const QString username = setting("username");
	const QString account = setting("account");
	const char *typeRaw = obs_service_get_type(service);
	const char *idRaw = obs_service_get_id(service);
	const QString type = typeRaw ? QString::fromUtf8(typeRaw).trimmed() : QString();
	const QString id = idRaw ? QString::fromUtf8(idRaw).trimmed() : QString();
	if (settings)
		obs_data_release(settings);

	info.available = obsNativeServiceConfigured(!serviceName.isEmpty(), !name.isEmpty(), !server.isEmpty(),
						 !type.isEmpty());
	info.serviceName = !serviceName.isEmpty() ? serviceName : (!name.isEmpty() ? name : localizedText("Controls.Obs", "OBS Native Stream"));
	info.platformId = platformFromService(info.serviceName, server, QStringLiteral("%1 %2").arg(type, id));
	info.accountLabel = !username.isEmpty() ? username : account;
	info.detail = info.accountLabel.isEmpty() ? localizedText("Controls.ObsDetail", "OBS native stream")
						 : QString("OBS native stream - %1").arg(info.accountLabel);
	return info;
}

QString twitchDualFormatRowStatus(TwitchDualFormatState state)
{
	switch (state) {
	case TwitchDualFormatState::NotTwitch:
	case TwitchDualFormatState::EnhancedBroadcastingDisabled:
		return localizedText("Status.Ready", "Ready");
	case TwitchDualFormatState::VerticalCanvasUnavailable:
		return localizedText("Controls.TwitchVerticalUnavailable", "DSK Vertical unavailable");
	case TwitchDualFormatState::VerticalCanvasNotSelected:
		return localizedText("Controls.TwitchSelectCanvas", "Select DSK Vertical canvas");
	case TwitchDualFormatState::Ready:
		return localizedText("Controls.TwitchReady", "Dual Format ready");
	}
	return localizedText("Status.Ready", "Ready");
}

constexpr const char *StartAllConfigSection = "DSKStreamControls";
constexpr const char *StartAllIncludesObsKey = "StartAllIncludesObs";

bool obsNativeIncludedInStartAll()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return true;
	config_set_default_bool(config, StartAllConfigSection, StartAllIncludesObsKey, true);
	return config_get_bool(config, StartAllConfigSection, StartAllIncludesObsKey);
}

void saveObsNativeIncludedInStartAll(bool included)
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return;
	config_set_bool(config, StartAllConfigSection, StartAllIncludesObsKey, included);
	config_save_safe(config, "tmp", "bak");
}

} // namespace

StreamControlsDock::StreamControlsDock(OutputManager *manager, QWidget *parent)
	: QWidget(parent),
	  manager_(manager)
{
	logInfo("Stream Controls dock constructor begin");
	setObjectName(QStringLiteral("dskStreamingControlSurface"));
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	auto *scrollArea = new StreamRowsScrollArea(this);
	scrollArea->setObjectName(QStringLiteral("dskStreamingRowsViewport"));
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

	auto *rows = new QWidget(scrollArea);
	rows->setObjectName(QStringLiteral("dskStreamingRows"));

	buttons_ = new QVBoxLayout(rows);
	buttons_->setContentsMargins(5, 5, 5, 0);
	buttons_->setSpacing(5);
	buttons_->setAlignment(Qt::AlignTop);
	scrollArea->setWidget(rows);
	layout->addWidget(scrollArea, 1);

	delayedStopNotice_ = new QLabel(localizedText(
		"Stream.DelayStopNotice",
		"Stopping delayed streams. OBS is still sending buffered video. Keep OBS open until the affected streams stop."),
		this);
	delayedStopNotice_->setObjectName(QStringLiteral("dskDelayedStopNotice"));
	delayedStopNotice_->setTextFormat(Qt::PlainText);
	delayedStopNotice_->setWordWrap(true);
	delayedStopNotice_->setContentsMargins(6, 4, 6, 4);
	delayedStopNotice_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
	delayedStopNotice_->hide();
	layout->addWidget(delayedStopNotice_);

	allToggle_ = new ReferenceAllButton(this);
	allToggle_->setText(localizedText("Controls.AllStart", "START ALL"));
	allToggle_->setObjectName(QStringLiteral("dskAllStreamsToggle"));
	allToggle_->setFixedSize(90, 28);
	allToggle_->setAccessibleName(localizedText("Controls.AllStartAccessible", "Start all streams"));
	allToggle_->setStyleSheet(allControlStyle(false));
	connect(allToggle_, &QPushButton::clicked, this, &StreamControlsDock::handleAllToggle);

	setStyleSheet(QStringLiteral(
		"QWidget#dskStreamingControlSurface, QWidget#dskStreamingRows { background-color: #0f141d; }"
		"QScrollArea#dskStreamingRowsViewport { background-color: #0f141d; border: 0; }"
		"QScrollBar:vertical { width: 8px; background: #0c1114; margin: 0; }"
		"QScrollBar::handle:vertical { min-height: 28px; background: #34434b; border-radius: 4px; }"
		"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"));

	if (manager_) {
		connect(manager_, &OutputManager::obsYouTubeStartBlocked, this, [this](const char *localeKey, const QString &message) {
			const QByteArray fallback = message.toUtf8();
			QMessageBox::warning(this, QStringLiteral("YouTube"), localizedText(localeKey, fallback.constData()));
		});
		connect(manager_, &OutputManager::obsYouTubeStartApproved, this, [this](const QVector<QString> &peers) {
			beginObsNativeTransition(true);
			manager_->suppressNextObsAutoStart(peers);
			obs_frontend_streaming_start();
		});
		connect(manager_, &OutputManager::targetsChanged, this, &StreamControlsDock::scheduleRefresh,
			Qt::QueuedConnection);
		connect(manager_, &OutputManager::targetRuntimeChanged, this, &StreamControlsDock::scheduleRefresh,
			Qt::QueuedConnection);
		connect(manager_, &OutputManager::youtubeBroadcastSelectionRequired,
			this, &StreamControlsDock::handleYouTubeBroadcastSelection, Qt::QueuedConnection);
	}

	logInfo("Stream Controls dock initial refresh deferred until visible");
	QTimer::singleShot(2500, this, [this]() {
		obsNativeProbeReady_ = true;
		logInfo("Stream Controls dock OBS native probe enabled");
		scheduleRefresh();
	});
	logInfo("Stream Controls dock constructor complete");
}

QPushButton *StreamControlsDock::allToggleButton() const
{
	return allToggle_;
}

void StreamControlsDock::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	if (refreshGate_.takeIfVisible(true))
		refresh();
}

bool StreamControlsDock::isYouTubeBroadcastSessionCurrent(const YouTubeBroadcastSelectionRequest &request) const
{
	if (!manager_ || request.targetId.isEmpty() || request.sessionSerial == 0)
		return false;
	const TargetRuntimeStatus runtime = manager_->runtimeStatusForTarget(request.targetId);
	return runtime.sessionSerial == request.sessionSerial && runtimeTransportIsRunning(runtime);
}

bool StreamControlsDock::isYouTubeBroadcastRequestCurrent(const YouTubeBroadcastSelectionRequest &request) const
{
	if (!isYouTubeBroadcastSessionCurrent(request) || request.selectionGeneration == 0)
		return false;
	const TargetRuntimeStatus runtime = manager_->runtimeStatusForTarget(request.targetId);
	const bool selectionStillRequired =
		runtime.platform == PlatformLiveState::MultipleBroadcasts ||
		(runtime.platform == PlatformLiveState::Failed &&
		 runtime.lastTechnicalError.startsWith(
			 QStringLiteral("YouTube broadcast start blocked: selected broadcast unavailable.")));
	if (!selectionStillRequired)
		return false;
	const auto state = youtubeBroadcastLatestGenerations_.constFind(request.targetId);
	return state != youtubeBroadcastLatestGenerations_.constEnd() && state->sessionSerial == request.sessionSerial &&
	       state->selectionGeneration == request.selectionGeneration;
}

void StreamControlsDock::discardStaleYouTubeBroadcastSelections()
{
	for (auto state = youtubeBroadcastLatestGenerations_.begin(); state != youtubeBroadcastLatestGenerations_.end();) {
		YouTubeBroadcastSelectionRequest request;
		request.targetId = state.key();
		request.sessionSerial = state->sessionSerial;
		if (!isYouTubeBroadcastSessionCurrent(request))
			state = youtubeBroadcastLatestGenerations_.erase(state);
		else
			++state;
	}

	for (int i = pendingYouTubeBroadcastSelections_.size() - 1; i >= 0; --i) {
		if (!isYouTubeBroadcastRequestCurrent(pendingYouTubeBroadcastSelections_.at(i)))
			pendingYouTubeBroadcastSelections_.removeAt(i);
	}

	if (youtubeBroadcastDialog_ && !isYouTubeBroadcastRequestCurrent(activeYouTubeBroadcastSelection_))
		youtubeBroadcastDialog_->reject();
}

void StreamControlsDock::refreshYouTubeBroadcastDialog(const YouTubeBroadcastSelectionRequest &request)
{
	if (!youtubeBroadcastDialog_ || request.labels.isEmpty())
		return;
	auto *list = youtubeBroadcastDialog_->findChild<QListWidget *>();
	auto *buttons = youtubeBroadcastDialog_->findChild<QDialogButtonBox *>();
	auto *help = youtubeBroadcastDialog_->findChild<QLabel *>(QStringLiteral("broadcastHelp"));
	const bool linked = manager_ && manager_->obsYouTubePreflightTarget() == request.targetId;
	const auto targets = manager_ && linked ? manager_->targets() : QVector<OutputTarget>{};
	const bool paired = std::any_of(targets.cbegin(), targets.cend(), [&](const OutputTarget &target) {
		return target.id == request.targetId && target.youtubeDualOutput;
	});
	if (request.ids.count(QString()) == request.ids.size())
		help->setText(localizedText("Controls.BroadcastBlocked", "No broadcast can start. Check the reasons below, then cancel and retry."));
	else if (paired)
		help->setText(localizedText("Controls.BroadcastObsPaired", "OBS sends horizontal video. Before starting, verify the vertical key in YouTube Studio."));
	else if (linked)
		help->setText(localizedText("Controls.BroadcastObsHorizontal", "OBS will send horizontal video to the selected broadcast."));
	else
		help->setText(localizedText("Controls.BroadcastHelp", "Select the broadcast to start."));
	activeYouTubeBroadcastSelection_ = request;
	list->clear();
	buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
	for (int row = 0; row < request.labels.size(); ++row) {
		new QListWidgetItem(request.labels.at(row), list);
	}
	if (request.ids.size() - request.ids.count(QString()) == 1) {
		for (int row = 0; row < request.ids.size(); ++row) {
			if (!request.ids.at(row).isEmpty()) {
				list->setCurrentRow(row);
				break;
			}
		}
	}
	list->setFocus();
	if (youtubeBroadcastDialog_->isVisible()) {
		youtubeBroadcastDialog_->raise();
		youtubeBroadcastDialog_->activateWindow();
	}
}

void StreamControlsDock::showNextYouTubeBroadcastSelection()
{
	if (youtubeBroadcastDialog_)
		return;

	while (!pendingYouTubeBroadcastSelections_.isEmpty()) {
		const YouTubeBroadcastSelectionRequest request = pendingYouTubeBroadcastSelections_.first();
		pendingYouTubeBroadcastSelections_.removeAt(0);
		if (!isYouTubeBroadcastRequestCurrent(request))
			continue;

		auto *dialog = new QDialog(this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
		dialog->setWindowTitle(localizedText("Controls.BroadcastTitle", "Select a YouTube broadcast"));
		auto *layout = new QVBoxLayout(dialog);
		auto *help = new QLabel(dialog);
		help->setObjectName(QStringLiteral("broadcastHelp"));
		help->setWordWrap(true);
		layout->addWidget(help);
		auto *list = new QListWidget(dialog);
		list->setWordWrap(true);
		list->setResizeMode(QListView::Adjust);
		list->setTextElideMode(Qt::ElideNone);
		list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		layout->addWidget(list);
		auto *thumbnail = new QLabel(dialog);
		thumbnail->setAlignment(Qt::AlignCenter);
		thumbnail->setAccessibleName(localizedText("YouTubeThumbnail.Preview", "Thumbnail preview"));
		thumbnail->hide();
		layout->addWidget(thumbnail);
		if (!thumbnailHttp_)
			thumbnailHttp_ = new HttpClient(this);
		auto *thumbnailHttp = thumbnailHttp_;
		auto *thumbnailTimer = new QTimer(dialog);
		thumbnailTimer->setSingleShot(true);
		thumbnailTimer->setInterval(250);
		connect(thumbnailTimer, &QTimer::timeout, dialog, [thumbnail, thumbnailHttp, thumbnailTimer]() {
			const QUrl url = thumbnailTimer->property("thumbnailUrl").toUrl();
			HttpRequest request;
			request.url = url;
			request.timeoutMs = 4000;
			request.maxResponseBytes = 512 * 1024;
			thumbnailHttp->send(std::move(request), [thumbnail = QPointer<QLabel>(thumbnail),
				timer = QPointer<QTimer>(thumbnailTimer), url](HttpResponse response) {
				if (!thumbnail || !timer || !response.isSuccess() || timer->property("thumbnailUrl").toUrl() != url)
					return;
				const auto image = readYouTubeThumbnailImage(response.body);
				if (image.isNull())
					return;
				thumbnail->setPixmap(QPixmap::fromImage(image.scaled(QSize(160, 90), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
				thumbnail->show();
			});
		});
		auto *settings = new QFormLayout;
		auto *privacy = new QComboBox(dialog);
		privacy->addItem(localizedText("Controls.PrivacyPublic", "Public"), QStringLiteral("public"));
		privacy->addItem(localizedText("Controls.PrivacyUnlisted", "Unlisted"), QStringLiteral("unlisted"));
		privacy->addItem(localizedText("Controls.PrivacyPrivate", "Private"), QStringLiteral("private"));
		auto *automatic = new QComboBox(dialog);
		automatic->addItem(localizedText("Controls.AutoStartOff", "Off"), false);
		automatic->addItem(localizedText("Controls.AutoStartOn", "On"), true);
		settings->addRow(localizedText("Controls.BroadcastPrivacy", "Visibility"), privacy);
		settings->addRow(localizedText("Controls.BroadcastAutoStart", "YouTube Auto-start"), automatic);
		layout->addLayout(settings);
		auto *warning = new QLabel(localizedText("Controls.BroadcastAutoStartWarning",
			"YouTube may go live as soon as it receives video."), dialog);
		warning->setWordWrap(true);
		warning->hide();
		layout->addWidget(warning);
		auto *studio = new QPushButton(localizedText("Controls.BroadcastStudio", "Open in YouTube Studio"), dialog);
		studio->setEnabled(false);
		layout->addWidget(studio);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
		auto *select = buttons->button(QDialogButtonBox::Ok);
		select->setText(localizedText("Controls.BroadcastStartSelected", "Start selected broadcast"));
		select->setAutoDefault(false);
		select->setDefault(false);
		layout->addWidget(buttons);
		privacy->setCurrentIndex(-1);
		automatic->setCurrentIndex(-1);
		privacy->setEnabled(false);
		automatic->setEnabled(false);
		connect(automatic, &QComboBox::currentIndexChanged, dialog, [automatic, warning]() {
			warning->setVisible(automatic->currentData().toBool());
		});
		connect(list, &QListWidget::itemSelectionChanged, dialog, [this, list, select, privacy, automatic, studio, thumbnail, thumbnailHttp, thumbnailTimer]() {
			const auto selected = list->selectedItems();
			const int row = selected.isEmpty() ? -1 : list->row(selected.first());
			const auto &broadcasts = activeYouTubeBroadcastSelection_.broadcasts;
			const auto broadcast = row >= 0 && row < broadcasts.size() ? broadcasts.at(row).toObject() : QJsonObject{};
			thumbnailTimer->stop();
			thumbnailHttp->abortAll();
			thumbnail->clear();
			thumbnail->hide();
			const QUrl thumbnailUrl = youtubeBroadcastThumbnailUrl(broadcast);
			thumbnailTimer->setProperty("thumbnailUrl", thumbnailUrl);
			if (!thumbnailUrl.isEmpty())
				thumbnailTimer->start();
			const auto savedPrivacy = broadcast.value("status").toObject().value("privacyStatus").toString();
			const auto savedAuto = broadcast.value("contentDetails").toObject().value("enableAutoStart");
			privacy->setCurrentIndex(privacy->findData(savedPrivacy));
			automatic->setCurrentIndex(savedAuto.isBool() ? automatic->findData(savedAuto.toBool()) : -1);
			const bool editable = broadcast.value("dskEditable").toBool();
			privacy->setEnabled(editable && privacy->currentIndex() >= 0);
			automatic->setEnabled(broadcast.value("dskAutoStartEditable").toBool() && automatic->currentIndex() >= 0);
			const auto &ids = activeYouTubeBroadcastSelection_.ids;
			select->setEnabled(row >= 0 && row < ids.size() && !ids.at(row).isEmpty());
			studio->setEnabled(validYouTubeBroadcastId(broadcast.value("id").toString()));
		});
		connect(studio, &QPushButton::clicked, dialog, [this, list]() {
			const auto selected = list->selectedItems();
			const int row = selected.isEmpty() ? -1 : list->row(selected.first());
			const auto &broadcasts = activeYouTubeBroadcastSelection_.broadcasts;
			if (row < 0 || row >= broadcasts.size())
				return;
			const auto id = broadcasts.at(row).toObject().value("id").toString();
			if (validYouTubeBroadcastId(id))
				QDesktopServices::openUrl(QUrl(QStringLiteral("https://studio.youtube.com/video/%1/livestreaming").arg(id)));
		});
		connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
		dialog->resize(610, 340);
		youtubeBroadcastDialog_ = dialog;
		refreshYouTubeBroadcastDialog(request);

		connect(dialog, &QDialog::finished, this, [this, dialog, list, privacy, automatic, thumbnailTimer](int result) {
			if (youtubeBroadcastDialog_ != dialog)
				return;

			thumbnailTimer->stop();
			thumbnailTimer->setProperty("thumbnailUrl", QUrl{});
			thumbnailHttp_->abortAll();
			const YouTubeBroadcastSelectionRequest request = activeYouTubeBroadcastSelection_;
			const auto selected = list->selectedItems();
			const int index = selected.isEmpty() ? -1 : list->row(selected.first());
			youtubeBroadcastDialog_.clear();
			activeYouTubeBroadcastSelection_ = {};

			if (result == QDialog::Accepted && index >= 0 && index < request.ids.size() &&
			    !request.ids.at(index).isEmpty() && isYouTubeBroadcastRequestCurrent(request)) {
				QJsonObject changes;
				const auto broadcast = request.broadcasts.at(index).toObject();
				const auto savedPrivacy = broadcast.value("status").toObject().value("privacyStatus").toString();
				const auto savedAuto = broadcast.value("contentDetails").toObject().value("enableAutoStart");
				if (privacy->isEnabled() && privacy->currentData().toString() != savedPrivacy)
					changes.insert("privacyStatus", privacy->currentData().toString());
				if (automatic->isEnabled() && automatic->currentData().toBool() != savedAuto.toBool())
					changes.insert("enableAutoStart", automatic->currentData().toBool());
				manager_->applyYouTubeBroadcastSelection(request.targetId, request.sessionSerial,
								  request.selectionGeneration, request.ids.at(index), changes);
			} else if (isYouTubeBroadcastRequestCurrent(request)) {
				manager_->cancelYouTubeBroadcastSelection(request.targetId,
									  request.sessionSerial,
									  request.selectionGeneration);
			}

			QTimer::singleShot(0, this, [this]() {
				discardStaleYouTubeBroadcastSelections();
				showNextYouTubeBroadcastSelection();
			});
		});
		dialog->open();
		return;
	}

	activeYouTubeBroadcastSelection_ = {};
}

void StreamControlsDock::handleYouTubeBroadcastSelection(const QString &targetId, quint64 sessionSerial,
						  quint64 selectionGeneration, const QJsonArray &broadcasts)
{
	discardStaleYouTubeBroadcastSelections();
	if (!manager_ || targetId.trimmed().isEmpty() || sessionSerial == 0 || selectionGeneration == 0 ||
	    broadcasts.isEmpty()) {
		showNextYouTubeBroadcastSelection();
		return;
	}

	YouTubeBroadcastSelectionRequest request;
	request.targetId = targetId;
	request.sessionSerial = sessionSerial;
	request.selectionGeneration = selectionGeneration;

	for (const QJsonValue &value : broadcasts) {
		const QJsonObject broadcast = value.toObject();
		const QString id = broadcast.value(QStringLiteral("id")).toString().trimmed();
		if (id.isEmpty())
			continue;
		QString label = youtubeBroadcastChoiceLabel(broadcast);
		if (broadcast.value("dskArchiveRecovery").toBool())
			label += QStringLiteral("\n") + localizedText("Controls.ArchiveInherited", "Archive continuation uses the previous broadcast settings.");
		else if (broadcast.value("dskEditable").toBool() && !broadcast.value("dskAutoStartEditable").toBool())
			label += QStringLiteral("\n") + localizedText("Controls.AutoStartInputIdle", "YouTube Auto-start can only be changed while the input is idle.");
		if (request.labels.contains(label))
			label += QStringLiteral(" [%1]").arg(id);
		const auto reason = broadcast.value(QStringLiteral("dskBlockReason"));
		if (!reason.isUndefined())
			label += QStringLiteral("\n") + streamStatusForDisplay(youtubeConflictText(static_cast<YouTubeStreamConflict>(reason.toInt())));
		request.broadcasts.append(broadcast);
		request.labels.push_back(label);
		request.ids.push_back(reason.isUndefined() ? id : QString());
	}
	if (request.labels.isEmpty() || !isYouTubeBroadcastSessionCurrent(request)) {
		showNextYouTubeBroadcastSelection();
		return;
	}

	const auto known = youtubeBroadcastLatestGenerations_.constFind(targetId);
	if (known != youtubeBroadcastLatestGenerations_.constEnd() && known->sessionSerial == sessionSerial &&
	    selectionGeneration <= known->selectionGeneration) {
		showNextYouTubeBroadcastSelection();
		return;
	}
	youtubeBroadcastLatestGenerations_.insert(targetId, {sessionSerial, selectionGeneration});

	if (youtubeBroadcastDialog_ && activeYouTubeBroadcastSelection_.targetId == targetId &&
	    activeYouTubeBroadcastSelection_.sessionSerial == sessionSerial) {
		refreshYouTubeBroadcastDialog(request);
		return;
	}

	for (YouTubeBroadcastSelectionRequest &pending : pendingYouTubeBroadcastSelections_) {
		if (pending.targetId == targetId && pending.sessionSerial == sessionSerial) {
			pending = request;
			showNextYouTubeBroadcastSelection();
			return;
		}
	}

	pendingYouTubeBroadcastSelections_.push_back(request);
	showNextYouTubeBroadcastSelection();
}

void StreamControlsDock::scheduleRefresh()
{
	refreshGate_.markDirty();
	if (!isVisible())
		return;
	if (refreshScheduled_)
		return;

	refreshScheduled_ = true;
	QTimer::singleShot(0, this, [this]() {
		refreshScheduled_ = false;
		if (refreshGate_.takeIfVisible(isVisible()))
			refresh();
	});
}

void StreamControlsDock::refresh()
{
	discardStaleYouTubeBroadcastSelections();
	showNextYouTubeBroadcastSelection();
	if (refreshing_ || !buttons_ || !allToggle_)
		return;

	refreshing_ = true;

	QVector<QString> eligibleStartAll;
	bool startAllBlockedByTransition = false;

	const QVector<OutputTarget> targets = manager_ ? manager_->targets() : QVector<OutputTarget>{};
	const bool obsNativeActive = obs_frontend_streaming_active();
	bool hasDelayedStop = obsNativeTransitioning_ && !obsNativeExpectedActive_ && obsNativeStopDelaySeconds_ > 0;
	const ObsNativeStreamInfo nativeInfo = obsNativeProbeReady_ ? obsNativeStreamInfo() : ObsNativeStreamInfo{};
	const TwitchDualFormatState dualFormatState = manager_ ? manager_->twitchDualFormatState()
								     : TwitchDualFormatState::NotTwitch;
	const bool dualFormatActive = twitchDualFormatActive(dualFormatState);
	const bool hasObsNative =
		obsNativeRowAvailable(obsNativeProbeReady_, nativeInfo.available, obsNativeActive, obsNativeTransitioning_,
				      OutputManager::obsNativeShown());
	removeStaleTargetRows(targets);
	if (!hasObsNative)
		removeRow(obsNativeRow_);
	if (targets.isEmpty() && !hasObsNative) {
		delayedStopNotice_->hide();
		setEmptyStateVisible(true);
		allToggleStops_ = false;
		allToggle_->setProperty("stopMode", false);
		allToggle_->setToolTip(QString());
		allToggle_->setText(localizedText("Controls.AllStart", "START ALL"));
		allToggle_->setAccessibleName(localizedText("Controls.AllStartAccessible", "Start all streams"));
		allToggle_->setStyleSheet(allControlStyle(false));
		allToggle_->setEnabled(false);
		refreshing_ = false;
		return;
	}
	setEmptyStateVisible(false);

	int rowIndex = 0;
	if (hasObsNative) {
		if (!obsNativeRow_.row)
			obsNativeRow_ = createObsNativeRow();
		updateObsNativeRow(obsNativeRow_, nativeInfo.platformId, nativeInfo.serviceName,
				   dualFormatState, nativeInfo.detail);
		placeRow(obsNativeRow_.row, rowIndex++);
	}

	QHash<QString, TargetRuntimeStatus> runtimes;
	runtimes.reserve(targets.size());
	for (const auto &target : targets) {
		const TargetRuntimeStatus runtime = manager_->runtimeStatusForTarget(target.id);
		const bool delayedStop = manager_->delayedStopSecondsForTarget(target.id) > 0;
		hasDelayedStop |= delayedStop;
		runtimes.insert(target.id, runtime);
		if (targetCanStartWithAll(target, runtime, dualFormatActive))
			eligibleStartAll.push_back(target.id);
		if (targetBlocksStartAll(target, runtime, dualFormatActive))
			startAllBlockedByTransition = true;
		auto row = targetRows_.find(target.id);
		if (row == targetRows_.end())
			row = targetRows_.insert(target.id, createTargetRow(target));
		updateTargetRow(target, runtime, dualFormatActive, delayedStop, row.value());
		placeRow(row->row, rowIndex++);
	}

	bool hasRunningTarget = false;
	bool hasStoppingTarget = false;
	if (manager_) {
		for (const auto &target : targets) {
			const TargetRuntimeStatus runtime = runtimes.value(target.id);
			if (isRunning(target, runtime))
				hasRunningTarget = true;
			if (target.state == TargetState::Stopping || runtime.transport == TransportState::Stopping)
				hasStoppingTarget = true;
		}
	}
	const bool startObsNative =
		obsNativeCanStartWithAll(nativeInfo.available, obsNativeActive, obsNativeTransitioning_,
					 OutputManager::obsNativeShown() && obsNativeIncludedInStartAll());
	const bool startLinkedYouTube = startObsNative && manager_ && nativeInfo.platformId == QStringLiteral("youtube") &&
					!manager_->obsYouTubeLinkedTarget().isEmpty();
	const auto eligibleStartAllCount =
		startLinkedYouTube ? manager_->obsYouTubePeerIds(eligibleStartAll).size()
		: startObsNative && manager_ ? manager_->withoutObsYouTubeKey(eligibleStartAll).size()
					     : eligibleStartAll.size();
	const AllControlState state = allControlState(eligibleStartAllCount, startAllBlockedByTransition,
						      startObsNative, obsNativeActive, obsNativeTransitioning_,
						      obsNativeExpectedActive_, hasRunningTarget, hasStoppingTarget);
	allToggleStops_ = state.stopMode;
	allToggle_->setProperty("stopMode", state.stopMode);
	allToggle_->setText(state.stopMode ? localizedText("Controls.AllStop", "STOP ALL") : localizedText("Controls.AllStart", "START ALL"));
	allToggle_->setAccessibleName(state.stopMode ? localizedText("Controls.AllStopAccessible", "Stop all streams")
						      : localizedText("Controls.AllStartAccessible", "Start all streams"));
	allToggle_->setStyleSheet(allControlStyle(state.stopMode));
	allToggle_->setEnabled(state.enabled);
	allToggle_->setToolTip(state.stopMode
				       ? localizedText("Controls.AllStopHelp", "Stop OBS native streaming and all running DSK targets.")
				       : (startLinkedYouTube
						  ? localizedText("Controls.StartAllWithObsYouTube", "Review the YouTube broadcast, then start OBS and %1 other destination(s).")
						  : startObsNative
						  ? localizedText("Controls.StartAllWithObs", "Start OBS and %1 selected DSK destination(s).")
						  : localizedText("Controls.StartAllDsk", "Start %1 selected DSK destination(s)."))
						 .arg(eligibleStartAllCount));
	delayedStopNotice_->setVisible(hasDelayedStop);
	refreshing_ = false;
}

void StreamControlsDock::handleObsNativeShownChanged()
{
	scheduleRefresh();
}

void StreamControlsDock::handleObsNativeStreamingStarting()
{
	if (!obsNativeTransitioning_)
		beginObsNativeTransition(true);
}

void StreamControlsDock::handleObsNativeStreamingStateChanged(bool active)
{
	const bool expectedStateReached = !obsNativeTransitioning_ || active == obsNativeExpectedActive_;
	if (obsNativeTransitioning_ && !expectedStateReached && manager_) {
		if (obsNativeExpectedActive_)
			manager_->clearNextObsAutoStartSuppression();
		else
			manager_->clearNextObsAutoStopSuppression();
	}
	obsNativeExpectedActive_ = active;
	obsNativeStopDelaySeconds_ = 0;
	if (obsNativeTransitioning_) {
		obsNativeTransitioning_ = false;
		++obsNativeTransitionGeneration_;
	}
	scheduleRefresh();
}

void StreamControlsDock::beginObsNativeTransition(bool expectedActive)
{
	obsNativeStopDelaySeconds_ = 0;
	if (!expectedActive) {
		if (obs_output_t *output = obs_frontend_get_streaming_output()) {
			obsNativeStopDelaySeconds_ = obs_output_get_active_delay(output);
			obs_output_release(output);
		}
	}
	obsNativeExpectedActive_ = expectedActive;
	obsNativeTransitioning_ = true;
	const int generation = ++obsNativeTransitionGeneration_;
	scheduleRefresh();

	const int timeoutMs = int(qMin(qint64(std::numeric_limits<int>::max()),
				       15000 + qint64(obsNativeStopDelaySeconds_) * 1000));
	QTimer::singleShot(timeoutMs, this, [this, generation]() {
		if (!obsNativeTransitioning_ || obsNativeTransitionGeneration_ != generation)
			return;
		if (manager_) {
			if (!obsNativeExpectedActive_)
				manager_->clearNextObsAutoStopSuppression();
			manager_->expireUnconfirmedObsStart();
		}
		obsNativeTransitioning_ = false;
		obsNativeStopDelaySeconds_ = 0;
		scheduleRefresh();
	});
}

void StreamControlsDock::handleObsNativeClicked()
{
	if (obsNativeTransitioning_)
		return;

	const QString pending = manager_ ? manager_->obsYouTubePreflightTarget() : QString();
	if (!obs_frontend_streaming_active() && !pending.isEmpty()) {
		manager_->stopTarget(pending);
		return;
	}

	if (obs_frontend_streaming_active()) {
		beginObsNativeTransition(false);
		if (manager_)
			manager_->suppressNextObsAutoStop();
		obs_frontend_streaming_stop();
	} else if (manager_ && obsNativeStreamInfo().platformId == QStringLiteral("youtube") && !manager_->obsYouTubeLinkedTarget().isEmpty()) {
		manager_->startObsYouTube({});
	} else {
		beginObsNativeTransition(true);
		if (manager_)
			manager_->suppressNextObsAutoStart();
		obs_frontend_streaming_start();
	}
}

void StreamControlsDock::handleButtonClicked()
{
	auto *button = qobject_cast<QPushButton *>(sender());
	if (!button || !manager_)
		return;

	const QString id = button->property("targetId").toString();
	if (id.isEmpty())
		return;

	for (const auto &target : manager_->targets()) {
		if (target.id != id)
			continue;

		const TargetRuntimeStatus runtime = manager_->runtimeStatusForTarget(id);
		if (target.state == TargetState::Stopping || runtime.transport == TransportState::Stopping)
			return;

		if (isRunning(target, runtime)) {
			manager_->stopTarget(id);
		} else {
			if (shouldBlockIndependentTwitchStart(
				    target, twitchDualFormatActive(manager_->twitchDualFormatState()), false))
				return;
			requestStartTargets({id});
		}
		return;
	}
}

void StreamControlsDock::handleAllToggle()
{
	if (allToggleStops_)
		handleStopAll();
	else
		handleStartEnabled();
}

void StreamControlsDock::handleStartEnabled()
{
	QVector<QString> ids;
	bool startAllBlockedByTransition = false;
	const QVector<OutputTarget> targets = manager_ ? manager_->targets() : QVector<OutputTarget>{};
	const bool dualFormatActive = manager_ && twitchDualFormatActive(manager_->twitchDualFormatState());
	for (const OutputTarget &target : targets) {
		const TargetRuntimeStatus runtime = manager_->runtimeStatusForTarget(target.id);
		if (targetCanStartWithAll(target, runtime, dualFormatActive))
			ids.push_back(target.id);
		if (targetBlocksStartAll(target, runtime, dualFormatActive))
			startAllBlockedByTransition = true;
	}

	const bool hasObsNative = obsNativeProbeReady_ && obsNativeStreamInfo().available;
	const bool startObsNative =
		obsNativeCanStartWithAll(hasObsNative, obs_frontend_streaming_active(), obsNativeTransitioning_,
					 OutputManager::obsNativeShown() && obsNativeIncludedInStartAll());
	if (startAllBlockedByTransition || (ids.isEmpty() && !startObsNative))
		return;

	if (!startObsNative) {
		requestStartTargets(ids);
		return;
	}

	if (manager_ && obsNativeStreamInfo().platformId == QStringLiteral("youtube") && !manager_->obsYouTubeLinkedTarget().isEmpty()) {
		manager_->startObsYouTube(ids);
		return;
	}
	const auto others = manager_ ? manager_->withoutObsYouTubeKey(ids) : ids;
	if (others.size() != ids.size())
		logInfo(QStringLiteral("Start All left out a YouTube destination because OBS is sending to the same stream key."));
	startObsNativeWithTargets(others);
}

void StreamControlsDock::startObsNativeWithTargets(QVector<QString> ids)
{
	const auto targets = manager_ ? manager_->targets() : QVector<OutputTarget>{};
	// A delayed native stream reports STARTED after its delay. Waiting for it
	// would apply the delay twice. Keep those starts simultaneous as before.
	auto *config = obs_frontend_get_profile_config();
	const bool delayed = config && config_get_bool(config, "Output", "DelayEnable") &&
			     config_get_int(config, "Output", "DelaySec") > 0;
	QVector<QString> waitForProgram;
	if (!delayed) {
		for (const auto &target : targets) {
			if (wantsObsProgramEncoder(target) && ids.removeOne(target.id))
				waitForProgram.push_back(target.id);
		}
	}
	beginObsNativeTransition(true);
	if (manager_)
		manager_->suppressNextObsAutoStart(waitForProgram);
	requestStartTargets(ids);
	obs_frontend_streaming_start();
}

void StreamControlsDock::handleStopAll()
{
	if (allToggle_)
		allToggle_->setEnabled(false);
	if (manager_)
		manager_->stopAll();
	const bool cancelStart = manager_ && manager_->cancelPendingObsStart();
	const bool obsStopAlreadyPending = obsNativeTransitioning_ && !obsNativeExpectedActive_;
	if ((obs_frontend_streaming_active() || cancelStart) && !obsStopAlreadyPending) {
		beginObsNativeTransition(false);
		if (manager_)
			manager_->suppressNextObsAutoStop();
		obs_frontend_streaming_stop();
	}
}

void StreamControlsDock::placeRow(QWidget *row, int index)
{
	if (!buttons_ || !row)
		return;
	if (buttons_->indexOf(row) != index) {
		buttons_->removeWidget(row);
		buttons_->insertWidget(index, row);
	}
	row->show();
}

void StreamControlsDock::removeRow(RowWidgets &widgets)
{
	if (!widgets.row)
		return;
	if (buttons_)
		buttons_->removeWidget(widgets.row);
	if (widgets.button) {
		widgets.button->setEnabled(false);
		widgets.button->setProperty("targetId", QVariant());
		QObject::disconnect(widgets.button, nullptr, this, nullptr);
	}
	widgets.row->hide();
	widgets.row->deleteLater();
	widgets = {};
}

void StreamControlsDock::removeStaleTargetRows(const QVector<OutputTarget> &targets)
{
	QSet<QString> currentIds;
	currentIds.reserve(targets.size());
	for (const auto &target : targets)
		currentIds.insert(target.id);

	for (auto row = targetRows_.begin(); row != targetRows_.end();) {
		if (currentIds.contains(row.key())) {
			++row;
			continue;
		}
		removeRow(row.value());
		row = targetRows_.erase(row);
	}

}

void StreamControlsDock::setEmptyStateVisible(bool visible)
{
	if (!visible) {
		if (emptyState_) {
			buttons_->removeWidget(emptyState_);
			emptyState_->hide();
		}
		return;
	}
	if (!emptyState_) {
		emptyState_ = new QLabel(localizedText("Controls.Empty", "No stream targets configured."), this);
		emptyState_->setAlignment(Qt::AlignCenter);
		emptyState_->setMinimumHeight(48);
	}
	placeRow(emptyState_, 0);
}

void StreamControlsDock::requestStartTargets(const QVector<QString> &ids)
{
	if (!manager_)
		return;

	int started = 0;
	int failed = 0;
	for (const auto &id : ids) {
		if (manager_->startTarget(id))
			++started;
		else
			++failed;
	}

	if (failed > 0)
		logWarning(QStringLiteral("Start All completed with %1 started and %2 failed target(s).").arg(started).arg(failed));
}

StreamControlsDock::RowWidgets StreamControlsDock::createVisualRow(const QString &platformId, const QString &displayName)
{
	auto *row = new QWidget(this);
	row->setObjectName(QStringLiteral("dskTargetRow"));
	row->setMinimumHeight(50);
	row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	row->setStyleSheet(QStringLiteral(
		"QWidget#dskTargetRow { background-color: qlineargradient(x1:0, y1:0, x2:1, y2:0, "
		"stop:0 #1a202b, stop:0.5 #141a24, stop:1 #1b212c); border: 1px solid #2d3541; "
		"border-radius: 9px; }"));

	auto *layout = new QGridLayout(row);
	layout->setContentsMargins(10, 4, 10, 4);
	layout->setHorizontalSpacing(8);
	layout->setVerticalSpacing(0);
	layout->setColumnStretch(2, 1);

	auto *badge = new PlatformBadge(platformId, displayName, row);
	layout->addWidget(badge, 0, 1, 2, 1, Qt::AlignCenter);

	auto *name = new QLabel(displayName.isEmpty() ? localizedText("Controls.Untitled", "Untitled") : displayName, row);
	name->setTextFormat(Qt::PlainText);
	name->setObjectName(QStringLiteral("dskTargetName"));
	name->setMinimumWidth(0);
	name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	name->setToolTip(displayName);
	name->setStyleSheet(QStringLiteral(
		"QLabel#dskTargetName { color: #f1f3f5; font-family: 'Bahnschrift SemiBold Condensed'; "
		"font-size: 15px; font-weight: 650; letter-spacing: 0.5px; border: 0; background: transparent; }"));
	auto *nameShadow = new QGraphicsDropShadowEffect(name);
	nameShadow->setBlurRadius(1.2);
	nameShadow->setOffset(1, 1);
	nameShadow->setColor(QColor(0, 0, 0, 220));
	name->setGraphicsEffect(nameShadow);
	layout->addWidget(name, 0, 2, Qt::AlignLeft | Qt::AlignBottom);

	auto *statusLine = new QWidget(row);
	statusLine->setObjectName(QStringLiteral("dskTargetStatusLine"));
	statusLine->setMinimumWidth(0);
	statusLine->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	statusLine->setStyleSheet(QStringLiteral("QWidget#dskTargetStatusLine { background: transparent; border: 0; }"));
	auto *statusLayout = new QHBoxLayout(statusLine);
	statusLayout->setContentsMargins(0, 0, 0, 0);
	statusLayout->setSpacing(5);
	auto *statusLight = new StatusLight(statusLine);
	auto *details = new QLabel(row);
	details->setTextFormat(Qt::PlainText);
	details->setObjectName(QStringLiteral("dskTargetState"));
	details->setMinimumWidth(0);
	details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	details->setWordWrap(true);
	details->setTextInteractionFlags(Qt::TextSelectableByMouse);
	details->setStyleSheet(QStringLiteral(
		"QLabel#dskTargetState { color: #aeb7c1; font-family: 'Bahnschrift Light Condensed'; "
		"font-size: 12px; font-weight: 350; letter-spacing: 0.5px; border: 0; background: transparent; }"));
	statusLayout->addWidget(statusLight);
	statusLayout->addWidget(details, 1);
	layout->addWidget(statusLine, 1, 2);

	auto *button = new ReferenceActionButton(row);
	button->setObjectName(QStringLiteral("dskTargetPrimaryAction"));
	button->setFixedSize(42, 30);

	auto *actionMenu = new ReferenceMenuButton(row);
	actionMenu->setObjectName(QStringLiteral("dskTargetActionMenu"));
	actionMenu->setPopupMode(QToolButton::InstantPopup);
	actionMenu->setFixedSize(32, 30);
	actionMenu->setStyleSheet(QStringLiteral(
		"QToolButton#dskTargetActionMenu { background: transparent; border: 0; padding: 0; }"
		"QToolButton#dskTargetActionMenu::menu-indicator { image: none; width: 0; height: 0; }"
		"QToolButton#dskTargetActionMenu:hover { background: transparent; }"));

	auto *actionBar = new QWidget(row);
	actionBar->setFixedWidth(80);
	actionBar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	auto *actionLayout = new QHBoxLayout(actionBar);
	actionLayout->setContentsMargins(0, 0, 0, 0);
	actionLayout->setSpacing(6);
	actionLayout->addWidget(actionMenu);
	actionLayout->addWidget(button);
	layout->addWidget(actionBar, 0, 3, 2, 1, Qt::AlignRight | Qt::AlignCenter);

	return {row, badge, name, details, statusLight, button, actionMenu};
}

StreamControlsDock::RowWidgets StreamControlsDock::createTargetRow(const OutputTarget &target)
{
	RowWidgets widgets = createVisualRow(target.platformId, target.name);
	widgets.button->setProperty("targetId", target.id);
	connect(widgets.button, &QPushButton::clicked, this, &StreamControlsDock::handleButtonClicked);

	auto *actionMenu = new QMenu(widgets.actionMenu);
	auto *actionEdit = actionMenu->addAction(localizedText("Controls.Edit", "Edit target"));
	connect(actionEdit, &QAction::triggered, this, [this, id = target.id]() { emit editTargetRequested(id); });
	widgets.actionMenu->setMenu(actionMenu);

	return widgets;
}

void StreamControlsDock::updateTargetRow(const OutputTarget &target, const TargetRuntimeStatus &runtime,
					 bool suppressIndependentTwitch, bool delayedStop, RowWidgets &widgets)
{
	if (!widgets.row)
		return;
	const bool running = isRunning(target, runtime);
	const bool startSuppressed = shouldBlockIndependentTwitchStart(target, suppressIndependentTwitch, running);
	static_cast<PlatformBadge *>(widgets.badge)->setIdentity(target.platformId, target.name);
	widgets.name->setText(target.name.isEmpty() ? localizedText("Controls.Untitled", "Untitled") : target.name);
	widgets.name->setToolTip(target.name);
	const QString originalDetail = delayedStop
		? localizedText("Stream.DelayStopping", "Sending buffered video")
		: rowDetailText(target, runtime, startSuppressed);
	QString displayDetail = runtime.dualOutputHasFailure ? originalDetail : compactRowDetail(target, originalDetail);
	if (target.youtubeDualOutput && runtime.transportMessage.startsWith(QStringLiteral("16:9: ")) &&
	    runtime.transport != TransportState::Idle && !delayedStop) {
		displayDetail = streamDetailForDisplay(runtime.transportMessage);
		if (hasStudioBroadcastStatus(runtime))
			displayDetail += QStringLiteral("\n") + streamDetailForDisplay(runtime.platformMessage);
	}
	widgets.details->setText(displayDetail);
	const QString detail = displayDetail.contains(originalDetail)
				       ? displayDetail
				       : displayDetail + QStringLiteral("\n") + originalDetail;
	widgets.details->setToolTip(detail.isEmpty() ? QString()
						    : QStringLiteral("<p>%1</p>").arg(detail.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
	widgets.details->setAccessibleDescription(detail);
	const bool liveWarning = isYouTubeTarget(target) && runtimePlatformIsWarning(runtime.platform) &&
				 runtimeTransportIsRunning(runtime);
	const QString detailStyle = liveWarning
		? QStringLiteral("QLabel#dskTargetState { color: #e8bd59; font-family: 'Bahnschrift Light Condensed'; font-size: 12px; letter-spacing: 0.5px; border: 0; background: transparent; }")
		: (isRunning(target, runtime)
			   ? QStringLiteral("QLabel#dskTargetState { color: #b8c4cc; font-family: 'Bahnschrift Light Condensed'; font-size: 12px; letter-spacing: 0.5px; border: 0; background: transparent; }")
			   : QStringLiteral("QLabel#dskTargetState { color: #aeb7c1; font-family: 'Bahnschrift Light Condensed'; font-size: 12px; letter-spacing: 0.5px; border: 0; background: transparent; }"));
	if (widgets.details->styleSheet() != detailStyle)
		widgets.details->setStyleSheet(detailStyle);
	if (widgets.statusLight)
		static_cast<StatusLight *>(widgets.statusLight)
			->setColor(startSuppressed ? QColor(QStringLiteral("#66717a")) : statusColor(target, runtime));
	widgets.button->setProperty("targetId", target.id);
	const bool transitioning = isBusy(target, runtime);
	widgets.button->setProperty("transitioning", transitioning);
	widgets.button->setProperty("stopMode", running);
	const QString action = actionText(target, runtime);
	widgets.button->setText(action);
	widgets.button->setAccessibleName(QString("%1 %2").arg(action, target.name));
	widgets.button->setToolTip(startSuppressed
					  ? localizedText("Controls.TwitchHelp", "Use the OBS Twitch row for Dual Format streaming.")
					  : (running ? localizedText("Controls.StopHelp", "Stop only %1.").arg(target.name)
									: localizedText("Controls.StartHelp", "Start only %1.").arg(target.name)));
	if (widgets.actionMenu) {
		widgets.actionMenu->setAccessibleName(localizedText("Controls.MenuHelp", "More stream actions for %1.").arg(target.name));
		widgets.actionMenu->setToolTip(localizedText("Controls.MenuHelp", "More stream actions for %1.").arg(target.name));
	}
	widgets.button->setEnabled(!startSuppressed && !transitioning);
	const QString style = buttonStyle(target, runtime, startSuppressed);
	if (widgets.button->styleSheet() != style)
		widgets.button->setStyleSheet(style);
}

StreamControlsDock::RowWidgets StreamControlsDock::createObsNativeRow()
{
	RowWidgets widgets = createVisualRow(QStringLiteral("custom"), localizedText("Controls.Obs", "OBS Native Stream"));
	connect(widgets.button, &QPushButton::clicked, this, &StreamControlsDock::handleObsNativeClicked);
	const QString settingsHelp = localizedText("Controls.ObsSettingsHelp", "Edit this destination in OBS: Settings → Stream.");
	widgets.actionMenu->setAccessibleName(localizedText("Controls.ObsMenu", "OBS stream options"));
	widgets.actionMenu->setToolTip(settingsHelp);
	auto *actionMenu = new QMenu(widgets.actionMenu);
	auto *settingsNotice = actionMenu->addAction(settingsHelp);
	settingsNotice->setEnabled(false);
	auto *include = actionMenu->addAction(localizedText("Controls.ObsIncludeInStartAll", "Include OBS in Start All"));
	include->setObjectName(QStringLiteral("dskObsIncludeInStartAll"));
	include->setCheckable(true);
	// The choice belongs to the OBS profile, so read it again each time the menu opens.
	connect(actionMenu, &QMenu::aboutToShow, include, [include] { include->setChecked(obsNativeIncludedInStartAll()); });
	connect(include, &QAction::triggered, this, [this](bool checked) {
		saveObsNativeIncludedInStartAll(checked);
		scheduleRefresh();
	});
	widgets.actionMenu->setMenu(actionMenu);
	return widgets;
}

void StreamControlsDock::updateObsNativeRow(RowWidgets &widgets, const QString &platformId,
					    const QString &serviceName, TwitchDualFormatState formatState,
					    const QString &detail)
{
	if (!widgets.row)
		return;
	const bool active = obs_frontend_streaming_active();
	const bool linked = !active && manager_ && platformId == QStringLiteral("youtube") &&
			    !manager_->obsYouTubeLinkedTarget().isEmpty();
	const bool preparing = linked && !active && !obsNativeTransitioning_ && !manager_->obsYouTubePreflightTarget().isEmpty();
	static_cast<PlatformBadge *>(widgets.badge)->setIdentity(platformId, serviceName);
	widgets.name->setText(serviceName);
	const auto youtubeRuntime = manager_ && active && platformId == QStringLiteral("youtube")
					    ? manager_->obsYouTubeRuntimeStatus()
					    : TargetRuntimeStatus{};
	QString youtubeDetail;
	if (active && platformId == QStringLiteral("youtube")) {
		if (youtubeRuntime.transport == TransportState::Stopping)
			youtubeDetail = localizedText("Controls.ObsStopping", "Stopping OBS native stream");
		else if (youtubeRuntime.transport == TransportState::Reconnecting)
			youtubeDetail = localizedText("Controls.ObsYouTubeReconnecting", "Reconnecting the horizontal feed");
		else if (youtubeRuntime.platform == PlatformLiveState::Live)
			youtubeDetail = localizedText("Controls.ObsYouTubeLive", "Horizontal feed sending · YouTube is live");
		else if (hasStudioBroadcastStatus(youtubeRuntime) && !youtubeRuntime.platformMessage.isEmpty())
			youtubeDetail = streamDetailForDisplay(youtubeRuntime.platformMessage);
		else if (youtubeRuntime.platform == PlatformLiveState::NeedsManualStart)
			youtubeDetail = localizedText("Controls.ObsYouTubeManual", "Horizontal feed sending · Start in YouTube Studio");
		else if (youtubeRuntime.platform == PlatformLiveState::Testing)
			youtubeDetail = localizedText("Controls.ObsYouTubeTesting", "Horizontal feed sending · YouTube preview");
		else if (youtubeRuntime.sessionSerial)
			youtubeDetail = localizedText("Controls.ObsYouTubeSending", "Horizontal feed sending · Checking YouTube");
		else
			youtubeDetail = localizedText("Controls.ObsYouTubeTransport", "OBS sending to YouTube");
	}
	widgets.details->setText(preparing ? localizedText("Controls.ObsYouTubePreparing", "Checking YouTube broadcast")
				 : obsNativeTransitioning_ && !obsNativeExpectedActive_ && obsNativeStopDelaySeconds_ > 0
				 ? localizedText("Stream.DelayStopping", "Sending buffered video")
				 : obsNativeTransitioning_
				 ? (obsNativeExpectedActive_ ? localizedText("Controls.ObsStarting", "Starting OBS native stream")
							     : localizedText("Controls.ObsStopping", "Stopping OBS native stream"))
				 : !youtubeDetail.isEmpty() ? youtubeDetail
				 : (active ? (twitchDualFormatActive(formatState)
					      ? localizedText("Controls.ObsTwitchLive", "Live - Twitch Dual Format")
					      : localizedText("Controls.ObsLive", "Live - OBS native stream"))
					   : twitchDualFormatRowStatus(formatState)));
	widgets.details->setToolTip(QStringLiteral("<p>%1</p>").arg(widgets.details->text().toHtmlEscaped()));
	widgets.details->setAccessibleDescription(widgets.details->text());
	widgets.row->setToolTip(detail);
	widgets.button->setProperty("cancelMode", preparing);
	widgets.button->setProperty("transitioning", obsNativeTransitioning_);
	widgets.button->update();
	widgets.button->setProperty("stopMode", active);
	const QString action = preparing ? localizedText("Controls.ObsYouTubeCancel", "Cancel")
			     : obsNativeTransitioning_ ? (obsNativeExpectedActive_ ? localizedText("Status.Starting", "Starting")
									     : localizedText("Status.Stopping", "Stopping"))
						      : (active ? localizedText("Controls.Stop", "Stop") : localizedText("Controls.Start", "Start"));
	widgets.button->setText(action);
	widgets.button->setAccessibleName(QString("%1 OBS native streaming").arg(action));
	widgets.button->setToolTip(preparing
				   ? localizedText("Controls.ObsYouTubeCancelHelp", "Cancel before OBS sends video.")
				   : linked && !active && !obsNativeTransitioning_
				   ? localizedText("Controls.ObsYouTubeReviewHelp", "Review the YouTube broadcast before starting OBS.")
				   : obsNativeTransitioning_
				   ? localizedText("Controls.ObsTransition", "OBS native streaming is changing state.")
				   : (active ? localizedText("Controls.ObsStop", "Stop OBS native streaming.")
					     : localizedText("Controls.ObsStart", "Start OBS native streaming with the OBS account/settings.")));
	widgets.button->setEnabled(!obsNativeTransitioning_);
	if (widgets.statusLight) {
		const bool youtubePending = !youtubeDetail.isEmpty() &&
					    (youtubeRuntime.platform != PlatformLiveState::Live ||
					     !youtubeFeedSending(youtubeRuntime.transport));
		const QColor color = preparing || obsNativeTransitioning_ || youtubePending
					     ? QColor(QStringLiteral("#e8bd59"))
					     : (active ? QColor(QStringLiteral("#58e58a"))
						       : QColor(QStringLiteral("#2ed47a")));
		static_cast<StatusLight *>(widgets.statusLight)->setColor(color);
	}
	const QString nativeColor = obsNativeTransitioning_ ? QStringLiteral("#8e979f")
						     : (active ? QStringLiteral("#ff6c72") : QStringLiteral("#e6e9ec"));
	const QString style = QStringLiteral(
		"QPushButton#dskTargetPrimaryAction { color: %1; background: transparent; border: 0; padding: 0; %2 "
		"font-family: 'Bahnschrift SemiBold Condensed'; font-size: 12px; font-weight: 700; }"
		"QPushButton#dskTargetPrimaryAction:hover { color: white; }")
		.arg(nativeColor, fixedButtonHeightStyle(30));
	if (widgets.button->styleSheet() != style)
		widgets.button->setStyleSheet(style);
}

} // namespace dsk
