#include "ui/button-height-style.hpp"
#include "core/title-access.hpp"
#include "core/title-session.hpp"
#include "ui/stream-title-dialog.hpp"
#include "core/oauth-connector.hpp"
#include "core/oauth-provider.hpp"
#include "core/output-target.hpp"
#include "core/platform-preset-registry.hpp"
#include "ui/layout-widget-utils.hpp"
#include "ui/neutral-platform-badge.hpp"
#include "ui/target-edit-dialog.hpp"
#include "ui/stream-display-text.hpp"
#include "ui/vertical-toolbar-widget.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTimeEdit>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QPainter>
#include <QScrollArea>
#include <QStyle>
#include <QString>
#include <QTextBrowser>
#include <QToolButton>
#include <QUrlQuery>
#include <QTimer>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <iostream>
#include <optional>
#include <utility>

namespace {

int failures = 0;

void check(bool condition, const char *message)
{
	if (!condition) {
		std::cerr << "FAIL: " << message << '\n';
		++failures;
	}
}

void testTargetEditDialogAddDefaults()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dialog.setNewTargetDefaults(dsk::newTargetId());
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	check(!accepted.id.isEmpty(), "dialog preserves target id");
	check(accepted.name == "New Target", "dialog preserves target name");
	check(accepted.platformId == "twitch", "dialog preserves platform");
	check(accepted.serverUrl == "rtmp://live.twitch.tv/app", "dialog preserves preset server");
	check(accepted.authMode == dsk::TargetAuthMode::ManualRtmp, "dialog defaults manual auth");
	check(accepted.encoderGroup == dsk::EncoderGroup::DskHorizontal, "dialog defaults horizontal DSK output");
	check(accepted.sceneMode == dsk::TargetSceneMode::FollowObs, "dialog defaults following OBS program");
	check(accepted.sceneName.isEmpty(), "dialog defaults empty routed scene");
	check(accepted.enabled, "dialog defaults target enabled");
	check(accepted.startWithAll, "dialog defaults start-all enabled");
	{
		dsk::TargetEditDialog review(platforms);
		auto legacy = accepted;
		legacy.serverUrl.clear();
		legacy.recoveryServerUrl = QStringLiteral("rtmps://example.test/live");
		legacy.authCredentialRef = QStringLiteral("test-reference");
		legacy.enabled = legacy.startWithAll = legacy.autoStartWithObs = false;
		review.setTarget(legacy);
		auto edited = legacy;
		review.fillTarget(edited);
		check(legacy.serverUrl.isEmpty() && edited.serverUrl == legacy.recoveryServerUrl &&
		      edited.recoveryServerUrl.isEmpty() && !edited.autoStartWithObs && !edited.startWithAll,
		      "migration endpoint only becomes active in the reviewed draft");
		auto *key = review.findChild<QLineEdit *>("dskTargetStreamKey");
		auto *server = review.findChild<QLineEdit *>("dskTargetServer");
		check(key && server && edited.authCredentialRef.isEmpty(), "unbound reference stays inactive");
		if (key && server) {
			const auto reenter = key->placeholderText();
			key->setText(QStringLiteral("test-input"));
			check(review.acceptedTarget().streamKey == "test-input", "manual recovery accepts fresh input");
			legacy.serverUrl = legacy.recoveryServerUrl;
			legacy.recoveryServerUrl.clear();
			review.setTarget(legacy);
			const auto keep = key->placeholderText();
			check(!reenter.isEmpty() && keep != reenter && review.acceptedTarget().authCredentialRef == legacy.authCredentialRef,
			      "saved endpoint keeps the reference and gives a distinct hint");
			server->setText("rtmps://other.test/live");
			check(key->placeholderText() == reenter && review.acceptedTarget().authCredentialRef.isEmpty(),
			      "changing the server immediately withdraws the keep hint");
			server->setText(legacy.serverUrl);
			check(key->placeholderText() == keep && review.acceptedTarget().authCredentialRef == legacy.authCredentialRef,
			      "restoring the original endpoint restores the reference");
		}
	}
	{
		dsk::TargetEditDialog issued(platforms);
		dsk::OutputTarget row;
		row.id = QStringLiteral("issued");
		row.name = QStringLiteral("Issued URL");
		row.platformId = QStringLiteral("custom");
		row.encoderGroup = dsk::EncoderGroup::DskHorizontal;
		issued.setTarget(row);
		auto *server = issued.findChild<QLineEdit *>("dskTargetServer");
		auto *key = issued.findChild<QLineEdit *>("dskTargetStreamKey");
		server->setText(QStringLiteral("rtmp://example.test/live?key=server-part"));
		check(!issued.validateForSave(), "an issued server URL still needs a stream key");
		key->setText(QStringLiteral("stream-part"));
		auto saved = issued.acceptedTarget();
		check(issued.validateForSave() && saved.serverUrl == "rtmp://example.test/live" && saved.serverParams &&
		      dsk::streamKeyOnly(saved.streamKey) == "stream-part" &&
		      dsk::serverParamsOnly(saved.streamKey) == "?key=server-part",
		      "the secret part of a server URL is saved with the stream key");
		issued.setTarget(saved);
		check(!server->text().contains("server-part") && key->text() == "stream-part" &&
		      issued.acceptedTarget().streamKey == saved.streamKey, "an unchanged edit keeps the hidden part");
		key->setText(QStringLiteral("new-key"));
		check(dsk::serverParamsOnly(issued.acceptedTarget().streamKey) == "?key=server-part", "a new key keeps a readable hidden part");
		saved.streamKey.clear();
		saved.authCredentialRef = QStringLiteral("test-reference");
		issued.setTarget(saved);
		check(issued.validateForSave() && issued.acceptedTarget().serverUrl == saved.serverUrl &&
		      issued.acceptedTarget().serverParams && issued.acceptedTarget().authCredentialRef == saved.authCredentialRef,
		      "a stored credential is kept with its hidden part");
		key->setText(QStringLiteral("new-key"));
		QString reason;
		check(!issued.validateForSave(&reason) && !dsk::validationMessageForDisplay(reason).isEmpty(),
		      "a new key asks for the full server URL");
		server->setText(QStringLiteral("rtmp://example.test/live?key=next"));
		check(issued.validateForSave() && issued.acceptedTarget().authCredentialRef.isEmpty() &&
		      dsk::serverParamsOnly(issued.acceptedTarget().streamKey) == "?key=next", "a full new URL replaces both parts");
		server->setText(QStringLiteral("rtmp://example.test/live"));
		check(!issued.acceptedTarget().serverParams && issued.acceptedTarget().streamKey == "new-key", "a plain URL has no hidden part");
		row.serverUrl = QStringLiteral("rtmp://example.test/live");
		row.serverParams = true;
		row.streamKey = QStringLiteral("stream-part\n?key=old");
		row.authCredentialRef = QStringLiteral("test-reference");
		for (const bool blank : {false, true}) {
			issued.setTarget(row);
			if (blank)
				key->clear();
			server->setText(QStringLiteral("rtmp://example.test/live?key=again"));
			const auto pasted = issued.acceptedTarget();
			check(issued.validateForSave() && dsk::streamKeyOnly(pasted.streamKey) == "stream-part" &&
			      dsk::serverParamsOnly(pasted.streamKey) == "?key=again" && pasted.authCredentialRef.isEmpty(),
			      "pasting the same server URL again keeps the saved stream key");
		}
		for (const auto *other : {"rtmp://other.test/live?key=again", "rtmp://example.test/live2?key=again",
					  "rtmp://example.test.evil/live?key=again"}) {
			issued.setTarget(row);
			server->setText(QString::fromLatin1(other));
			check(!issued.validateForSave(&reason) && !issued.acceptedTarget().streamKey.contains("stream-part") &&
			      reason == "Stream key is needed for the new server." &&
			      dsk::validationMessageForDisplay(reason) != reason, "a different server never gets the saved key");
			key->setText(QStringLiteral("other-key"));
			check(issued.validateForSave(), "a different server works with its own key");
		}
		server->setText(QStringLiteral("rtmp://user:pass@example.test/live"));
		check(!issued.validateForSave(), "a login inside the server URL is still refused");
	}

	auto *platform = dialog.findChild<QComboBox *>(QStringLiteral("dskTargetPlatform"));
	auto *presetServer = dialog.findChild<QPushButton *>(QStringLiteral("dskUsePresetServer"));
	auto *streamKey = dialog.findChild<QLineEdit *>(QStringLiteral("dskTargetStreamKey"));
	auto *platformHint = dialog.findChild<QLabel *>(QStringLiteral("dskPlatformHint"));
	check(platform != nullptr, "dialog exposes the platform selector for UI behavior tests");
	check(presetServer != nullptr, "dialog exposes the preset server button for UI behavior tests");
	check(streamKey != nullptr, "dialog exposes the stream key field for UI behavior tests");
	check(platformHint != nullptr, "dialog exposes the platform hint for UI behavior tests");
	if (presetServer)
		check(presetServer->isEnabled(), "Twitch enables its server preset");
	if (streamKey)
		check(streamKey->placeholderText() == "Enter stream key", "new Twitch target asks for a stream key");
	if (platform) {
		platform->setCurrentIndex(platform->findData(QStringLiteral("youtube")));
		dialog.fillTarget(accepted);
		check(accepted.platformId == "youtube", "new target switches to YouTube");
		check(accepted.serverUrl == "rtmp://a.rtmp.youtube.com/live2",
		      "new target follows the selected YouTube server preset");
		if (presetServer)
			check(presetServer->isEnabled(), "YouTube enables its server preset");

		platform->setCurrentIndex(platform->findData(QStringLiteral("kick")));
		dialog.fillTarget(accepted);
		check(accepted.platformId == "kick", "new target switches to Kick");
		check(accepted.serverUrl == "rtmps://fa-live-cf.kick.com/app",
		      "new target follows the selected Kick server preset");
		if (presetServer)
			check(presetServer->isEnabled(), "Kick enables its server preset");

		platform->setCurrentIndex(platform->findData(QStringLiteral("custom")));
		dialog.fillTarget(accepted);
		check(accepted.serverUrl.isEmpty(), "custom target clears a previously followed platform preset");
		check(accepted.authMode == dsk::TargetAuthMode::ManualRtmp, "custom target uses Manual RTMP authentication");
		if (presetServer)
			check(!presetServer->isEnabled(), "custom target disables an unavailable server preset");
		if (streamKey)
			check(streamKey->placeholderText() == "Enter stream key", "custom target asks for a stream key");
		if (platformHint)
			check(!platformHint->isHidden() && platformHint->text().contains("supplied by the platform"),
			      "custom target explains where to get its RTMP URL");
	}
}

void testRowButtonsIgnoreThemeHeight()
{
	QWidget host;
	host.setStyleSheet(QStringLiteral("QPushButton { height: 19px; max-height: 19px; margin-top: 1px; "
					  "margin-bottom: 1px; padding: 2px 16px; }"));
	auto *layout = new QHBoxLayout(&host);
	layout->setContentsMargins(0, 0, 0, 0);
	auto *menu = new QToolButton(&host);
	menu->setFixedSize(32, 30);
	auto *start = new QPushButton(&host);
	start->setFixedSize(42, 30);
	start->setStyleSheet(QStringLiteral("QPushButton { border: 0; padding: 0; %1 }").arg(dsk::fixedButtonHeightStyle(30)));
	layout->addWidget(menu);
	layout->addWidget(start);
	host.show();
	QCoreApplication::processEvents();
	check(start->height() == menu->height() && start->y() == menu->y() && host.rect().contains(start->geometry()),
	      "start button lines up with the edit button and is not clipped under an OBS theme");
	host.hide();
}

void testCanvasToolbarActualWidgetGeometry()
{
	QWidget host;
	host.setStyleSheet(QStringLiteral("QToolButton { padding: 6px 12px; font-size: 14px; }"));
	auto *root = new QVBoxLayout(&host);
	root->setContentsMargins(0, 0, 0, 0);
	auto *status = new QLabel(QStringLiteral("Horizontal Program: Default"), &host);
	status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	auto *snap = new QCheckBox(QStringLiteral("Snap"), &host);
	auto makeButton = [&host](const QString &text) {
		auto *button = new QToolButton(&host);
		button->setText(text);
		button->setToolTip(text);
		button->setIcon(host.style()->standardIcon(QStyle::SP_FileDialogDetailedView));
		return button;
	};
	auto *setup = makeButton(QStringLiteral("Setup"));
	auto *transform = makeButton(QStringLiteral("Transform"));
	auto *links = makeButton(QStringLiteral("OBS Link"));
	auto *toolbar = new dsk::VerticalToolbarWidget(status, snap, setup, transform, links, &host);
	root->addWidget(toolbar);
	host.resize(300, 140);
	host.show();
	QCoreApplication::processEvents();
	check(setup->toolButtonStyle() == Qt::ToolButtonIconOnly,
	      "canvas toolbar uses compact mode when actual styled text buttons do not fit");
	for (const int width : {700, 160, 300, 700, 160}) {
		host.resize(width, 140);
		QCoreApplication::processEvents();
		check(toolbar->layout()->count() == 5, "canvas toolbar mode changes preserve exactly five layout items");
		const QList<QWidget *> controls{status, snap, setup, transform, links};
		for (int i = 0; i < controls.size(); ++i) {
			check(controls[i]->parentWidget() == toolbar, "toolbar owns all controls after a mode change");
			check(toolbar->rect().contains(controls[i]->geometry()), "toolbar contains every control rectangle");
			for (int j = i + 1; j < controls.size(); ++j)
				check(!controls[i]->geometry().intersects(controls[j]->geometry()),
				      "toolbar controls never overlap after resizing");
		}
	}
	host.resize(500, 140);
	host.setStyleSheet(QStringLiteral("QToolButton { padding: 12px 24px; font-size: 28px; }"));
	QCoreApplication::processEvents();
	QCoreApplication::processEvents();
	check(setup->toolButtonStyle() == Qt::ToolButtonIconOnly,
	      "canvas toolbar remeasures text after an OBS theme or font scale change");
	check(toolbar->layout()->count() == 5, "theme changes do not duplicate toolbar controls");
	host.hide();
}

void testIndependentCanvasOutputSelection()
{
	dsk::PlatformPresetRegistry platforms;
	for (const QByteArray locale : {QByteArrayLiteral("en-US"), QByteArrayLiteral("ja-JP")}) {
		qputenv("DSK_UI_TEST_LOCALE", locale);
		dsk::TargetEditDialog dialog(platforms);
		dialog.setNewTargetDefaults(QStringLiteral("canvas-choice"));
		auto *outputs = dialog.findChild<QComboBox *>(QStringLiteral("dskOutputDirection"));
		check(outputs != nullptr, "destination editor offers the independent horizontal canvas");
		if (!outputs)
			continue;
		check(outputs->count() == 3, "destination editor has three distinct canvas choices");
		const int mainIndex = outputs->findData(QStringLiteral("dsk-horizontal"));
		const int horizontalIndex = outputs->findData(QStringLiteral("dsk-horizontal-canvas"));
		check(mainIndex >= 0 && horizontalIndex >= 0 && mainIndex != horizontalIndex,
		      "legacy OBS main and new horizontal canvas are separate UI choices");
		check(mainIndex >= 0 && outputs->itemText(mainIndex).contains(
			locale == "ja-JP" ? QStringLiteral("OBS メイン") : QStringLiteral("OBS Main")),
		      "OBS main label is explicit in both locales");
		for (const auto group : {dsk::EncoderGroup::DskHorizontal, dsk::EncoderGroup::DskHorizontalCanvas,
					 dsk::EncoderGroup::DskVertical}) {
			outputs->setCurrentIndex(outputs->findData(dsk::encoderGroupToString(group)));
			dsk::OutputTarget accepted;
			dialog.fillTarget(accepted);
			check(accepted.encoderGroup == group, "canvas choice round trips through the destination editor");
		}
	}
	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("en-US"));
}

bool dialogHasLabel(const dsk::TargetEditDialog &dialog, const QString &text)
{
	for (const QLabel *label : dialog.findChildren<QLabel *>()) {
		if (label->text() == text)
			return true;
	}
	return false;
}

void testTargetEditDialogLocalizationAndAdvancedSettings()
{
	dsk::PlatformPresetRegistry platforms;

	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("ja-JP"));
	dsk::TargetEditDialog japaneseDialog(platforms);
	japaneseDialog.setNewTargetDefaults(QStringLiteral("japanese-setup"));
	auto *japaneseIntro = japaneseDialog.findChild<QLabel *>(QStringLiteral("dskTargetIntro"));
	auto *japaneseAdvanced =
		japaneseDialog.findChild<QToolButton *>(QStringLiteral("dskAdvancedSettingsToggle"));
	auto *japaneseAdvancedPanel =
		japaneseDialog.findChild<QWidget *>(QStringLiteral("dskAdvancedSettingsPanel"));
	auto *japaneseVideoEncoder =
		japaneseDialog.findChild<QComboBox *>(QStringLiteral("dskTargetVideoEncoder"));
	auto *japaneseContent =
		japaneseDialog.findChild<QWidget *>(QStringLiteral("dskTargetContent"));
	auto *japaneseScrollArea =
		japaneseDialog.findChild<QScrollArea *>(QStringLiteral("dskTargetScrollArea"));
	auto *japaneseBasicForm =
		japaneseDialog.findChild<QFormLayout *>(QStringLiteral("dskTargetBasicForm"));
	auto *japaneseAdvancedForm =
		japaneseDialog.findChild<QFormLayout *>(QStringLiteral("dskTargetAdvancedForm"));
	auto *japaneseAuthStatus =
		japaneseDialog.findChild<QLabel *>(QStringLiteral("dskTargetAuthStatus"));
	auto *japanesePlatformHint =
		japaneseDialog.findChild<QLabel *>(QStringLiteral("dskPlatformHint"));

	check(dsk::validationMessageForDisplay(QStringLiteral("Select two different YouTube stream keys for horizontal and vertical.")) ==
		      QStringLiteral("横用と縦用に、別々のYouTube配信キーを選んでください。"),
	      "Japanese horizontal and vertical validation gives the corrective action");
	check(dsk::streamDetailForDisplay(QStringLiteral("16:9: RTMP sending / 9:16: Reconnecting")) ==
		      QStringLiteral("横：配信中／縦：再接続中"),
	      "Japanese runtime detail localizes each horizontal and vertical output");
	check(dsk::streamDetailForDisplay(QStringLiteral("16:9: Idle / 9:16: Failed: Failed to create video encoder.")) ==
		      QStringLiteral("横：停止済み／縦：映像エンコーダーを起動できませんでした。出力設定を確認してください。"),
	      "Japanese dual output identifies the failed side and gives the actionable error");
	check(dsk::streamDetailForDisplay(QStringLiteral("9:16: Stream key is empty.")) ==
		      QStringLiteral("縦：配信キーを入力してください。"),
	      "Japanese dual output localizes vertical preflight errors before either output starts");
	check(dsk::oauthErrorForDisplay(QStringLiteral("Could not listen on http://localhost:17371/callback: Address in use")).contains(
		      QStringLiteral("ログインに使うポートを開けませんでした")),
	      "Japanese login errors distinguish an unavailable callback port");
	check(dsk::streamDetailForDisplay(QStringLiteral("Reconnecting in 4 sec")) ==
		      QStringLiteral("4秒後に再接続します"),
	      "Japanese reconnect countdown retains the actual delay");
	check(dsk::streamErrorForDisplay(QStringLiteral("Connection failed. test detail")) ==
		      QStringLiteral("配信サーバーに接続できませんでした。詳細：test detail"),
	      "Japanese connection errors keep the technical detail after the translated summary");
	check(dsk::oauthErrorForDisplay(QStringLiteral("OAuth login timed out. Start the login again.")) ==
		      QStringLiteral("ログインの制限時間を過ぎました。もう一度ログインしてください。"),
	      "Japanese OAuth timeout tells the user to sign in again");
	check(japanesePlatformHint && japanesePlatformHint->isHidden(),
	      "destinations with a server preset do not repeat the server guidance");
	check(japaneseDialog.windowTitle() == QStringLiteral("配信先を編集"),
	      "Japanese environment localizes the target editor title");
	check(japaneseIntro && japaneseIntro->text().contains(QStringLiteral("配信先を1つ設定")),
	      "Japanese environment localizes the target editor introduction");
	check(dialogHasLabel(japaneseDialog, QStringLiteral("配信先名")),
	      "Japanese environment localizes the basic form labels");
	check(dialogHasLabel(japaneseDialog, QStringLiteral("出力方向")),
	      "Japanese environment localizes the output mode label");
	check(japaneseAdvanced && japaneseAdvanced->text() == QStringLiteral("高度な設定"),
	      "Japanese environment localizes the advanced settings toggle");
	check(japaneseAdvancedPanel && japaneseAdvancedPanel->isHidden(),
	      "advanced settings are collapsed by default");
	check(japaneseContent && japaneseContent->layout() &&
		      japaneseContent->layout()->alignment().testFlag(Qt::AlignTop),
	      "target editor content stays top-aligned instead of stretching into empty space");
	check(japaneseScrollArea && japaneseScrollArea->alignment().testFlag(Qt::AlignTop),
	      "target editor scroll area pins compact content to the top");
	check(japaneseIntro &&
		      japaneseIntro->sizePolicy().verticalPolicy() == QSizePolicy::Fixed,
	      "target editor introduction cannot absorb unused vertical space");
	check(japaneseBasicForm && japaneseAdvancedForm &&
		      japaneseBasicForm->horizontalSpacing() == japaneseAdvancedForm->horizontalSpacing() &&
		      japaneseBasicForm->verticalSpacing() == japaneseAdvancedForm->verticalSpacing(),
	      "basic and advanced forms use the same spacing rules");
	check(japaneseBasicForm && japaneseAdvancedForm &&
		      japaneseBasicForm->labelAlignment() == japaneseAdvancedForm->labelAlignment() &&
		      japaneseBasicForm->fieldGrowthPolicy() == japaneseAdvancedForm->fieldGrowthPolicy(),
	      "basic and advanced forms align labels and fields consistently");
	if (japaneseBasicForm && japaneseAuthStatus) {
		int row = -1;
		QFormLayout::ItemRole role = QFormLayout::LabelRole;
		japaneseBasicForm->getWidgetPosition(japaneseAuthStatus, &row, &role);
		check(row >= 0 && role == QFormLayout::SpanningRole,
		      "authentication guidance spans the full form width without an empty label column");
	}
	if (japaneseBasicForm && japanesePlatformHint) {
		int row = -1;
		QFormLayout::ItemRole role = QFormLayout::LabelRole;
		japaneseBasicForm->getWidgetPosition(japanesePlatformHint, &row, &role);
		check(row >= 0 && role == QFormLayout::SpanningRole,
		      "platform guidance spans the full form width without an empty label column");
	}
	japaneseDialog.resize(620, 780);
	japaneseDialog.show();
	QCoreApplication::processEvents();
	check(japaneseContent && japaneseIntro && japaneseContent->layout() &&
		      japaneseIntro->geometry().top() <=
			      japaneseContent->layout()->contentsMargins().top() + 1,
	      "target editor does not leave a blank band above the introduction");
	check(japaneseVideoEncoder &&
		      japaneseVideoEncoder->itemText(0) == QStringLiteral("自動（推奨・H.264）"),
	      "Japanese environment uses an unambiguous automatic encoder label");
	check(japaneseVideoEncoder &&
		      japaneseVideoEncoder->toolTip().contains(QStringLiteral("DSK専用の別エンコーダー")) &&
		      japaneseVideoEncoder->toolTip().contains(QStringLiteral("OBS標準配信")),
	      "Japanese encoder help explains that DSK creates a separate encoder");
	if (japaneseAdvanced)
		japaneseAdvanced->setChecked(true);
	check(japaneseAdvancedPanel && !japaneseAdvancedPanel->isHidden(),
	      "advanced settings can be expanded");

	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("en-US"));
	dsk::TargetEditDialog englishDialog(platforms);
	auto *englishAdvanced =
		englishDialog.findChild<QToolButton *>(QStringLiteral("dskAdvancedSettingsToggle"));
	auto *englishVideoEncoder =
		englishDialog.findChild<QComboBox *>(QStringLiteral("dskTargetVideoEncoder"));

	check(englishDialog.windowTitle() == QStringLiteral("Edit Destination"),
	      "English environment keeps the target editor in English");
	check(dialogHasLabel(englishDialog, QStringLiteral("Destination name")),
	      "English environment uses English basic form labels");
	check(englishAdvanced && englishAdvanced->text() == QStringLiteral("Advanced settings"),
	      "English environment localizes the advanced settings toggle");
	check(englishVideoEncoder &&
		      englishVideoEncoder->itemText(0) == QStringLiteral("Auto (recommended - H.264)"),
	      "English automatic encoder label does not imply sharing OBS output");
	check(englishVideoEncoder &&
		      !englishVideoEncoder->itemText(0).contains(QStringLiteral("OBS"), Qt::CaseInsensitive),
	      "automatic encoder label removes the misleading OBS wording");
	check(englishVideoEncoder &&
		      englishVideoEncoder->toolTip().contains(QStringLiteral("separate DSK encoder")) &&
		      englishVideoEncoder->toolTip().contains(QStringLiteral("reuses compatible live OBS video")),
	      "English encoder help explains that DSK creates a separate encoder");
}

void testListSelectionCanBeClearedForPreviewBackgroundClick()
{
	QListWidget items;
	items.addItems({QStringLiteral("Camera"), QStringLiteral("Game")});
	items.setCurrentRow(0);
	check(items.currentRow() == 0 && !items.selectedItems().isEmpty(),
	      "vertical source list starts with a selected row");

	dsk::clearListWidgetSelection(&items);
	check(items.currentRow() == -1, "preview background click clears the current vertical source row");
	check(items.selectedItems().isEmpty(), "preview background click clears the vertical source selection");
}

void testSceneRoutingControlsAreHiddenByDefault()
{
	const QByteArray previous = qgetenv("DSK_EXPERIMENTAL_SCENE_ROUTING");
	qunsetenv("DSK_EXPERIMENTAL_SCENE_ROUTING");

	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	QComboBox *sceneMode = nullptr;
	for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
		if (combo->findData(QStringLiteral("fixed-scene")) >= 0 &&
		    combo->findData(QStringLiteral("linked-scene")) >= 0) {
			sceneMode = combo;
			break;
		}
	}
	QLineEdit *sceneName = nullptr;
	for (QLineEdit *lineEdit : dialog.findChildren<QLineEdit *>()) {
		if (lineEdit->placeholderText().contains(QStringLiteral("Fixed mode"))) {
			sceneName = lineEdit;
			break;
		}
	}

	check(sceneMode != nullptr, "dialog retains the experimental scene mode control");
	check(sceneMode && sceneMode->isHidden(), "scene routing mode is hidden by default");
	check(sceneName != nullptr, "dialog retains the experimental scene name control");
	check(sceneName && sceneName->isHidden(), "scene routing scene is hidden by default");

	qputenv("DSK_EXPERIMENTAL_SCENE_ROUTING", QByteArrayLiteral("1"));
	dsk::TargetEditDialog experimentalDialog(platforms);
	QComboBox *experimentalSceneMode = nullptr;
	for (QComboBox *combo : experimentalDialog.findChildren<QComboBox *>()) {
		if (combo->findData(QStringLiteral("fixed-scene")) >= 0 &&
		    combo->findData(QStringLiteral("linked-scene")) >= 0) {
			experimentalSceneMode = combo;
			break;
		}
	}
	check(experimentalSceneMode && !experimentalSceneMode->isHidden(),
	      "explicit experimental flag reveals scene routing controls");

	if (previous.isNull())
		qunsetenv("DSK_EXPERIMENTAL_SCENE_ROUTING");
	else
		qputenv("DSK_EXPERIMENTAL_SCENE_ROUTING", previous);
}

void testTargetEditDialogPreservesCustomServerAcrossPlatformChange()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = QStringLiteral("custom-server-target");
	input.name = QStringLiteral("Custom ingest");
	input.platformId = QStringLiteral("twitch");
	input.authMode = dsk::TargetAuthMode::ManualRtmp;
	input.serverUrl = QStringLiteral("rtmps://ingest.example.test/live");
	input.streamKey = QStringLiteral("key");
	dialog.setTarget(input);

	auto *platform = dialog.findChild<QComboBox *>(QStringLiteral("dskTargetPlatform"));
	check(platform != nullptr, "custom server test finds the platform selector");
	if (platform)
		platform->setCurrentIndex(platform->findData(QStringLiteral("youtube")));

	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);
	check(accepted.platformId == "youtube", "custom server target changes platform");
	check(accepted.serverUrl == "rtmps://ingest.example.test/live",
	      "platform change preserves an existing custom server URL");
}

void checkRoundTrip(const dsk::OutputTarget &input, const char *label)
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dialog.setTarget(input);
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	check(accepted.id == input.id, qPrintable(QString("%1 preserves id").arg(label)));
	check(accepted.name == input.name, qPrintable(QString("%1 preserves name").arg(label)));
	check(accepted.platformId == input.platformId, qPrintable(QString("%1 preserves platform").arg(label)));
	check(accepted.authMode == input.authMode, qPrintable(QString("%1 preserves auth mode").arg(label)));
	check(accepted.authAccountName == input.authAccountName, qPrintable(QString("%1 preserves auth account").arg(label)));
	check(accepted.authCredentialRef == input.authCredentialRef, qPrintable(QString("%1 preserves auth credential ref").arg(label)));
	if (input.authMode == dsk::TargetAuthMode::TwitchOAuth ||
	    input.authMode == dsk::TargetAuthMode::KickOAuth) {
		check(accepted.oauthClientId.isEmpty(), qPrintable(QString("%1 removes legacy user OAuth client id").arg(label)));
		check(accepted.oauthClientSecret.isEmpty(), qPrintable(QString("%1 removes legacy user OAuth client secret").arg(label)));
		check(accepted.oauthClientSecretRef.isEmpty(), qPrintable(QString("%1 removes legacy OAuth client secret ref").arg(label)));
	} else {
		check(accepted.oauthClientId == input.oauthClientId, qPrintable(QString("%1 preserves OAuth client id").arg(label)));
		check(accepted.oauthClientSecret == input.oauthClientSecret, qPrintable(QString("%1 preserves OAuth client secret").arg(label)));
		check(accepted.oauthClientSecretRef == input.oauthClientSecretRef, qPrintable(QString("%1 preserves OAuth client secret ref").arg(label)));
	}
	check(accepted.oauthRefreshToken == input.oauthRefreshToken, qPrintable(QString("%1 preserves OAuth refresh token").arg(label)));
	check(accepted.oauthRefreshTokenRef == input.oauthRefreshTokenRef, qPrintable(QString("%1 preserves OAuth refresh token ref").arg(label)));
	check(accepted.serverUrl == input.serverUrl.trimmed(), qPrintable(QString("%1 preserves trimmed server").arg(label)));
	check(accepted.streamKey == input.streamKey, qPrintable(QString("%1 preserves stream key").arg(label)));
	check(accepted.encoderGroup == input.encoderGroup, qPrintable(QString("%1 preserves encoder group").arg(label)));
	check(accepted.useSharedEncoder == input.useSharedEncoder, qPrintable(QString("%1 preserves shared encoder").arg(label)));
	check(accepted.autoStartWithObs == input.autoStartWithObs, qPrintable(QString("%1 preserves auto start").arg(label)));
	check(accepted.autoStopWithObs == input.autoStopWithObs, qPrintable(QString("%1 preserves auto stop").arg(label)));
	check(accepted.reconnectEnabled == input.reconnectEnabled, qPrintable(QString("%1 preserves reconnect enabled").arg(label)));
	check(accepted.reconnectMaxRetries == input.reconnectMaxRetries, qPrintable(QString("%1 preserves reconnect retries").arg(label)));
	check(accepted.reconnectDelaySeconds == input.reconnectDelaySeconds, qPrintable(QString("%1 preserves reconnect delay").arg(label)));
	check(accepted.videoBitrateKbps == input.videoBitrateKbps, qPrintable(QString("%1 preserves video bitrate").arg(label)));
	check(accepted.audioBitrateKbps == input.audioBitrateKbps, qPrintable(QString("%1 preserves audio bitrate").arg(label)));
	check(accepted.keyframeSeconds == input.keyframeSeconds, qPrintable(QString("%1 preserves keyframe interval").arg(label)));
	check(accepted.videoEncoderId == input.videoEncoderId, qPrintable(QString("%1 preserves video encoder id").arg(label)));
	check(accepted.audioEncoderId == input.audioEncoderId, qPrintable(QString("%1 preserves audio encoder id").arg(label)));
	check(accepted.sceneMode == input.sceneMode, qPrintable(QString("%1 preserves scene routing mode").arg(label)));
	check(accepted.sceneName == input.sceneName.trimmed(), qPrintable(QString("%1 preserves scene routing fallback").arg(label)));
	check(accepted.sceneUuid == input.sceneUuid.trimmed(), qPrintable(QString("%1 preserves scene routing fallback UUID").arg(label)));
	check(accepted.sceneRoutes.size() == input.sceneRoutes.size(), qPrintable(QString("%1 preserves scene route count").arg(label)));
	for (int i = 0; i < accepted.sceneRoutes.size() && i < input.sceneRoutes.size(); ++i) {
		check(accepted.sceneRoutes[i].obsSceneName == input.sceneRoutes[i].obsSceneName,
		      qPrintable(QString("%1 preserves scene route OBS name").arg(label)));
		check(accepted.sceneRoutes[i].obsSceneUuid == input.sceneRoutes[i].obsSceneUuid,
		      qPrintable(QString("%1 preserves scene route OBS UUID").arg(label)));
		check(accepted.sceneRoutes[i].outputSceneName == input.sceneRoutes[i].outputSceneName,
		      qPrintable(QString("%1 preserves scene route output name").arg(label)));
		check(accepted.sceneRoutes[i].outputSceneUuid == input.sceneRoutes[i].outputSceneUuid,
		      qPrintable(QString("%1 preserves scene route output UUID").arg(label)));
	}
	check(accepted.enabled == input.enabled, qPrintable(QString("%1 preserves enabled").arg(label)));
	check(accepted.startWithAll == input.startWithAll, qPrintable(QString("%1 preserves start with all").arg(label)));
	check(accepted.state == input.state, qPrintable(QString("%1 preserves state").arg(label)));
	check(accepted.lastError == input.lastError, qPrintable(QString("%1 preserves last error").arg(label)));
}

void testTargetEditDialogRoundTrips()
{
	dsk::OutputTarget youtube;
	youtube.id = "target-youtube";
	youtube.name = "YouTube Vertical";
	youtube.platformId = "youtube";
	youtube.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	youtube.authAccountName = "channel@example.test";
	youtube.authCredentialRef = "DSK Multistream/oauth/youtube";
	youtube.oauthClientId = "youtube-client-id";
	youtube.oauthClientSecret = "youtube-client-secret";
	youtube.oauthClientSecretRef = "DSK Multistream/oauth-client-secret/youtube";
	youtube.oauthRefreshToken = "youtube-refresh-token";
	youtube.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/youtube";
	youtube.serverUrl = " rtmps://youtube.example/live ";
	youtube.streamKey = "yt-secret";
	youtube.encoderGroup = dsk::EncoderGroup::DskVertical;
	youtube.useSharedEncoder = false;
	youtube.autoStartWithObs = false;
	youtube.autoStopWithObs = false;
	youtube.reconnectEnabled = true;
	youtube.reconnectMaxRetries = 33;
	youtube.reconnectDelaySeconds = 9;
	youtube.videoBitrateKbps = 8000;
	youtube.audioBitrateKbps = 192;
	youtube.keyframeSeconds = 4;
	youtube.videoEncoderId = "obs_x264";
	youtube.audioEncoderId = "ffmpeg_aac";
	youtube.sceneMode = dsk::TargetSceneMode::LinkedScene;
	youtube.sceneName = "YouTube fallback";
	youtube.sceneUuid = "youtube-fallback-uuid";
	youtube.sceneRoutes.push_back({"Game", "game-uuid", "Game YouTube", "game-youtube-uuid"});
	youtube.sceneRoutes.push_back({"Talk", "talk-uuid", "Talk YouTube", "talk-youtube-uuid"});
	youtube.enabled = false;
	youtube.startWithAll = false;
	youtube.state = dsk::TargetState::Error;
	youtube.lastError = "previous error";
	checkRoundTrip(youtube, "YouTube OAuth target");

	dsk::OutputTarget twitch = youtube;
	twitch.id = "target-twitch";
	twitch.name = "Twitch Horizontal";
	twitch.platformId = "twitch";
	twitch.authMode = dsk::TargetAuthMode::TwitchOAuth;
	twitch.authAccountName = "twitch-user";
	twitch.authCredentialRef = "DSK Multistream/oauth/twitch";
	twitch.oauthRefreshToken.clear();
	twitch.oauthRefreshTokenRef.clear();
	twitch.serverUrl = "rtmp://live.twitch.tv/app";
	twitch.encoderGroup = dsk::EncoderGroup::DskHorizontal;
	twitch.enabled = true;
	twitch.startWithAll = true;
	twitch.state = dsk::TargetState::Live;
	twitch.lastError.clear();
	checkRoundTrip(twitch, "Twitch OAuth target");

	dsk::OutputTarget kick = twitch;
	kick.id = "target-kick";
	kick.name = "Kick Horizontal";
	kick.platformId = "kick";
	kick.authMode = dsk::TargetAuthMode::KickOAuth;
	kick.authAccountName = "kick-user";
	kick.authCredentialRef = "DSK Multistream/oauth/kick";
	kick.serverUrl = "rtmps://stream.kick.com/1234567890";
	checkRoundTrip(kick, "Kick OAuth target");

	dsk::OutputTarget legacy = youtube;
	legacy.id = "target-legacy-manual";
	legacy.name = "Legacy Manual RTMP";
	legacy.platformId = "tiktok";
	legacy.authMode = dsk::TargetAuthMode::ManualRtmp;
	legacy.serverUrl = "rtmps://legacy.example/live";
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dialog.setTarget(legacy);
	dsk::OutputTarget migrated;
	dialog.fillTarget(migrated);
	check(migrated.platformId == "custom", "removed legacy preset migrates to Manual RTMP");
	check(migrated.serverUrl == legacy.serverUrl, "legacy Manual RTMP migration preserves the server URL");
	check(migrated.streamKey == legacy.streamKey, "legacy Manual RTMP migration preserves the stream key");
}

void testTargetEditDialogClearsUnusedOAuthSecrets()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dsk::OutputTarget input;
	input.id = QStringLiteral("target-stale-oauth");
	input.name = QStringLiteral("Manual target");
	input.platformId = QStringLiteral("custom");
	input.authMode = dsk::TargetAuthMode::ManualRtmp;
	input.oauthClientId = QStringLiteral("stale-client");
	input.oauthClientSecret = QStringLiteral("stale-secret");
	input.oauthClientSecretRef = QStringLiteral("DSK Multistream/oauth-client-secret/stale");
	input.oauthRefreshToken = QStringLiteral("stale-token");
	input.oauthRefreshTokenRef = QStringLiteral("DSK Multistream/oauth-refresh-token/stale");
	input.serverUrl = QStringLiteral("rtmp://example.test/live");
	input.streamKey = QStringLiteral("stream-key");

	dialog.setTarget(input);
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	check(accepted.oauthClientId.isEmpty(), "manual target clears stale OAuth client id");
	check(accepted.oauthClientSecret.isEmpty(), "manual target clears stale OAuth client secret");
	check(accepted.oauthClientSecretRef.isEmpty(), "manual target clears stale OAuth client secret ref");
	check(accepted.oauthRefreshToken.isEmpty(), "manual target clears stale OAuth refresh token");
	check(accepted.oauthRefreshTokenRef.isEmpty(), "manual target clears stale OAuth refresh token ref");
}

void testTargetEditDialogRepeatedUse()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	for (int i = 0; i < 50; ++i) {
		dialog.setNewTargetDefaults(QString("new-target-%1").arg(i));
		dsk::OutputTarget accepted;
		dialog.fillTarget(accepted);
		check(accepted.id == QString("new-target-%1").arg(i), "repeated new target preserves id");
		check(accepted.platformId == "twitch", "repeated new target defaults Twitch");
		check(accepted.authCredentialRef.isEmpty(), "repeated new target clears credential ref");
		check(accepted.oauthClientId.isEmpty(), "repeated new target clears OAuth client id");
		check(accepted.oauthClientSecret.isEmpty(), "repeated new target clears OAuth client secret");
		check(accepted.oauthClientSecretRef.isEmpty(), "repeated new target clears OAuth client secret ref");
		check(accepted.oauthRefreshToken.isEmpty(), "repeated new target clears OAuth refresh token");
		check(accepted.oauthRefreshTokenRef.isEmpty(), "repeated new target clears OAuth refresh token ref");
		check(accepted.videoEncoderId.isEmpty(), "repeated new target clears video encoder id");
		check(accepted.lastError.isEmpty(), "repeated new target clears last error");
	}
}

void testTargetEditDialogAcceptCachesResult()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dsk::OutputTarget input;
	input.id = "target-save-path";
	input.name = "Save Path YouTube";
	input.platformId = "youtube";
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	input.authAccountName = "youtube-user";
	input.authCredentialRef = "DSK Multistream/oauth/youtube";
	input.oauthClientId = "client-id";
	input.oauthClientSecret = "client-secret";
	input.oauthClientSecretRef = "DSK Multistream/oauth-client-secret/youtube";
	input.oauthRefreshToken = "refresh-token";
	input.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/youtube";
	input.serverUrl = " rtmps://a.rtmps.youtube.com/live2 ";
	input.streamKey = "saved-key";
	input.encoderGroup = dsk::EncoderGroup::DskVertical;
	input.useSharedEncoder = false;
	input.autoStartWithObs = false;
	input.autoStopWithObs = false;
	input.reconnectEnabled = true;
	input.reconnectMaxRetries = 12;
	input.reconnectDelaySeconds = 4;
	input.videoBitrateKbps = 6500;
	input.audioBitrateKbps = 160;
	input.keyframeSeconds = 2;
	input.videoEncoderId = "obs_x264";
	input.audioEncoderId = "ffmpeg_aac";
	input.enabled = true;
	input.startWithAll = false;

	dialog.setTarget(input);
	dialog.accept();

	const dsk::OutputTarget cached = dialog.acceptedTarget();
	check(cached.id == input.id, "accepted dialog exposes cached target id");
	check(cached.platformId == input.platformId, "cached accepted target preserves platform");

	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);
	check(accepted.id == input.id, "accepted dialog preserves id after Save");
	check(accepted.platformId == input.platformId, "accepted dialog preserves platform after Save");
	check(accepted.authMode == input.authMode, "accepted dialog preserves auth mode after Save");
	check(accepted.oauthClientSecret == input.oauthClientSecret, "accepted dialog preserves OAuth client secret after Save");
	check(accepted.oauthRefreshToken == input.oauthRefreshToken, "accepted dialog preserves OAuth refresh token after Save");
	check(accepted.serverUrl == input.serverUrl.trimmed(), "accepted dialog trims server after Save");
	check(accepted.streamKey == input.streamKey, "accepted dialog preserves stream key after Save");
	check(accepted.encoderGroup == input.encoderGroup, "accepted dialog preserves output mode after Save");
	check(accepted.enabled == input.enabled, "accepted dialog preserves enabled after Save");
	check(accepted.startWithAll == input.startWithAll, "accepted dialog preserves Start All flag after Save");
}

void testTargetEditDialogValidatesBeforeSave()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = "invalid-save-target";
	input.name = "Invalid target";
	input.platformId = "custom";
	input.authMode = dsk::TargetAuthMode::ManualRtmp;
	input.serverUrl = "not-an-rtmp-url";
	input.streamKey = "key";
	dialog.setTarget(input);

	QString error;
	check(!dialog.validateForSave(&error), "dialog rejects an invalid server before Save");
	check(error == "Server URL must start with rtmp:// or rtmps://.", "dialog reports the invalid server reason");

	input.serverUrl = "rtmps://ingest.example.test/live";
	input.streamKey.clear();
	dialog.setTarget(input);
	check(!dialog.validateForSave(&error), "dialog rejects a missing stream key before Save");
	check(error == "Stream key is empty.", "dialog reports the missing stream key reason");

	input.platformId = "tiktok";
	input.serverUrl = "rtmp://push.tiktokcdn.com/live";
	input.streamKey = "key";
	dialog.setTarget(input);
	dsk::OutputTarget migrated;
	dialog.fillTarget(migrated);
	check(migrated.platformId == "custom", "dialog migrates a removed legacy preset to Manual RTMP");

	input.platformId = "custom";
	input.serverUrl = "rtmps://ingest.example.test/live";
	input.streamKey = "key";
	dialog.setTarget(input);
	check(dialog.validateForSave(&error), "dialog accepts a complete manual RTMP target");
	input.authCredentialRef = "saved";
	dialog.setTarget(input);
	auto *server = dialog.findChild<QLineEdit *>("dskTargetServer");
	check(server != nullptr, "server editor exists");
	if (server) {
		server->setText("rtmps://other.example.test/live");
		dialog.fillTarget(migrated);
		check(migrated.streamKey.isEmpty() && migrated.authCredentialRef.isEmpty(),
		      "server change drops both hydrated and saved keys");
		check(!dialog.validateForSave(&error), "server change requires a new key");
	}
}

void testTargetEditDialogOAuthJsonExtraction()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dsk::OutputTarget input;
	input.id = "target-google-json";
	input.name = "YouTube JSON";
	input.platformId = "youtube";
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	input.oauthClientId = "placeholder-client-id";
	input.oauthClientSecret =
		R"({"installed":{"client_id":"json-client-id.apps.googleusercontent.com","client_secret":"json-client-secret"}})";
	input.serverUrl = "rtmp://a.rtmp.youtube.com/live2";
	input.streamKey = "stream-key";

	dialog.setTarget(input);
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	check(accepted.oauthClientId == "json-client-id.apps.googleusercontent.com", "dialog extracts Google OAuth client id from JSON");
	check(accepted.oauthClientSecret == "json-client-secret", "dialog extracts Google OAuth client secret from JSON");
}

void testTargetEditDialogClientChangeInvalidatesOldLogin()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dsk::OutputTarget input;
	input.id = "target-google-client-change";
	input.name = "YouTube client change";
	input.platformId = "youtube";
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	input.authAccountName = "old-channel";
	input.oauthClientId = "old-client-id.apps.googleusercontent.com";
	input.oauthClientSecret =
		R"({"installed":{"client_id":"new-client-id.apps.googleusercontent.com","client_secret":"new-client-secret"}})";
	input.oauthRefreshToken = "old-refresh-token";
	input.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/client-change";
	input.serverUrl = "rtmp://a.rtmp.youtube.com/live2";
	input.streamKey = "stream-key";

	dialog.setTarget(input);
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	check(accepted.oauthClientId == "new-client-id.apps.googleusercontent.com", "client change extracts new Google client id");
	check(accepted.authAccountName.isEmpty(), "client change clears the old OAuth account label");
	check(accepted.oauthRefreshToken.isEmpty(), "client change clears the old OAuth refresh token");
	check(accepted.oauthRefreshTokenRef.isEmpty(), "client change clears the old OAuth refresh token reference");
}

void testTargetEditDialogKeepsSavedStreamKeyReference()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	dsk::OutputTarget input;
	input.id = "target-saved-key";
	input.name = "Saved Key Target";
	input.platformId = "twitch";
	input.authMode = dsk::TargetAuthMode::ManualRtmp;
	input.authCredentialRef = "DSK Multistream/stream-key/target-saved-key";
	input.serverUrl = "rtmp://live.twitch.tv/app";
	input.streamKey.clear();

	dialog.setTarget(input);
	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);

	QString error;
	check(accepted.streamKey.isEmpty(), "blank stream key edit keeps key out of dialog target");
	check(accepted.authCredentialRef == input.authCredentialRef, "blank stream key edit preserves saved credential ref");
	check(dsk::validateOutputTargetConfig(accepted, &error), "saved stream key ref remains a valid target");
}

void testTargetEditDialogUsesScrollableForm()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);

	auto *scrollArea = dialog.findChild<QScrollArea *>();
	check(scrollArea != nullptr, "target edit dialog has a scrollable form area");
	check(scrollArea && scrollArea->widgetResizable(), "target edit dialog scroll area resizes its form");
	check(scrollArea && scrollArea->maximumHeight() >= 280, "target edit dialog keeps a usable scroll height");
}

void testRefreshRowsHideBeforeDeferredDelete()
{
	QWidget parent;
	auto *layout = new QVBoxLayout(&parent);
	parent.show();

	QVector<QPointer<QWidget>> retiredRows;
	for (int i = 0; i < 4; ++i) {
		auto *row = new QWidget(&parent);
		row->setObjectName(QStringLiteral("targetRow"));
		row->setMinimumHeight(24);
		layout->addWidget(row);
		retiredRows.push_back(row);
	}
	layout->addStretch(1);
	QCoreApplication::processEvents();
	for (const QPointer<QWidget> &row : retiredRows)
		check(row && row->isVisible(), "stream control rows start visible before a refresh");

	dsk::clearLayoutWidgetsForRefresh(layout, 1);
	check(layout->count() == 1 && layout->itemAt(0)->spacerItem(),
	      "refresh removes retired rows while preserving the trailing layout stretch");
	for (const QPointer<QWidget> &row : retiredRows) {
		check(row, "retired stream control rows remain valid until DeferredDelete runs");
		check(row && row->isHidden(), "retired stream control rows hide before DeferredDelete can run");
	}

	// Stop All can queue several target state changes before Qt processes
	// DeferredDelete. Replacement rows must be the only visible generation.
	QVector<QPointer<QWidget>> replacementRows;
	for (int i = 0; i < 4; ++i) {
		auto *row = new QWidget(&parent);
		row->setObjectName(QStringLiteral("targetRow"));
		row->setMinimumHeight(24);
		layout->insertWidget(layout->count() - 1, row);
		replacementRows.push_back(row);
	}
	QCoreApplication::processEvents();
	int visibleTargetRows = 0;
	for (QWidget *row : parent.findChildren<QWidget *>(QStringLiteral("targetRow"))) {
		if (row->isVisible())
			++visibleTargetRows;
	}
	check(visibleTargetRows == replacementRows.size(),
	      "a refresh burst leaves only the final stream control row generation visible");

	QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	for (const QPointer<QWidget> &row : retiredRows)
		check(row.isNull(), "retired stream control rows are deleted after DeferredDelete");
}

void testOAuthConnectorRejectsUnsupportedMode()
{
	dsk::OAuthConnector connector;
	int finishCount = 0;
	dsk::OAuthConnectionResult result;
	QObject::connect(&connector, &dsk::OAuthConnector::finished, &connector,
			 [&finishCount, &result](const dsk::OAuthConnectionResult &value) {
				 ++finishCount;
				 result = value;
			 });

	check(!connector.begin(dsk::TargetAuthMode::ManualRtmp, QStringLiteral("client"), QString()),
	      "OAuth connector rejects manual RTMP mode");
	check(finishCount == 1, "unsupported OAuth mode finishes exactly once");
	check(!result.errorMessage.isEmpty(), "unsupported OAuth mode returns an explanation");
	check(!connector.isRunning(), "unsupported OAuth mode leaves no running callback server");
}

void testOAuthConnectorAllowsInteractiveVerificationTime()
{
	check(dsk::oauthInteractiveTimeoutMs() >= 15 * 60 * 1000,
	      "OAuth callback listener stays available long enough for an unverified-app consent flow");
}

void testTwitchPublisherOAuthUiAndMigration()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = QStringLiteral("publisher-twitch");
	input.name = QStringLiteral("Twitch");
	input.platformId = QStringLiteral("twitch");
	input.authMode = dsk::TargetAuthMode::TwitchOAuth;
	input.authAccountName = QStringLiteral("legacy-account");
	input.authCredentialRef = QStringLiteral("DSK Multistream/stream-key/publisher-twitch");
	input.oauthClientId = QStringLiteral("legacy-user-client-id");
	input.oauthClientSecret = QStringLiteral("legacy-user-secret");
	input.oauthClientSecretRef = QStringLiteral("DSK Multistream/oauth-client-secret/legacy");
	input.serverUrl = QStringLiteral("rtmp://live.twitch.tv/app");
	input.streamKey = QStringLiteral("saved-stream-key");

	dialog.setTarget(input);
	auto *clientId = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientId"));
	auto *clientSecret = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientSecret"));
	auto *connectButton = dialog.findChild<QPushButton *>(QStringLiteral("dskConnectOAuth"));
	check(clientId && clientId->isHidden(), "Twitch publisher login hides the user Client ID field");
	check(clientSecret && clientSecret->isHidden(), "Twitch publisher login hides the user Client Secret field");
	check(connectButton && connectButton->isEnabled() && connectButton->text() == "Reconnect",
	      "Twitch connected before titles used it asks for one reconnect");
	check(dialog.findChild<QPushButton *>(QStringLiteral("dskDisconnectOAuth")) == nullptr,
	      "Twitch login does not add a second connection button");

	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);
	check(accepted.authMode == dsk::TargetAuthMode::TwitchOAuth, "Twitch publisher login preserves auth mode");
	check(accepted.authAccountName == input.authAccountName, "Twitch publisher login preserves the connected account label");
	check(accepted.oauthClientId.isEmpty(), "Twitch publisher login removes legacy user Client IDs");
	check(accepted.oauthClientSecret.isEmpty(), "Twitch publisher login removes legacy user Client Secrets");
	check(accepted.oauthClientSecretRef.isEmpty(), "Twitch publisher login removes legacy Client Secret references");
	check(accepted.streamKey == input.streamKey, "Twitch publisher login preserves the automatically retrieved stream key");

	auto *connector = dialog.findChild<dsk::OAuthConnector *>();
	check(connector != nullptr, "the destination editor owns the account connector");
	if (!connector)
		return;
	dsk::OAuthConnectionResult login;
	login.authMode = input.authMode;
	login.accountName = "new-account";
	login.streamKey = "new-key";
	login.refreshToken = "new-refresh";
	emit connector->finished(login);
	dialog.fillTarget(accepted);
	check(accepted.oauthRefreshToken == "new-refresh" && accepted.authAccountName == "new-account" &&
	      accepted.oauthClientId.isEmpty() && connectButton->text() == "Disconnect",
	      "reconnecting Twitch saves the connection for titles");

	input.oauthClientId.clear();
	input.oauthClientSecret.clear();
	input.oauthClientSecretRef.clear();
	input.oauthRefreshToken.clear();
	input.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/" + input.id;
	dialog.setTarget(input);
	dialog.fillTarget(accepted);
	check(connectButton->text() == "Disconnect" && accepted.oauthRefreshTokenRef == input.oauthRefreshTokenRef,
	      "editing a connected Twitch destination keeps its title connection");
	login.refreshToken.clear();
	emit connector->finished(login);
	dialog.fillTarget(accepted);
	check(accepted.oauthRefreshTokenRef.isEmpty() && connectButton->text() == "Reconnect",
	      "a Twitch login without a renewable connection never keeps the previous account's");
	dialog.setTarget(input);

	connectButton->click();
	dialog.fillTarget(accepted);
	check(accepted.authAccountName.isEmpty(), "Twitch Disconnect clears the saved account label in the edited target");
	check(accepted.authCredentialRef.isEmpty(), "Twitch Disconnect clears the saved stream key reference in the edited target");
	check(accepted.oauthRefreshTokenRef.isEmpty(), "Twitch Disconnect clears the title connection");
	check(accepted.streamKey.isEmpty(), "Twitch Disconnect clears the stream key in the edited target");
	check(connectButton->text() == "Connect", "Twitch Disconnect returns the same button to Connect");
}

void testYouTubeBundledOAuthUi()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dialog.setNewTargetDefaults(QStringLiteral("bundled-youtube"));

	QComboBox *platform = nullptr;
	for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
		if (combo->findData(QStringLiteral("youtube")) >= 0) {
			platform = combo;
			break;
		}
	}
	check(platform != nullptr, "YouTube bundled OAuth test finds the platform selector");
	if (!platform)
		return;
	platform->setCurrentIndex(platform->findData(QStringLiteral("youtube")));

	QComboBox *authMode = nullptr;
	for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
		if (combo->findData(QStringLiteral("youtube-oauth")) >= 0) {
			authMode = combo;
			break;
		}
	}
	check(authMode != nullptr, "YouTube bundled OAuth test finds the connection selector");
	if (!authMode)
		return;
	authMode->setCurrentIndex(authMode->findData(QStringLiteral("youtube-oauth")));
	auto *broadcastMode = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeBroadcastMode"));
	check(broadcastMode != nullptr, "YouTube target exposes the broadcast mode selector");
	check(broadcastMode && !broadcastMode->isHidden(),
	      "YouTube OAuth shows the broadcast mode selector");
	check(broadcastMode && broadcastMode->currentData() == QStringLiteral("normal"),
	      "YouTube target defaults to normal broadcast mode");
	if (broadcastMode)
		broadcastMode->setCurrentIndex(broadcastMode->findData(QStringLiteral("archive-rotation")));

	auto *customApp = dialog.findChild<QCheckBox *>(QStringLiteral("dskUseCustomOAuthApp"));
	auto *clientId = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientId"));
	auto *clientSecret = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientSecret"));
	if (!dsk::oauthHasBundledClientCredentials(dsk::TargetAuthMode::YouTubeOAuth)) {
#ifdef DSK_PUBLISHER_RELEASE
		check(false, "publisher releases require bundled YouTube OAuth credentials");
		return;
#endif
		check(customApp && customApp->isHidden(),
		      "unbundled builds hide the unavailable publisher-app selector");
		check(clientId && !clientId->isHidden(),
		      "unbundled builds show the custom YouTube Client ID field");
		check(clientSecret && !clientSecret->isHidden(),
		      "unbundled builds show the custom YouTube Client Secret field");
		return;
	}
	check(customApp && !customApp->isHidden() && !customApp->isChecked(),
	      "new YouTube targets default to the bundled OAuth application");
	check(clientId && clientId->isHidden(), "bundled YouTube login hides the Client ID field");
	check(clientSecret && clientSecret->isHidden(), "bundled YouTube login hides the Client Secret field");

	dsk::OutputTarget bundled;
	dialog.fillTarget(bundled);
	check(bundled.authMode == dsk::TargetAuthMode::YouTubeOAuth,
	      "bundled YouTube login preserves the YouTube auth mode");
	check(bundled.youtubeBroadcastMode == dsk::YouTubeBroadcastMode::ArchiveRotation,
	      "target editor preserves archive rotation mode");
	check(bundled.oauthClientId.isEmpty() && bundled.oauthClientSecret.isEmpty() &&
	      bundled.oauthClientSecretRef.isEmpty(),
	      "bundled publisher credentials are never copied into target settings");

	customApp->setChecked(true);
	check(!clientId->isHidden() && !clientSecret->isHidden(),
	      "custom Google OAuth mode reveals both credential fields");
	clientId->setText(QStringLiteral("custom-client.apps.googleusercontent.com"));
	clientSecret->setText(QStringLiteral("custom-secret"));
	dsk::OutputTarget custom;
	dialog.fillTarget(custom);
	check(custom.oauthClientId == "custom-client.apps.googleusercontent.com" &&
	      custom.oauthClientSecret == "custom-secret",
	      "custom Google OAuth mode persists explicitly entered credentials");
}

void testYouTubeOAuthExplainsDataUseWithoutExtraConsentGate()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dialog.setNewTargetDefaults(QStringLiteral("youtube-legal-consent"));

	QComboBox *platform = nullptr;
	for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
		if (!platform && combo->findData(QStringLiteral("youtube")) >= 0)
			platform = combo;
	}
	check(platform != nullptr,
	      "YouTube legal consent test finds the platform selector");
	if (!platform)
		return;

	platform->setCurrentIndex(platform->findData(QStringLiteral("youtube")));

	QComboBox *authMode = nullptr;
	for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
		if (combo->findData(QStringLiteral("youtube-oauth")) >= 0) {
			authMode = combo;
			break;
		}
	}
	check(authMode != nullptr,
	      "YouTube legal consent test finds the login selector after selecting YouTube");
	if (!authMode)
		return;

	authMode->setCurrentIndex(authMode->findData(QStringLiteral("youtube-oauth")));

	auto *links = dialog.findChild<QLabel *>(QStringLiteral("dskYouTubeLegalLinks"));
	auto *connectButton = dialog.findChild<QPushButton *>(QStringLiteral("dskConnectOAuth"));
	check(dialog.findChild<QCheckBox *>(QStringLiteral("dskYouTubeDataConsent")) == nullptr,
	      "YouTube OAuth does not add a redundant consent checkbox before Google's consent screen");
	check(links != nullptr && links->openExternalLinks(),
	      "YouTube OAuth shows externally openable policy links");
	check(links && links->text().contains(QStringLiteral("YouTube Live")),
	      "YouTube OAuth keeps a visible explanation of the Google data it accesses");
	check(links && links->text().contains(QStringLiteral("https://dsk.dasoku.org/privacy")) &&
		      links->text().contains(QStringLiteral("https://www.youtube.com/t/terms")) &&
		      links->text().contains(QStringLiteral("https://policies.google.com/privacy")) &&
		      links->text().contains(QStringLiteral("https://security.google.com/settings/security/permissions")),
	      "YouTube OAuth exposes DSK privacy, YouTube terms, Google privacy, and permission controls");
	check(connectButton && connectButton->isEnabled() && connectButton->text() == "Connect",
	      "disconnected YouTube OAuth exposes one Connect button without a redundant consent gate");
	check(dialog.findChild<QPushButton *>(QStringLiteral("dskDisconnectOAuth")) == nullptr,
	      "YouTube OAuth does not add a second connection button");

	authMode->setCurrentIndex(authMode->findData(QStringLiteral("manual-rtmp")));
	check(links && links->isHidden(),
	      "YouTube-specific policy links stay out of Manual RTMP mode");
}

void testLoginStartPolicy()
{
	using Mode = dsk::TargetAuthMode;
	dsk::PlatformPresetRegistry presets;
	for (int i = 0; i < 4; ++i) {
		dsk::TargetEditDialog dialog(presets);
		dialog.setNewTargetDefaults(dsk::newTargetId());
		auto input = dialog.acceptedTarget();
		const bool youtube = i == 2 || i == 3;
		input.platformId = youtube ? "youtube" : i == 1 ? "kick" : "twitch";
		input.authMode = youtube ? Mode::YouTubeOAuth : i == 1 ? Mode::KickOAuth : Mode::TwitchOAuth;
		input.serverUrl = youtube ? "rtmps://a.rtmps.youtube.com/live2" : i == 1 ? "rtmps://stream.kick.com/1234567890" : "rtmp://live.twitch.tv/app";
		input.authAccountName = "Fixture";
		input.authCredentialRef = "fixture-ref";
		if (youtube)
			input.oauthRefreshTokenRef = "fixture-refresh";
		if (i == 3) {
			input.youtubeDualOutput = true;
			input.youtubeVerticalServer = input.serverUrl;
			input.youtubeVerticalKeyRef = "fixture-vertical";
		}
		// Ordinary destinations.
		input.enabled = false;
		input.startWithAll = false;
		input.autoStartWithObs = i == 0;
		dialog.setTarget(input);
		QString error;
		check(dialog.validateForSave(&error), "connected fixture is valid");
		check(QMetaObject::invokeMethod(&dialog, "disconnectOAuthAccount", Qt::DirectConnection), "disconnect action");
		auto off = dialog.acceptedTarget();
		check(dialog.validateForSave(&error) && !off.enabled && !off.startWithAll && !off.autoStartWithObs &&
		      off.authCredentialRef.isEmpty() && off.streamKey.isEmpty() && off.oauthRefreshTokenRef.isEmpty() &&
		      off.youtubeVerticalKeyRef.isEmpty() && off.youtubeDualOutput == input.youtubeDualOutput,
		      "explicit disconnect saves an inactive destination without keys");
		if (!youtube || input.youtubeDualOutput)
			check(!dsk::validateOutputTargetConfig(off, &error, false), "manual start still requires credentials");
		dsk::OAuthConnectionResult result;
		result.authMode = input.authMode;
		result.accountName = "New fixture";
		result.serverUrl = input.serverUrl;
		if (!youtube)
			result.streamKey = "fixture-key";
		if (youtube) {
			result.refreshToken = "fixture-refresh";
			result.youtubeStreams = {{"first", "QA", input.serverUrl, "different-fixture", {}}};
		}
		check(QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection,
					       Q_ARG(dsk::OAuthConnectionResult, result)), "interactive reconnect");
		const auto connected = dialog.acceptedTarget();
		check(!connected.enabled && !connected.startWithAll && connected.autoStartWithObs == input.autoStartWithObs,
		      "login never opts an excluded destination into automatic starts");
		if (youtube) {
			auto *selector = dialog.findChild<QComboBox *>("dskYouTubeStream");
			check(selector && selector->currentIndex() == 0 && connected.streamKey.isEmpty() &&
			      !dialog.validateForSave(), "reconnect never substitutes the first listed stream");
			if (selector && !input.youtubeDualOutput) {
				selector->setCurrentIndex(1);
				check(dialog.validateForSave(), "explicit selection permits saving after reconnect");
			}
		}
		if (youtube) {
			dialog.setTarget(off);
			auto *allow = dialog.findChild<QCheckBox *>("dskAllowBulk");
			check(allow != nullptr, "automatic start policy is editable");
			if (allow)
				allow->setChecked(true);
			QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, result));
			check(dialog.acceptedTarget().streamKey.isEmpty() && !dialog.validateForSave(),
			      "enabling a reopened destination cannot silently choose the first YouTube key");
		}
		input.enabled = input.startWithAll = input.autoStartWithObs = true;
		dialog.setTarget(input);
		QMetaObject::invokeMethod(&dialog, "disconnectOAuthAccount", Qt::DirectConnection);
		off = dialog.acceptedTarget();
		check(!off.enabled && !off.startWithAll && !off.autoStartWithObs && dialog.validateForSave(&error),
		      "disconnect suppresses all existing automatic start choices");
		QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, result));
		const auto restored = dialog.acceptedTarget();
		check(restored.enabled && restored.startWithAll && restored.autoStartWithObs, "reconnect preserves opt-in too");
		dialog.setTarget(input);
		result.errorMessage = "cancelled";
		QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, result));
		const auto afterFailure = dialog.acceptedTarget();
		check(afterFailure.enabled && afterFailure.startWithAll && afterFailure.autoStartWithObs &&
		      afterFailure.authCredentialRef == input.authCredentialRef, "failed login retains saved connection and flags");
		if (!youtube) {
			dialog.setTarget(off);
			check(!dialog.validateForSave(), "disconnect exception cannot leak to a different edit");
		}
	}
}

void testYouTubeDualOutput()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = QStringLiteral("youtube-dual-fixture");
	input.name = QStringLiteral("YouTube fixture");
	input.platformId = QStringLiteral("youtube");
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	dialog.setTarget(input);

	auto *direction = dialog.findChild<QComboBox *>(QStringLiteral("dskOutputDirection"));
	auto *primary = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeStream"));
	auto *vertical = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeVerticalStream"));
	check(direction && primary && vertical, "YouTube editor exposes direction and both stream selectors");
	if (!direction || !primary || !vertical)
		return;
	dsk::OAuthConnectionResult result;
	result.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	result.accountName = QStringLiteral("Fixture channel");
	result.refreshToken = QStringLiteral("fixture-token");
	result.youtubeStreams = {
		{QStringLiteral("first"), QStringLiteral("QA Horizontal"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		 QStringLiteral("fixture-h"), QString()},
		{QStringLiteral("second"), QStringLiteral("QA Vertical"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		 QStringLiteral("fixture-v"), QString()}
	};
	check(QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection,
					Q_ARG(dsk::OAuthConnectionResult, result)), "simulates one completed YouTube login");
	check(direction->findData(QStringLiteral("dsk-horizontal-canvas")) >= 0 &&
	      direction->findData(QStringLiteral("dsk-vertical")) >= 0 &&
	      direction->findData(QStringLiteral("youtube-dual")) >= 0, "YouTube exposes all three output modes");
	direction->setCurrentIndex(direction->findData(QStringLiteral("youtube-dual")));
	check(primary->count() == 3 && vertical->count() == 3, "one login populates both key selectors");
	primary->setCurrentIndex(1);
	vertical->setCurrentIndex(1);
	QString error;
	check(!dialog.validateForSave(&error), "dialog rejects using the same key twice");
	vertical->setCurrentIndex(2);
	dsk::OutputTarget dual;
	dialog.fillTarget(dual);
	check(dialog.validateForSave(&error) && dual.youtubeDualOutput &&
	      dual.encoderGroup == dsk::EncoderGroup::DskHorizontal && dual.useSharedEncoder &&
	      dual.streamKey == QStringLiteral("fixture-h") && dual.youtubeVerticalKey == QStringLiteral("fixture-v"),
	      "new dual output defaults to the shared OBS Main route with both selected keys");
	dialog.setTarget(dual);
	check(direction->currentData().toString() == QStringLiteral("youtube-dual") && dialog.validateForSave(&error),
	      "editing a previously saved dual destination keeps its setup");
	auto *horizontalSource = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeDualHorizontalSource"));
	check(horizontalSource && !horizontalSource->isHidden(), "dual output exposes the horizontal video source");
	if (horizontalSource) {
		auto *form = dialog.findChild<QFormLayout *>(QStringLiteral("dskTargetBasicForm"));
		int directionRow = -1, sourceRow = -1, primaryRow = -1, verticalRow = -1;
		QFormLayout::ItemRole role;
		if (form) {
			form->getWidgetPosition(direction, &directionRow, &role);
			form->getWidgetPosition(horizontalSource, &sourceRow, &role);
			form->getWidgetPosition(primary, &primaryRow, &role);
			form->getWidgetPosition(vertical, &verticalRow, &role);
		}
		check(directionRow >= 0 && directionRow + 1 == sourceRow && sourceRow < primaryRow && primaryRow < verticalRow,
		      "dual output shows its direction and source before the stream keys");
		check(horizontalSource->currentData().toString() == QStringLiteral("dsk-horizontal"),
		      "saved OBS Main route is retained when reopening the dual destination");
		horizontalSource->setCurrentIndex(horizontalSource->findData(QStringLiteral("dsk-horizontal-canvas")));
		const auto separate = dialog.acceptedTarget();
		check(separate.youtubeDualOutput && separate.encoderGroup == dsk::EncoderGroup::DskHorizontalCanvas &&
		      dialog.validateForSave(&error), "dedicated DSK Horizontal remains selectable");
		dialog.setTarget(separate);
		check(horizontalSource->currentData().toString() == QStringLiteral("dsk-horizontal-canvas") &&
		      dialog.validateForSave(&error), "a saved dedicated canvas continues to use the chosen layout");
	}
	direction->setCurrentIndex(direction->findData(QStringLiteral("dsk-vertical")));
	check(!horizontalSource || horizontalSource->isHidden(), "single-output modes hide the dual horizontal source");
	dsk::OutputTarget single;
	dialog.fillTarget(single);
	check(!single.youtubeDualOutput && single.encoderGroup == dsk::EncoderGroup::DskVertical &&
	      single.youtubeVerticalKey == QStringLiteral("fixture-v") && dsk::usesSavedYouTubeVerticalOutput(single),
	      "switching to vertical-only selects the stored vertical stream");
	direction->setCurrentIndex(direction->findData(QStringLiteral("dsk-horizontal-canvas")));
	dsk::OutputTarget horizontalOnly;
	dialog.fillTarget(horizontalOnly);
	check(dsk::usesSavedYouTubeHorizontalOutput(horizontalOnly) &&
	      horizontalOnly.streamKey == QStringLiteral("fixture-h"),
	      "switching a paired target to horizontal-only keeps the saved horizontal stream for Studio preview");
}

void testSavedYouTubeStreamRefresh()
{
	dsk::PlatformPresetRegistry platforms;
	QJsonArray streamPage;
	int tokenRequests = 0;
	dsk::TargetEditDialog dialog(platforms, nullptr,
		[&](dsk::HttpRequest request, dsk::HttpClient::Completion respond) {
			const bool token = request.url.host() == QStringLiteral("oauth2.googleapis.com");
			if (token)
				++tokenRequests;
			const QJsonObject body = token
				? QJsonObject{{QStringLiteral("access_token"), QStringLiteral("fixture-token")}}
				: QJsonObject{{QStringLiteral("items"), streamPage}};
			respond({200, QJsonDocument(body).toJson(), {}});
		});
	dsk::OutputTarget input;
	input.id = QStringLiteral("saved-youtube");
	input.name = QStringLiteral("Saved YouTube");
	input.platformId = QStringLiteral("youtube");
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	input.authAccountName = QStringLiteral("Saved account");
	input.oauthRefreshToken = QStringLiteral("saved-grant");
	input.oauthClientId = QStringLiteral("fixture-client");
	input.oauthClientSecret = QStringLiteral("fixture-secret");
	input.encoderGroup = dsk::EncoderGroup::DskHorizontalCanvas;
	input.youtubeDualOutput = true;
	input.serverUrl = QStringLiteral("rtmps://a.rtmps.youtube.com:443/live2");
	input.youtubeVerticalServer = input.serverUrl;
	input.streamKey = QStringLiteral("saved-horizontal");
	input.youtubeVerticalKey = QStringLiteral("saved-vertical");
	dialog.setTarget(input);

	auto *primary = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeStream"));
	auto *vertical = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeVerticalStream"));
	auto *refresh = dialog.findChild<QPushButton *>(QStringLiteral("dskRefreshYouTubeStreams"));
	check(primary && vertical && refresh && !refresh->isHidden(), "saved YouTube destination exposes list refresh");
	if (!primary || !vertical || !refresh)
		return;

	dsk::OAuthConnectionResult result;
	result.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	result.youtubeStreamRefresh = true;
	result.accountName = QStringLiteral("Do not overwrite saved account");
	result.serverUrl = QStringLiteral("rtmp://a.rtmp.youtube.com/live2");
	result.youtubeStreams = {
		{QStringLiteral("first"), QStringLiteral("Saved horizontal"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		 input.streamKey, QString()},
		{QStringLiteral("second"), QStringLiteral("Saved vertical"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		 input.youtubeVerticalKey, QString()},
		{QStringLiteral("third"), QStringLiteral("New vertical"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		 QStringLiteral("next-vertical"), QString()}
	};
	for (const auto &option : result.youtubeStreams) {
		const QJsonObject ingestion{{QStringLiteral("streamName"), option.streamKey},
					    {QStringLiteral("rtmpsIngestionAddress"), option.serverUrl}};
		streamPage.append(QJsonObject{{QStringLiteral("id"), option.id},
					      {QStringLiteral("snippet"), QJsonObject{{QStringLiteral("title"), option.title}}},
					      {QStringLiteral("cdn"), QJsonObject{
						      {QStringLiteral("ingestionType"), QStringLiteral("rtmp")},
						      {QStringLiteral("ingestionInfo"), ingestion}}}});
	}
	dialog.show();
	QCoreApplication::processEvents();
	QApplication::setActiveWindow(&dialog);
	check(tokenRequests == 1 && primary->count() == 4 && vertical->count() == 4,
	      "opening the editor silently refreshes both stream key selectors");
	check(!primary->view()->isVisible() && !vertical->view()->isVisible(),
	      "automatic refresh does not open a selector");
	refresh->click();
	if (!primary->view()->isVisible()) {
		QEventLoop popupAnimation;
		QTimer::singleShot(400, &popupAnimation, &QEventLoop::quit);
		popupAnimation.exec();
	}
	check(tokenRequests == 2 && primary->view()->isVisible() && !vertical->view()->isVisible(),
	      "refresh opens the horizontal selector when both saved keys are available");
	primary->hidePopup();
	dialog.hide();
	const auto unchanged = dialog.acceptedTarget();
	check(unchanged.serverUrl == input.serverUrl && unchanged.youtubeVerticalServer == input.youtubeVerticalServer &&
	      unchanged.authAccountName == input.authAccountName && unchanged.oauthRefreshToken == input.oauthRefreshToken &&
	      unchanged.streamKey == input.streamKey && unchanged.youtubeVerticalKey == input.youtubeVerticalKey,
	      "a read-only stream refresh preserves the saved destination and authorization");
	vertical->setCurrentIndex(3);
	check(dialog.acceptedTarget().youtubeVerticalKey == QStringLiteral("next-vertical"),
	      "an explicit selection can replace the saved vertical key");

	const auto successfulRefresh = result;
	result.youtubeStreams.clear();
	result.errorMessage = QStringLiteral("Saved authorization rejected");
	result.youtubeLoginRequired = true;
	QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection,
				  Q_ARG(dsk::OAuthConnectionResult, result));
	check(primary->count() == 4 && vertical->count() == 4 &&
	      dialog.acceptedTarget().oauthRefreshToken == input.oauthRefreshToken &&
	      dialog.acceptedTarget().youtubeVerticalKey == QStringLiteral("next-vertical"),
	      "failed list refresh preserves the options, connection and unsaved changes");

	auto partial = successfulRefresh;
	partial.youtubeStreams.removeLast();
	partial.youtubeStreamLookupWarning = QStringLiteral("Page two failed");
	QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection,
				  Q_ARG(dsk::OAuthConnectionResult, partial));
	check(vertical->count() == 4 && vertical->currentIndex() == 3 &&
	      dialog.acceptedTarget().youtubeVerticalKey == QStringLiteral("next-vertical"),
	      "a partial page cannot replace an unsaved vertical choice with the original key");
	auto refreshed = successfulRefresh;
	refreshed.youtubeStreams.swapItemsAt(1, 2);
	const auto refreshList = [&]() {
		QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection,
					  Q_ARG(dsk::OAuthConnectionResult, refreshed));
	};
	refreshList();
	check(vertical->currentIndex() == 2 && dialog.acceptedTarget().youtubeVerticalKey == QStringLiteral("next-vertical"),
	      "a reordered list retains the unsaved selection by key");
	for (int state = 0; state < 3; ++state) {
		auto saved = input;
		if (state == 1) {
			saved.youtubeVerticalKey.clear();
			saved.youtubeVerticalKeyRef = QStringLiteral("unowned-vertical-fixture");
		} else if (state == 2) {
			saved.youtubeVerticalServer.clear();
			saved.youtubeVerticalKey.clear();
		}
		dialog.setTarget(saved);
		refreshList();
		vertical->setCurrentIndex(2);
		const auto replacement = dialog.acceptedTarget();
		check(replacement.youtubeVerticalServer == refreshed.youtubeStreams[1].serverUrl &&
		      replacement.youtubeVerticalKey == QStringLiteral("next-vertical") && replacement.youtubeVerticalKeyRef.isEmpty(),
		      "a replacement never carries a previous key reference");
		refreshList();
		const auto first = vertical->itemText(0);
		vertical->setCurrentIndex(0);
		const auto restored = dialog.acceptedTarget();
		check(restored.youtubeVerticalKey == saved.youtubeVerticalKey &&
		      restored.youtubeVerticalKeyRef == saved.youtubeVerticalKeyRef &&
		      restored.youtubeVerticalServer == saved.youtubeVerticalServer && dialog.validateForSave() == (state != 2) &&
		      first.contains(state == 2 ? QStringLiteral("Select the vertical") : QStringLiteral("Keep saved")),
		      "returning to the first entry restores exactly the saved stream or the empty prompt");
		vertical->setCurrentIndex(2);
		refreshed.youtubeStreams.removeAt(1);
		refreshList();
		const auto missing = dialog.acceptedTarget();
		check(vertical->currentIndex() == 0 && missing.youtubeVerticalKey == saved.youtubeVerticalKey &&
		      missing.youtubeVerticalKeyRef == saved.youtubeVerticalKeyRef && missing.youtubeVerticalServer == saved.youtubeVerticalServer,
		      "a missing selection after refresh cannot stay active behind the saved entry");
		check(!dialog.validateForSave(), "a disappeared unsaved choice needs explicit reselection, even when a saved vertical exists");
		refreshList();
		check(!dialog.validateForSave(), "a repeated refresh cannot silently confirm the saved vertical stream");
		vertical->setCurrentIndex(1);
		vertical->setCurrentIndex(0);
		check(dialog.validateForSave() == (state != 2), "explicitly choosing the saved vertical entry releases the selection hold");
		refreshed.youtubeStreams.insert(1, successfulRefresh.youtubeStreams[2]);
	}

	input.oauthRefreshToken.clear();
	input.oauthRefreshTokenRef = QStringLiteral("unowned-fixture-reference");
	dialog.setTarget(input);
	dialog.show();
	auto *status = dialog.findChild<QLabel *>(QStringLiteral("dskTargetAuthStatus"));
	check(status && tokenRequests == 2 && status->text().contains(QStringLiteral("could not be fully loaded")),
	      "opening the editor attempts a silent refresh and rejects an unowned reference without contacting Google");
}

struct YouTubeReservationFixture {
	const QString eventId = QStringLiteral("newTest0001");
	const QString streamId = QStringLiteral("reusable-horizontal");
	const QString fixtureKey = QStringLiteral("fixture-stream-key");
	const QString schedule = QDateTime::currentDateTimeUtc().addSecs(1800).toString(QStringLiteral("yyyy-MM-dd'T'HH:mm':00Z'"));
	const QJsonObject previous{
		{QStringLiteral("id"), QStringLiteral("oldTest0001")},
		{QStringLiteral("snippet"), QJsonObject{
			{QStringLiteral("title"), QStringLiteral("Previous fixture")},
			{QStringLiteral("actualEndTime"), QStringLiteral("2026-12-09T16:00:00Z")}}},
		{QStringLiteral("status"), QJsonObject{{QStringLiteral("lifeCycleStatus"), QStringLiteral("complete")},
						     {QStringLiteral("privacyStatus"), QStringLiteral("private")}}},
		{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("boundStreamId"), streamId},
							     {QStringLiteral("enableAutoStart"), true},
							     {QStringLiteral("enableAutoStop"), false}}},
	};
	const QJsonObject stream{
		{QStringLiteral("id"), streamId},
		{QStringLiteral("snippet"), QJsonObject{{QStringLiteral("title"), QStringLiteral("Fixture horizontal")}}},
		{QStringLiteral("status"), QJsonObject{{QStringLiteral("streamStatus"), QStringLiteral("ready")}}},
		{QStringLiteral("cdn"), QJsonObject{
			{QStringLiteral("ingestionType"), QStringLiteral("rtmp")},
			{QStringLiteral("ingestionInfo"), QJsonObject{
				{QStringLiteral("streamName"), fixtureKey},
				{QStringLiteral("rtmpsIngestionAddress"), QStringLiteral("rtmps://a.rtmps.youtube.com/live2")}}}}},
		{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("isReusable"), true}}},
	};
	const QJsonObject savedStatus{{QStringLiteral("privacyStatus"), QStringLiteral("private")}};

	static QJsonObject list(const QJsonObject &item)
	{
		return QJsonObject{{QStringLiteral("items"), QJsonArray{item}}};
	}

	QJsonObject targetResponse(bool autoStart, bool bind) const
	{
		QJsonObject details{{QStringLiteral("enableAutoStart"), autoStart}};
		if (bind)
			details.insert(QStringLiteral("boundStreamId"), streamId);
		return QJsonObject{{QStringLiteral("id"), eventId},
				   {QStringLiteral("status"), savedStatus},
				   {QStringLiteral("contentDetails"), details}};
	}

	dsk::OutputTarget destination() const
	{
		dsk::OutputTarget target;
		target.platformId = QStringLiteral("youtube");
		target.authMode = dsk::TargetAuthMode::YouTubeOAuth;
		target.oauthClientId = QStringLiteral("fixture-client");
		target.oauthClientSecret = QStringLiteral("fixture-secret");
		target.oauthRefreshToken = QStringLiteral("fixture-refresh");
		target.id = QStringLiteral("reservation-fixture");
		target.streamKey = fixtureKey;
		target.serverUrl = QStringLiteral("rtmps://a.rtmps.youtube.com/live2");
		target.youtubeVerticalServer = target.serverUrl;
		return target;
	}

	void testRequestFlow() const;
	void testManualStart() const;
	void testStartChecks() const;
	void testRecoveryOwnership() const;
	void testEditorLock() const;
};

void YouTubeReservationFixture::testRequestFlow() const
{
	using namespace dsk;
	for (const auto expected : {YouTubeTemplateOutcome::Created, YouTubeTemplateOutcome::StreamUnavailable,
				    YouTubeTemplateOutcome::CreateUnconfirmed, YouTubeTemplateOutcome::BindingUnconfirmed,
				    YouTubeTemplateOutcome::KeyConflict, YouTubeTemplateOutcome::AutoStartUnconfirmed,
				    YouTubeTemplateOutcome::ExistingReservation, YouTubeTemplateOutcome::InvalidSchedule,
				    YouTubeTemplateOutcome::LoginRequired, YouTubeTemplateOutcome::PermissionDenied,
				    YouTubeTemplateOutcome::ReservationLimit, YouTubeTemplateOutcome::RateLimited}) {
		QTemporaryDir state;
		check(state.isValid(), "reservation state has an isolated directory");
		if (!state.isValid())
			return;
		QStringList writes;
		QString outcomeId;
		bool inspected = false;
		bool finished = false;
		int idleChecks = 0;
		int upcomingChecks = 0;
		enum class Matches { None, OtherKey, TwoUnbound, Rebound, Mixed, WrongTitle, WrongTitleAndUnbound, Drift, Public, Unique };
		auto recoveryCandidates = Matches::None;
		int exactReservationLookups = 0;
		QString expectedKnownId = eventId;
		bool duplicateReply = false;
		bool abandonBind = false;
		const auto sender = [&](HttpRequest request, HttpClient::Completion reply) {
			const QUrlQuery query(request.url);
			const QString path = request.url.path();
			QJsonObject result;
			int status = 200;
			if (request.method == "POST" && request.url.host() == QStringLiteral("oauth2.googleapis.com")) {
				result.insert(QStringLiteral("access_token"), QStringLiteral("fixture-access"));
			} else if (request.method == "GET" && path.endsWith(QStringLiteral("/liveStreams"))) {
				auto current = stream;
				if (query.hasQueryItem(QStringLiteral("id"))) {
					++idleChecks;
					check(query.queryItemValue(QStringLiteral("id")) == streamId,
					      "only the selected horizontal stream is checked for active ingest");
					if (expected == YouTubeTemplateOutcome::StreamUnavailable)
						current.insert(QStringLiteral("status"), QJsonObject{
							{QStringLiteral("streamStatus"), QStringLiteral("active")}});
				}
				result = list(current);
			} else if (request.method == "GET" && path.endsWith(QStringLiteral("/liveBroadcasts"))) {
				const auto filter = query.queryItemValue(QStringLiteral("broadcastStatus"));
				if (query.hasQueryItem(QStringLiteral("id")) &&
				    query.queryItemValue(QStringLiteral("part")).contains(QStringLiteral("contentDetails")) &&
				    !query.queryItemValue(QStringLiteral("part")).contains(QStringLiteral("snippet"))) {
					check(query.queryItemValue(QStringLiteral("id")) == eventId && idleChecks == 2 &&
					      writes == QStringList{QStringLiteral("create"), QStringLiteral("bind")},
					      "the bound event is checked directly before enabling auto-start");
					result = list(targetResponse(false, true));
				} else if (query.hasQueryItem(QStringLiteral("id"))) {
					++exactReservationLookups;
					check(query.queryItemValue(QStringLiteral("id")) == expectedKnownId,
					      "reopening checks only the recovered video ID, independent of its lifecycle status");
					check(query.queryItemValue(QStringLiteral("part")).contains(QStringLiteral("status")) &&
					      query.queryItemValue(QStringLiteral("part")).contains(QStringLiteral("contentDetails")),
					      "known-ID recovery rechecks visibility, stream and Auto-start");
					auto known = targetResponse(expected == YouTubeTemplateOutcome::Created, !abandonBind);
					known.insert(QStringLiteral("id"), expectedKnownId);
					result = list(known);
				} else if (filter == QStringLiteral("active")) {
					result["items"] = QJsonArray{};
				} else if (filter == QStringLiteral("completed")) {
					result = list(previous);
				} else {
					check(filter == QStringLiteral("upcoming"), "preflight and recovery read the upcoming reservations");
					++upcomingChecks;
					result.insert(QStringLiteral("items"), QJsonArray{});
					const bool conflict = expected == YouTubeTemplateOutcome::KeyConflict ||
						(expected == YouTubeTemplateOutcome::AutoStartUnconfirmed && upcomingChecks >= 2);
					const bool existing = expected == YouTubeTemplateOutcome::ExistingReservation;
					if (conflict && !query.hasQueryItem(QStringLiteral("pageToken")))
						result.insert(QStringLiteral("nextPageToken"), QStringLiteral("conflict-page"));
					else if (conflict || existing) {
						auto reservation = targetResponse(conflict, conflict);
						reservation.insert(QStringLiteral("id"), QStringLiteral("oldTest0002"));
						reservation.insert(QStringLiteral("snippet"), QJsonObject{
							{QStringLiteral("scheduledStartTime"), conflict ? QDateTime::currentDateTimeUtc().addDays(1).toString(Qt::ISODate) : schedule},
							{QStringLiteral("title"), QStringLiteral("Previous fixture")}});
						result = list(reservation);
					} else if (recoveryCandidates != Matches::None) {
						const auto candidate = [&](const QString &id, const QString &key, bool wrongTitle = false) {
							return QJsonObject{{QStringLiteral("id"), id},
								{QStringLiteral("snippet"), QJsonObject{
									{QStringLiteral("scheduledStartTime"), QDateTime::fromString(schedule, Qt::ISODate).addSecs(recoveryCandidates == Matches::Drift ? 7 : 0).toString(Qt::ISODate)},
									{QStringLiteral("title"), wrongTitle ? QStringLiteral("Another show") : QStringLiteral("Previous fixture")}}},
								{QStringLiteral("status"), recoveryCandidates == Matches::Public
									? QJsonObject{{QStringLiteral("privacyStatus"), QStringLiteral("public")}} : savedStatus},
								{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("boundStreamId"), key},
													    {QStringLiteral("enableAutoStart"), false}}}};
						};
						QJsonArray candidates{candidate(QStringLiteral("oldTest0002"), QStringLiteral("another-key"))};
						if (recoveryCandidates == Matches::TwoUnbound || recoveryCandidates == Matches::Mixed ||
						    recoveryCandidates == Matches::WrongTitleAndUnbound || recoveryCandidates == Matches::Drift)
							candidates.append(candidate(QStringLiteral("oldTest0003"), {}));
						if (recoveryCandidates == Matches::Rebound)
							candidates.append(candidate(QStringLiteral("oldTest0003"), streamId));
						if (recoveryCandidates == Matches::TwoUnbound || recoveryCandidates == Matches::Rebound)
							candidates.append(candidate(QStringLiteral("oldTest0004"), {}));
						if (recoveryCandidates == Matches::Mixed || recoveryCandidates == Matches::Public ||
						    recoveryCandidates == Matches::Unique)
							candidates.append(candidate(QStringLiteral("oldTest0005"), streamId));
						if (recoveryCandidates == Matches::WrongTitle || recoveryCandidates == Matches::WrongTitleAndUnbound)
							candidates.append(candidate(QStringLiteral("oldTest0006"), streamId, true));
						result.insert(QStringLiteral("items"), candidates);
					}
				}
			} else if (request.method == "POST" && path.endsWith(QStringLiteral("/liveBroadcasts"))) {
				writes.push_back(QStringLiteral("create"));
				const auto payload = QJsonDocument::fromJson(request.body).object();
				const auto details = payload.value(QStringLiteral("contentDetails")).toObject();
				check(payload.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("scheduledStartTime")) == schedule &&
				      payload.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")) == QStringLiteral("private") &&
				      !details.value(QStringLiteral("enableAutoStart")).toBool(true) &&
				      !details.value(QStringLiteral("enableAutoStop")).toBool(true),
				      "the first write creates the confirmed private reservation with Auto-start disabled");
				QString error;
				if (expected == YouTubeTemplateOutcome::CreateUnconfirmed) {
					status = duplicateReply ? 409 : 503;
				} else if (expected == YouTubeTemplateOutcome::InvalidSchedule) {
					status = 400;
					error = QStringLiteral("invalidScheduledStartTime");
				} else if (expected == YouTubeTemplateOutcome::LoginRequired) {
					status = 401;
				} else if (expected == YouTubeTemplateOutcome::PermissionDenied) {
					status = 403;
					error = QStringLiteral("livePermissionBlocked");
				} else if (expected == YouTubeTemplateOutcome::ReservationLimit) {
					status = 403;
					error = QStringLiteral("userBroadcastsExceedLimit");
				} else if (expected == YouTubeTemplateOutcome::RateLimited) {
					status = 403;
					error = QStringLiteral("quotaExceeded");
				} else {
					result = targetResponse(false, false);
				}
				if (!error.isEmpty())
					result.insert(QStringLiteral("error"), QJsonObject{{QStringLiteral("errors"),
						QJsonArray{QJsonObject{{QStringLiteral("reason"), error}}}}});
			} else if (request.method == "POST" && path.endsWith(QStringLiteral("/bind"))) {
				writes.push_back(QStringLiteral("bind"));
				check(query.queryItemValue(QStringLiteral("id")) == eventId &&
				      query.queryItemValue(QStringLiteral("streamId")) == streamId,
				      "only the newly created reservation is bound to the selected stream");
				if (abandonBind)
					return;
				if (expected == YouTubeTemplateOutcome::BindingUnconfirmed)
					status = 503;
				else
					result = targetResponse(false, true);
			} else if (request.method == "PUT" && path.endsWith(QStringLiteral("/liveBroadcasts"))) {
				writes.push_back(QStringLiteral("enable"));
				const auto payload = QJsonDocument::fromJson(request.body).object();
				check(idleChecks == 2 && payload.value(QStringLiteral("id")) == eventId &&
				      payload.value(QStringLiteral("contentDetails")).toObject().value(QStringLiteral("enableAutoStart")).toBool(),
				      "Auto-start is restored after a verified binding and a fresh idle check");
				result = targetResponse(true, true);
			} else {
				check(false, "template workflow must never call a broadcast transition or delete endpoint");
				status = 400;
			}
			reply(HttpResponse{status, QJsonDocument(result).toJson(QJsonDocument::Compact), {}});
		};
		auto connector = std::make_unique<OAuthConnector>(nullptr, sender, state.path());
		QObject::connect(connector.get(), &OAuthConnector::youtubeTemplateReady, connector.get(), [&](const YouTubeTemplatePreview &preview) {
			inspected = preview.title == QStringLiteral("Previous fixture") && preview.autoStart && !preview.autoStop;
		});
		QObject::connect(connector.get(), &OAuthConnector::youtubeTemplateFinished, connector.get(),
				 [&](YouTubeTemplateOutcome outcome, const QString &id) {
			check(outcome == expected, "template reports the correct success or failure outcome");
			outcomeId = id;
			finished = true;
		});
		const auto target = destination();
		check(connector->prepareYouTubeTemplate(target) && inspected && !finished && writes.isEmpty(),
		      "loading the reusable settings does not create or bind a reservation");
		if (expected == YouTubeTemplateOutcome::Created) {
			OAuthConnector concurrent(nullptr, sender, state.path());
			YouTubeTemplateOutcome blocked = YouTubeTemplateOutcome::LookupFailed;
			QObject::connect(&concurrent, &OAuthConnector::youtubeTemplateFinished, &concurrent,
					 [&](YouTubeTemplateOutcome outcome) { blocked = outcome; });
			concurrent.prepareYouTubeTemplate(target);
			check(blocked == YouTubeTemplateOutcome::ReservationBusy && writes.isEmpty(),
			      "a concurrent window cannot bypass the reservation lock before the user confirms");
		}
		connector->createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate).addMSecs(43765));
		check(finished, "the confirmed template operation finishes");
		if (expected == YouTubeTemplateOutcome::Created)
			check(outcomeId == eventId && writes == QStringList{QStringLiteral("create"), QStringLiteral("bind"), QStringLiteral("enable")},
			      "successful template creates one reservation and enables Auto-start only after binding");
		if (expected == YouTubeTemplateOutcome::StreamUnavailable)
			check(writes.isEmpty(), "active input blocks broadcast creation");
		if (expected == YouTubeTemplateOutcome::CreateUnconfirmed)
			check(outcomeId.isEmpty() && writes == QStringList{QStringLiteral("create")},
			      "an ambiguous insert is not retried and no binding is attempted");
		if (expected == YouTubeTemplateOutcome::BindingUnconfirmed || expected == YouTubeTemplateOutcome::AutoStartUnconfirmed)
			check(outcomeId == eventId && writes == QStringList{QStringLiteral("create"), QStringLiteral("bind")},
			      "a failed binding or late key conflict returns the new reservation without enabling Auto-start");
		if (expected == YouTubeTemplateOutcome::KeyConflict || expected == YouTubeTemplateOutcome::ExistingReservation)
			check(outcomeId == QStringLiteral("oldTest0002") && writes.isEmpty(),
			      "an existing reservation is opened without creating or modifying another broadcast");
		if (expected == YouTubeTemplateOutcome::BindingUnconfirmed ||
		    expected == YouTubeTemplateOutcome::AutoStartUnconfirmed ||
		    expected == YouTubeTemplateOutcome::Created) {
			connector.reset();
			OAuthConnector reopened(nullptr, sender, state.path());
			YouTubeTemplateOutcome recovery = YouTubeTemplateOutcome::LookupFailed;
			QObject::connect(&reopened, &OAuthConnector::youtubeTemplateFinished, &reopened,
					 [&](YouTubeTemplateOutcome outcome, const QString &id) {
				recovery = outcome;
				outcomeId = id;
			});
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::RecoveredReservation && outcomeId == eventId &&
			      exactReservationLookups == 1 && writes.size() == (expected == YouTubeTemplateOutcome::Created ? 3 : 2),
			      "a created video remains recoverable by exact ID until the user sees its result");
			reopened.acknowledgeYouTubeReservation(eventId);
			check(recovery == YouTubeTemplateOutcome::PendingCleared && writes.size() == (expected == YouTubeTemplateOutcome::Created ? 3 : 2),
			      "acknowledging a recovered reservation clears only local state");
			if (expected == YouTubeTemplateOutcome::BindingUnconfirmed) {
				abandonBind = true;
				{
					OAuthConnector interrupted(nullptr, sender, state.path());
					interrupted.prepareYouTubeTemplate(target);
					interrupted.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate));
					check(interrupted.isCreatingYouTubeTemplate() && writes.size() == 4,
					      "shutdown can interrupt the bind after the successful insert response");
				}
				reopened.prepareYouTubeTemplate(target);
				check(recovery == YouTubeTemplateOutcome::RecoveredReservation && outcomeId == eventId &&
				      exactReservationLookups == 2 && writes.size() == 4,
				      "restart can recover the exact video ID after an interrupted bind");
				reopened.acknowledgeYouTubeReservation(eventId);
			}
		}
		if (expected == YouTubeTemplateOutcome::CreateUnconfirmed) {
			{
				YouTubeStartReservation start;
				check(start.open(state.path(), target.id) && start.pending() && !start.matches(targetResponse(false, true)),
				      "an insert with a lost reply blocks preflight even when another event is ready");
			}
			connector.reset();
			OAuthConnector reopened(nullptr, sender, state.path());
			YouTubeTemplateOutcome recovery = YouTubeTemplateOutcome::LookupFailed;
			QObject::connect(&reopened, &OAuthConnector::youtubeTemplateFinished, &reopened,
					 [&](YouTubeTemplateOutcome outcome, const QString &id) {
				recovery = outcome;
				outcomeId = id;
			});
			recoveryCandidates = Matches::OtherKey;
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::PendingNotFound && writes.size() == 1,
			      "a reservation on a different key cannot clear the pending write");
			recoveryCandidates = Matches::TwoUnbound;
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Missing);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() && writes.size() == 1,
			      "two unbound matches require Studio confirmation");
			recoveryCandidates = Matches::Rebound;
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Ambiguous);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() &&
			      reopened.youtubeReservationCandidates().size() == 2 && writes.size() == 1,
			      "the same IDs and titles with a changed binding invalidate a previous Studio review");
			for (const auto matches : {Matches::WrongTitleAndUnbound, Matches::WrongTitle, Matches::Mixed}) {
				recoveryCandidates = matches;
				reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Ambiguous);
				check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() && writes.size() == 1 &&
				      reopened.youtubeReservationCandidates().size() == (matches == Matches::WrongTitle ? 1 : 2) &&
				      exactReservationLookups == 0,
				      "a conflicting title or changed set of candidates requires a new review without persisting an ID");
			}
			recoveryCandidates = Matches::Public;
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() &&
			      exactReservationLookups == 0 && writes.size() == 1,
			      "a public lookalike does not become the recovered ID for a private reservation");
			recoveryCandidates = Matches::Drift;
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() &&
			      exactReservationLookups == 0 && writes.size() == 1,
			      "an unbound same-title event seven seconds later is never recorded as the expected ID");
			recoveryCandidates = Matches::Unique;
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Ambiguous);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && outcomeId.isEmpty() &&
			      exactReservationLookups == 0, "a newly appearing single candidate requires renewed review");
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::RecoveredReservation && outcomeId == QStringLiteral("oldTest0005") &&
			      writes.size() == 1, "a unique match on exact time, title and stream recovers the original reservation");
			expectedKnownId = QStringLiteral("oldTest0005");
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::RecoveredReservation && outcomeId == expectedKnownId &&
			      exactReservationLookups == 1, "the recovered video is kept until the user acknowledges it");
			reopened.acknowledgeYouTubeReservation(expectedKnownId);
			check(recovery == YouTubeTemplateOutcome::PendingCleared && writes.size() == 1,
			      "confirming the existing video clears the record without another insert");
			recoveryCandidates = Matches::None;
			duplicateReply = true;
			reopened.prepareYouTubeTemplate(target);
			reopened.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate));
			check(recovery == YouTubeTemplateOutcome::CreateUnconfirmed && writes.size() == 2,
			      "a YouTube duplicate response enters reconciliation instead of suggesting a schedule change");
			reopened.prepareYouTubeTemplate(target);
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Missing);
			check(recovery == YouTubeTemplateOutcome::PendingCleared && writes.size() == 2,
			      "confirming an empty Studio slot clears local state without submitting a new reservation");
			reopened.prepareYouTubeTemplate(target);
			reopened.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate));
			recoveryCandidates = Matches::TwoUnbound;
			reopened.prepareYouTubeTemplate(target);
			check(recovery == YouTubeTemplateOutcome::PendingAmbiguous && writes.size() == 3,
			      "ambiguous results retain the record and offer a manual Studio check");
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Ambiguous);
			check(recovery == YouTubeTemplateOutcome::PendingCleared && writes.size() == 3,
			      "manual review clears an ambiguous record without modifying any of the matching videos");
		}
	}
}

void YouTubeReservationFixture::testRecoveryOwnership() const
{
	using namespace dsk;
	using Outcome = YouTubeTemplateOutcome;
	using Review = YouTubeReservationReview;
	enum class Case { Existing, SamePublicId, SharedId, RemovedOwner, OtherProfile, OtherPrivacy, OtherAutoStart, Retired, ReplacedJournal };
	for (const auto scenario : {Case::Existing, Case::SamePublicId, Case::SharedId, Case::RemovedOwner, Case::OtherProfile, Case::OtherPrivacy, Case::OtherAutoStart,
				    Case::Retired, Case::ReplacedJournal}) {
		QTemporaryDir directory;
		check(directory.isValid(), "recovery checks use an isolated directory");
		if (!directory.isValid())
			return;
		auto owner = destination();
		auto alias = owner;
		alias.id += "-alias";
		const auto earlier = QStringLiteral("oldTest0002");
		const auto op = QByteArrayLiteral("ddba34bb-b7fa-4c99-b536-b07b7425f489");
		{
			YouTubeStartReservation start;
			check(start.open(directory.path(), alias.id) && start.begin(op, streamId, "public") &&
			      start.confirm(op, earlier), "the second destination has an earlier public reservation");
		}
		const auto checkStart = [&](const OutputTarget &target, bool pending, bool choice, const QString &id) {
			YouTubeStartReservation start;
			check(start.open(directory.path(), target.id) && start.pending() == pending &&
			      start.selectionRequired() == choice && start.broadcastId() == id,
			      "the start decision survives closing and reopening the editor");
		};
		auto replacement = stream;
		replacement["id"] = "replacement";
		auto cdn = stream.value("cdn").toObject();
		auto info = cdn.value("ingestionInfo").toObject();
		info["streamName"] = "fixture-replacement";
		cdn["ingestionInfo"] = info;
		replacement["cdn"] = cdn;
		const bool existing = scenario == Case::Existing || scenario == Case::SamePublicId;
		auto event = targetResponse(false, true);
		if (scenario == Case::SamePublicId) {
			event["id"] = earlier;
			event["status"] = QJsonObject{{"privacyStatus", "public"}};
		}
		event["snippet"] = QJsonObject{{"title", "Review"}, {"scheduledStartTime", schedule}};
		auto other = targetResponse(scenario == Case::OtherAutoStart, false);
		other["id"] = "otherEv0004";
		other["snippet"] = event.value("snippet");
		if (scenario == Case::OtherPrivacy)
			other["status"] = QJsonObject{{"privacyStatus", "public"}};
		int posts = 0, binds = 0, eventReads = 0;
		bool retired = false, incomplete = false, filtered = false, showReal = false, changed = false;
		const auto sender = [&](HttpRequest request, HttpClient::Completion respond) {
			const auto path = request.url.path();
			const QUrlQuery query(request.url);
			QJsonObject result;
			int status = 200;
			if (request.url.host() == "oauth2.googleapis.com") {
				result["access_token"] = "fixture";
			} else if (request.method == "GET" && path.endsWith("/liveStreams")) {
				result = list(retired ? replacement : stream);
				if (filtered) {
					auto old = stream;
					old["contentDetails"] = QJsonObject{{"isReusable", false}};
					result["items"] = QJsonArray{old, replacement};
				}
				if (incomplete)
					result["nextPageToken"] = false;
			} else if (request.method == "GET" && path.endsWith("/liveBroadcasts")) {
				if (query.hasQueryItem("id")) {
					++eventReads;
					check(query.queryItemValue("id") == eventId, "the other registration never persisted a guessed ID");
					auto known = event;
					if (changed)
						known["status"] = QJsonObject{{"privacyStatus", "public"}};
					result = list(known);
				} else if (query.queryItemValue("broadcastStatus") == "completed") {
					result = list(previous);
				} else if (query.queryItemValue("broadcastStatus") == "active") {
					result["items"] = QJsonArray{};
				} else if (existing || showReal) {
					result = list(event);
				} else if (posts) {
					result = list(other);
				} else {
					result["items"] = QJsonArray{};
				}
			} else if (request.method == "POST" && path.endsWith("/liveBroadcasts")) {
				++posts;
				if (scenario == Case::SharedId || scenario == Case::RemovedOwner || scenario == Case::OtherProfile)
					result = targetResponse(false, false);
				else
					status = 503;
			} else if (request.method == "POST" && path.endsWith("/bind")) {
				++binds;
				status = 503;
			} else {
				check(false, "recovery cannot mutate an existing broadcast or start transmission");
				status = 400;
			}
			respond({status, QJsonDocument(result).toJson(), {}});
		};
		std::optional<Outcome> result;
		QString id;
		OAuthConnector api(nullptr, sender, directory.path());
		QObject::connect(&api, &OAuthConnector::youtubeTemplateFinished, &api,
				 [&](Outcome o, const QString &value) { result = o; id = value; });
		const auto review = [&](const OutputTarget &target, Outcome expected, Review action = Review::Unreviewed) {
			result.reset();
			api.prepareYouTubeTemplate(target, action);
			check(result == expected, "review verifies the original operation, current settings and stream availability");
		};
		api.setRegisteredReservationTargets({owner, alias});
		api.prepareYouTubeTemplate(existing ? alias : owner);
		api.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate), {"Review", "private", false});
		if (existing) {
			check(result == Outcome::ExistingReservation && id == event.value("id").toString() && !posts && !binds,
			      "an existing event is suggested without authorizing its previous public visibility");
			checkStart(alias, false, true, {});
			continue;
		}
		if (scenario == Case::SharedId || scenario == Case::RemovedOwner || scenario == Case::OtherProfile) {
			if (scenario == Case::RemovedOwner || scenario == Case::OtherProfile)
				api.setRegisteredReservationTargets({alias});
			if (scenario == Case::OtherProfile) {
				QFile file(directory.filePath(YouTubeStartReservation::recordName(owner.id)));
				check(file.open(QIODevice::ReadWrite), "access the synthetic owner's journal");
				auto record = QJsonDocument::fromJson(file.readAll()).object();
				record["profile"] = "another-profile";
				const auto bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
				check(file.resize(0) && file.seek(0) && file.write(bytes) == bytes.size(), "simulate a different profile");
			}
			check(result == Outcome::BindingUnconfirmed, "the insert succeeded but its binding response was lost");
			review(alias, Outcome::RecoveredReservation);
			check(id == eventId, "a known ID can be opened from the second destination");
			api.acknowledgeYouTubeReservation(id);
			if (scenario == Case::RemovedOwner) {
				check(result == Outcome::PendingCleared, "Studio review can retire a deleted destination's journal");
				checkStart(alias, false, true, {});
				continue;
			}
			check(result == Outcome::PendingOwnerReview, "Studio review on the alias directs the user to the original destination");
			checkStart(alias, false, true, {});
			checkStart(owner, true, false, {});
			const auto path = directory.filePath("pending-v1-" + QString::fromLatin1(youtubeStreamIdHash(streamId)));
			check(QFile::exists(path), "an alias cannot remove the only known video ID");
			changed = true;
			review(alias, Outcome::PendingAmbiguous);
			review(alias, Outcome::PendingOwnerReview, Review::Ambiguous);
			checkStart(owner, true, false, {});
			changed = false;
			review(alias, Outcome::RecoveredReservation);
			api.acknowledgeYouTubeReservation(id, false);
			checkStart(owner, true, false, {});
			review(owner, Outcome::RecoveredReservation);
			check(id == eventId && eventReads == 5, "the original registration verifies the same video ID again");
			checkStart(owner, false, false, eventId);
			api.acknowledgeYouTubeReservation(id);
			check(result == Outcome::PendingCleared && !QFile::exists(path), "the owner can finish recovery");
			checkStart(alias, false, true, {});
			check(posts == 1 && binds == 1, "reopening a known broadcast never repeats bind");
			continue;
		}
		check(result == Outcome::CreateUnconfirmed && posts == 1 && !binds, "the insert reply was lost");
		if (scenario == Case::OtherPrivacy || scenario == Case::OtherAutoStart) {
			review(alias, Outcome::PendingAmbiguous);
			check(id.isEmpty(), "a different registration cannot accept a same-time impostor");
			review(alias, Outcome::PendingOwnerReview, Review::Ambiguous);
			checkStart(alias, false, true, {});
			review(owner, Outcome::PendingAmbiguous);
			checkStart(owner, true, false, {});
			showReal = true;
			review(owner, Outcome::RecoveredReservation);
			checkStart(owner, false, false, eventId);
			changed = true;
			review(owner, Outcome::PendingAmbiguous);
			checkStart(owner, false, true, {});
		} else {
			retired = true;
			auto next = owner;
			next.streamKey = "fixture-replacement";
			filtered = true;
			review(next, Outcome::PendingOtherStream);
			filtered = false;
			review(owner, Outcome::PendingStreamMissing);
			review(next, Outcome::PendingStreamMissing, Review::Missing);
			incomplete = true;
			review(next, Outcome::LookupFailed, Review::RetiredStream);
			checkStart(owner, true, false, {});
			incomplete = false;
			review(next, Outcome::PendingStreamMissing, Review::RetiredStream);
			const auto path = directory.filePath("pending-v1-" + QString::fromLatin1(youtubeStreamIdHash(streamId)));
			if (scenario == Case::ReplacedJournal) {
				QFile journal(path);
				check(journal.open(QIODevice::ReadWrite), "open the synthetic journal to simulate another operation");
				auto fields = journal.readAll().split('\n');
				if (fields.size() != 7)
					return;
				fields[2] = op;
				const auto content = fields.join('\n');
				check(journal.seek(0) && journal.write(content) == content.size(), "another registration replaced the journal");
				journal.close();
				review(next, Outcome::PendingStreamMissing, Review::RetiredStream);
				checkStart(owner, true, false, {});
				review(next, Outcome::PendingCleared, Review::RetiredStream);
			} else {
				PlatformPresetRegistry presets;
				TargetEditDialog editor(presets, nullptr, sender, directory.path());
				next.authAccountName = "Test channel";
				editor.setTarget(next);
				auto *prepare = editor.findChild<QPushButton *>("dskYouTubeReuseTemplate");
				check(prepare && prepare->isEnabled(), "the editor offers recovery on the replacement stream");
				if (!prepare)
					return;
				for (bool clear : {false, true}) {
					bool clicked = false;
					QTimer timer;
					timer.setSingleShot(true);
					QObject::connect(&timer, &QTimer::timeout, &editor, [&]() {
						auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
						auto *box = qobject_cast<QMessageBox *>(dialog);
						if (box) {
							for (auto *button : box->buttons()) {
								const auto role = clear ? QMessageBox::ActionRole : QMessageBox::RejectRole;
								if (box->buttonRole(button) == role) {
									clicked = true;
									button->click();
									return;
								}
							}
						}
						if (dialog)
							dialog->reject();
					});
					timer.start(0);
					prepare->click();
					timer.stop();
					check(clicked, "retirement offers Close and a separate explicit Studio confirmation");
					checkStart(owner, !clear, clear, {});
				}
			}
			checkStart(owner, false, true, {});
			check(QFile::exists(path) == (scenario == Case::ReplacedJournal),
			      "retiring a stream clears only the reviewed operation and leaves newer journals alone");
			result.reset();
			api.prepareYouTubeTemplate(next);
			check(api.isPreparingYouTubeTemplate() && !result, "the replacement key can prepare a fresh reservation");
			api.cancelYouTubeTemplate();
		}
		check(posts == 1 && !binds, "all recovery and retirement steps are read-only on YouTube");
	}
}

void YouTubeReservationFixture::testStartChecks() const
{
	using namespace dsk;
	using Outcome = YouTubeTemplateOutcome;
	const auto incomplete = [&](const QString &missing) {
		auto row = stream;
		auto cdn = row.value("cdn").toObject();
		auto info = cdn.value("ingestionInfo").toObject();
		info.remove(missing);
		cdn["ingestionInfo"] = missing == "ingestionInfo" ? QJsonValue(false) : QJsonValue(info);
		row["cdn"] = missing == "cdn" ? QJsonObject{} : cdn;
		return list(row);
	};
	for (const auto &brokenPage : {incomplete("streamName"), incomplete("rtmpsIngestionAddress"),
				       incomplete("ingestionInfo"), incomplete("cdn"), QJsonObject{}, QJsonObject{{QStringLiteral("items"), 0}},
				       QJsonObject{{QStringLiteral("items"), QJsonArray{stream}}, {QStringLiteral("nextPageToken"), false}},
				       QJsonObject{{QStringLiteral("items"), QJsonArray{QJsonObject{}}}}}) {
		int pages = 0;
		std::optional<OAuthConnectionResult> refreshed;
		const auto sender = [&](HttpRequest request, HttpClient::Completion respond) {
			QJsonObject result;
			if (request.url.host() == QStringLiteral("oauth2.googleapis.com")) {
				result.insert(QStringLiteral("access_token"), QStringLiteral("fixture"));
			} else if (request.method == "GET" && request.url.path().endsWith(QStringLiteral("/liveStreams"))) {
				++pages;
				result = pages == 1 ? list(stream) : brokenPage;
				if (pages == 1)
					result.insert(QStringLiteral("nextPageToken"), QStringLiteral("more"));
			} else {
				check(false, "a saved-login refresh can only read stream pages");
			}
			respond({200, QJsonDocument(result).toJson(), {}});
		};
		OAuthConnector connector(nullptr, sender);
		QObject::connect(&connector, &OAuthConnector::finished, &connector,
				 [&](const OAuthConnectionResult &result) { refreshed = result; });
		connector.refreshYouTubeStreams(destination());
		check(pages == 2 && refreshed && refreshed->youtubeStreamRefresh &&
		      !refreshed->youtubeStreamLookupWarning.isEmpty() && refreshed->youtubeStreams.size() == 1,
		      "an incomplete successful response on page two still warns the editor to keep its current selection");
	}
	enum class Change {
		None, InvalidId, InvalidPage, WrongInList, WrongBeforeUpdate, WrongVisibility,
		WrongAfterUpdate, MissingAfterUpdate, BadServer, BadMode, IncompleteCreate, ExplicitRejection
	};
	for (const auto change : {Change::None, Change::InvalidId, Change::InvalidPage, Change::WrongInList,
				 Change::WrongBeforeUpdate, Change::WrongVisibility, Change::WrongAfterUpdate,
				 Change::MissingAfterUpdate, Change::BadServer, Change::BadMode,
				 Change::IncompleteCreate, Change::ExplicitRejection}) {
		QTemporaryDir directory;
		check(directory.isValid(), "the start checks use an isolated reservation directory");
		if (!directory.isValid())
			return;
		auto target = destination();
		auto vertical = stream;
		vertical.insert(QStringLiteral("id"), QStringLiteral("other-stream"));
		auto cdn = vertical.value(QStringLiteral("cdn")).toObject();
		auto data = cdn.value(QStringLiteral("ingestionInfo")).toObject();
		data.insert(QStringLiteral("streamName"), QStringLiteral("fixture-vertical"));
		cdn.insert(QStringLiteral("ingestionInfo"), data);
		vertical.insert(QStringLiteral("cdn"), cdn);
		if (change == Change::BadServer || change == Change::BadMode) {
			target.youtubeDualOutput = true;
			target.youtubeVerticalKey = QStringLiteral("fixture-vertical");
			target.youtubeVerticalServer = change == Change::BadServer ? QStringLiteral("rtmp://a.rtmp.youtube.com/live2") : target.serverUrl;
			if (change == Change::BadMode)
				target.youtubeBroadcastMode = YouTubeBroadcastMode::ArchiveRotation;
		}
		const auto rebound = [&](bool on) {
			auto item = targetResponse(on, true);
			auto details = item.value(QStringLiteral("contentDetails")).toObject();
			details.insert(QStringLiteral("boundStreamId"), QStringLiteral("other-stream"));
			item.insert(QStringLiteral("contentDetails"), details);
			return item;
		};
		int inserts = 0, bindings = 0, updates = 0, directChecks = 0;
		const auto sender = [&](HttpRequest request, HttpClient::Completion respond) {
			const auto path = request.url.path();
			const QUrlQuery q(request.url);
			QJsonObject reply;
			int status = 200;
			if (request.url.host() == QStringLiteral("oauth2.googleapis.com")) {
				reply.insert(QStringLiteral("access_token"), QStringLiteral("fixture"));
			} else if (path.endsWith(QStringLiteral("/liveStreams")) && request.method == "GET") {
				reply.insert(QStringLiteral("items"), QJsonArray{stream, vertical});
			} else if (path.endsWith(QStringLiteral("/liveBroadcasts")) && request.method == "GET") {
				if (q.hasQueryItem(QStringLiteral("id"))) {
					++directChecks;
					check(q.queryItemValue(QStringLiteral("id")) == eventId, "Auto-start rechecks the new event only");
					auto item = change == Change::WrongBeforeUpdate ? rebound(false) : targetResponse(false, true);
					if (change == Change::WrongVisibility)
						item.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("privacyStatus"), QStringLiteral("public")}});
					reply = list(item);
				} else if (q.queryItemValue(QStringLiteral("broadcastStatus")) == QStringLiteral("completed")) {
					reply = list(previous);
				} else {
					QJsonArray rows;
					if (change == Change::InvalidId) {
						auto malformed = targetResponse(true, true);
						malformed.remove(QStringLiteral("id"));
						rows.append(malformed);
					}
					if (change == Change::InvalidPage)
						reply.insert(QStringLiteral("nextPageToken"), 1);
					if (bindings && change == Change::WrongInList)
						rows.append(rebound(false));
					reply.insert(QStringLiteral("items"), rows);
				}
			} else if (path.endsWith(QStringLiteral("/bind")) && request.method == "POST") {
				++bindings;
				reply = targetResponse(false, true);
			} else if (path.endsWith(QStringLiteral("/liveBroadcasts")) && request.method == "POST") {
				++inserts;
				if (change == Change::IncompleteCreate || change == Change::ExplicitRejection)
					status = change == Change::IncompleteCreate ? 503 : 400;
				else
					reply = targetResponse(false, false);
			} else if (path.endsWith(QStringLiteral("/liveBroadcasts")) && request.method == "PUT") {
				++updates;
				reply = change == Change::WrongAfterUpdate ? rebound(true) :
					targetResponse(true, change != Change::MissingAfterUpdate);
			} else {
				check(false, "the safety checks cannot send video, transition or remove a broadcast");
				status = 400;
			}
			respond({status, QJsonDocument(reply).toJson(), {}});
		};
		std::optional<Outcome> result;
		{
			OAuthConnector connector(nullptr, sender, directory.path());
			QObject::connect(&connector, &OAuthConnector::youtubeTemplateFinished, &connector,
					 [&](Outcome outcome) { result = outcome; });
			connector.prepareYouTubeTemplate(target);
			connector.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate), {{}, QStringLiteral("private"), true});
			if (result == Outcome::Created)
				connector.acknowledgeYouTubeReservation(eventId, false);
		}
		if (change == Change::IncompleteCreate) {
			OAuthConnector reopened(nullptr, sender, directory.path());
			QObject::connect(&reopened, &OAuthConnector::youtubeTemplateFinished, &reopened,
					 [&](Outcome outcome) { result = outcome; });
			auto other = target;
			other.streamKey = QStringLiteral("fixture-vertical");
			reopened.prepareYouTubeTemplate(other);
			check(result == Outcome::PendingOtherStream, "selecting a different key cannot bypass an uncertain insert");
			auto alias = target;
			alias.id.append(QStringLiteral("-alternate"));
			reopened.prepareYouTubeTemplate(alias);
			check(result == Outcome::PendingNotFound, "a shared stream sees the outstanding journal");
			reopened.prepareYouTubeTemplate(alias, YouTubeReservationReview::Missing);
			check(result == Outcome::PendingOwnerReview, "another destination must preserve the shared journal");
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Missing);
			check(result == Outcome::PendingNotFound, "the original destination still needs its own Studio review");
			{
				YouTubeStartReservation blocked;
				check(blocked.open(directory.path(), target.id) && blocked.pending(),
				      "no other destination can remove the start block");
			}
			reopened.prepareYouTubeTemplate(target, YouTubeReservationReview::Missing);
			YouTubeStartReservation released;
			check(result == Outcome::PendingCleared && released.open(directory.path(), target.id) && !released.exists() &&
			      inserts == 1 && !bindings && !updates, "a local review can release the block without another remote write");
			continue;
		}
		YouTubeStartReservation start;
		check(start.open(directory.path(), target.id), "the start decision can be read after closing the editor");
		if (change == Change::BadServer || change == Change::BadMode || change == Change::InvalidId || change == Change::InvalidPage) {
			const auto expected = change == Change::BadServer ? Outcome::InvalidServer :
					      change == Change::BadMode ? Outcome::InvalidDestination : Outcome::ReservationCheckFailed;
			check(result == expected &&
			      !start.exists() && !inserts && !bindings && !updates, "incomplete preflight stops every write");
			continue;
		}
		if (change == Change::ExplicitRejection) {
			check(inserts == 1 && !bindings && !updates && !start.exists(),
			      "a definite rejection releases the start");
			continue;
		}
		check(inserts == 1 && bindings == 1, "the fresh binding is checked without creating duplicate broadcasts");
		if (change == Change::None) {
			const auto paths = QDir(directory.path()).entryList({QStringLiteral("start-v1-*")}, QDir::Files);
			for (const auto &name : paths) {
				if (name.endsWith(QStringLiteral(".lock")))
					continue;
				QFile record(directory.filePath(name));
				check(record.open(QIODevice::ReadOnly), "start reservation is readable");
				const auto data = record.readAll();
				check(!data.contains(fixtureKey.toUtf8()) && !data.contains(streamId.toUtf8()) &&
				      !data.contains(target.oauthRefreshToken.toUtf8()) && !data.contains(target.oauthClientSecret.toUtf8()),
				      "start reservation contains no ingest key, raw stream ID or login information");
			}
			check(result == Outcome::Created && updates == 1 && directChecks == 1 && start.broadcastId() == eventId &&
			      start.matches(targetResponse(true, true)), "completion retains the exact private broadcast for the next start");
			auto wrong = targetResponse(true, true);
			wrong.insert(QStringLiteral("id"), QStringLiteral("oldTest0002"));
			check(!start.matches(wrong) && !start.matches(rebound(true)) && !start.matches(targetResponse(true, false)),
			      "another event, an unbound event or a replaced stream is never a prepared match");
			wrong = targetResponse(true, true);
			wrong.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("privacyStatus"), QStringLiteral("public")}});
			check(!start.matches(wrong) && !start.matches({}), "missing or changed visibility cannot authorize a start");
			YouTubeStartReservation concurrent;
			check(!concurrent.open(directory.path(), target.id) && concurrent.busy(),
			      "a second edit cannot replace the reservation during start preflight");
			check(start.begin(QByteArrayLiteral("add1cdc1-41cc-4418-b6cc-79a6800bc559"), streamId, QStringLiteral("public")) &&
			      start.pending() && start.rollback() && start.matches(targetResponse(false, true)),
			      "an explicitly rejected second insert restores the previous private reservation");
			check(start.discardReviewed(QByteArrayLiteral("another-operation")) && start.exists() &&
			      !start.consume(QStringLiteral("oldTest0002")) && start.consume(eventId) && !start.exists(),
			      "only the confirmed live broadcast can consume the start record");
			const auto discarded = QByteArrayLiteral("705677f8-c082-4361-82c9-586ca1989bf5");
			check(start.begin(discarded, streamId, QStringLiteral("private")) && start.confirm(discarded, eventId) &&
			      start.matches(targetResponse(false, true)) && !start.matches(targetResponse(true, true)) &&
			      start.discardReviewed(discarded) && !start.exists(),
			      "reviewing a deleted reservation also clears its exact confirmed start record");
			check(start.requireSelection() && !start.consume(eventId) && start.selectionRequired() &&
			      !start.consume(QString(), true) && start.consume(eventId, true) && !start.exists(),
			      "a live notification without manual approval cannot erase a required selection");
		} else {
			const bool late = change == Change::WrongAfterUpdate || change == Change::MissingAfterUpdate;
			check(result == (change == Change::WrongVisibility ? Outcome::PrivacyMismatch : Outcome::BindingUnconfirmed) &&
			      start.pending() && updates == (late ? 1 : 0) &&
			      directChecks == (change == Change::WrongInList ? 0 : 1),
			      "a changed event stops auto-start before update or leaves it unconfirmed after update");
		}
	}
}

void YouTubeReservationFixture::testManualStart() const
{
	using namespace dsk;
	const QString verticalId = QStringLiteral("reusable-vertical");
	const QString verticalKey = QStringLiteral("fixture-vertical-key");
	auto vertical = stream;
	vertical.insert(QStringLiteral("id"), verticalId);
	vertical.insert(QStringLiteral("snippet"), QJsonObject{{QStringLiteral("title"), QStringLiteral("Portrait")}});
	auto cdn = vertical.value(QStringLiteral("cdn")).toObject();
	auto ingest = cdn.value(QStringLiteral("ingestionInfo")).toObject();
	ingest.insert(QStringLiteral("streamName"), verticalKey);
	cdn.insert(QStringLiteral("ingestionInfo"), ingest);
	vertical.insert(QStringLiteral("cdn"), cdn);
	auto publicSource = previous;
	publicSource.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("lifeCycleStatus"), QStringLiteral("complete")},
								 {QStringLiteral("privacyStatus"), QStringLiteral("public")}});
	auto otherVertical = vertical;
	otherVertical.insert(QStringLiteral("id"), QStringLiteral("other-vertical"));
	ingest.insert(QStringLiteral("streamName"), QStringLiteral("other-vertical-key"));
	cdn.insert(QStringLiteral("ingestionInfo"), ingest);
	otherVertical.insert(QStringLiteral("cdn"), cdn);

	using Outcome = YouTubeTemplateOutcome;
	struct ManualReservation {
		bool dual;
		QString verticalState;
		QString conflictingStream;
		QJsonValue boundAutoStart;
		Outcome expected;
		QJsonValue visibility = QStringLiteral("private");
		bool changeOnBind = false;
	};
	const QString inactive = QStringLiteral("inactive");
	const ManualReservation cases[] = {
		{true, inactive, {}, false, Outcome::Created},
		{true, QStringLiteral("active"), {}, false, Outcome::VerticalStreamUnavailable},
		{true, QStringLiteral("missing"), {}, false, Outcome::VerticalStreamUnavailable},
		{true, inactive, verticalId, false, Outcome::ActiveKeyConflict},
		{false, {}, streamId, false, Outcome::ActiveKeyConflict},
		{true, QStringLiteral("duplicate"), {}, false, Outcome::VerticalStreamUnavailable},
		{true, inactive, streamId, false, Outcome::KeyConflict},
		{true, inactive, verticalId, false, Outcome::VerticalKeyConflict},
		{false, {}, streamId, false, Outcome::KeyConflict},
		{false, {}, verticalId, false, Outcome::Created},
		{true, inactive, streamId, false, Outcome::ExistingReservation},
		{false, {}, streamId, false, Outcome::ExistingReservation},
		{true, inactive, streamId, false, Outcome::ExistingAmbiguous},
		{true, inactive, verticalId, false, Outcome::ReservationCheckFailed},
		{false, {}, streamId, false, Outcome::ReservationCheckFailed},
		{false, {}, streamId, QJsonValue::Undefined, Outcome::ReservationCheckFailed},
		{true, inactive, verticalId, QJsonValue::Undefined, Outcome::ReservationCheckFailed},
		{true, inactive, {}, false, Outcome::PrivacyMismatch, QStringLiteral("public")},
		{false, {}, {}, false, Outcome::PrivacyMismatch, QStringLiteral("unlisted"), true},
		{true, inactive, {}, false, Outcome::PrivacyUnconfirmed, QJsonValue::Undefined},
		{false, {}, {}, false, Outcome::PrivacyUnconfirmed, QJsonValue::Undefined, true},
		{true, inactive, {}, false, Outcome::PrivacyUnconfirmed, QStringLiteral("invalid"), true},
		{true, inactive, {}, true, Outcome::AutoStartUnconfirmed},
		{true, inactive, {}, QJsonValue::Undefined, Outcome::AutoStartUnconfirmed},
		{true, inactive, {}, QStringLiteral("false"), Outcome::AutoStartUnconfirmed},
		{false, {}, {}, true, Outcome::AutoStartUnconfirmed},
		{true, inactive, {}, false, Outcome::CreateUnconfirmed},
	};
	for (const auto &test : cases) {
		QTemporaryDir directory;
		check(directory.isValid(), "manual reservations use isolated state");
		if (!directory.isValid())
			return;
		QStringList writes;
		int thumbnailUploads = 0;
		const YouTubeThumbnail thumbnail{QByteArray::fromHex("89504e470d0a1a0a"), "image/png"};
		bool checkedStreams = false;
		bool previewed = false;
		std::optional<Outcome> finished;
		QString resultId;
		QString resultLabel;
		const bool privacyWarning = test.expected == Outcome::PrivacyMismatch || test.expected == Outcome::PrivacyUnconfirmed;
		const auto sender = [&](HttpRequest request, HttpClient::Completion reply) {
			const QUrlQuery query(request.url);
			const auto path = request.url.path();
			QJsonObject result;
			if (request.url.host() == QStringLiteral("oauth2.googleapis.com")) {
				result.insert(QStringLiteral("access_token"), QStringLiteral("fixture-access"));
			} else if (request.method == "GET" && path.endsWith(QStringLiteral("/liveStreams"))) {
				QJsonArray items{stream};
				if (query.hasQueryItem(QStringLiteral("id"))) {
					const QString ids = test.dual ? streamId + QLatin1Char(',') + verticalId : streamId;
					checkedStreams = query.queryItemValue(QStringLiteral("id")) == ids;
					auto current = vertical;
					current.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("streamStatus"), test.verticalState}});
					if (test.dual && test.verticalState != QStringLiteral("missing"))
						items.prepend(current);
					if (test.verticalState == "duplicate") {
						items[0] = vertical;
						current["status"] = QJsonObject{{"streamStatus", "active"}};
						items.append(current);
					}
				} else {
					items.append(vertical);
					items.append(otherVertical);
				}
				result.insert(QStringLiteral("items"), items);
			} else if (request.method == "GET" && path.endsWith(QStringLiteral("/liveBroadcasts"))) {
				if (query.hasQueryItem(QStringLiteral("id"))) {
					check(query.queryItemValue(QStringLiteral("id")) == eventId, "recovery checks only the original video");
					result = list(targetResponse(false, true));
				} else if (query.queryItemValue(QStringLiteral("broadcastStatus")) == QStringLiteral("completed")) {
					result = list(publicSource);
				} else if (query.queryItemValue("broadcastStatus") == "active") {
					result["items"] = QJsonArray{};
					if (test.expected == Outcome::ActiveKeyConflict) {
						if (!query.hasQueryItem("pageToken"))
							result["nextPageToken"] = "active-page";
						else
							result = list(QJsonObject{{"id", "oldTest0003"}, {"contentDetails",
								QJsonObject{{"boundStreamId", test.conflictingStream}}}});
					}
				} else if (test.expected == Outcome::ActiveKeyConflict) {
					result["items"] = QJsonArray{};
				} else if (test.expected == Outcome::CreateUnconfirmed && !writes.isEmpty()) {
					result = list(QJsonObject{{QStringLiteral("id"), eventId},
						{QStringLiteral("status"), savedStatus},
						{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("enableAutoStart"), false}}},
						{QStringLiteral("snippet"), QJsonObject{{QStringLiteral("scheduledStartTime"), schedule},
										       {QStringLiteral("title"), QStringLiteral("Edited")}}}});
				} else if (!test.conflictingStream.isEmpty()) {
					auto existing = targetResponse(false, true);
					existing.insert(QStringLiteral("id"), QStringLiteral("oldTest0002"));
					const auto earlier = QDateTime::fromString(schedule, Qt::ISODate).addSecs(7);
					existing.insert(QStringLiteral("snippet"), QJsonObject{
						{QStringLiteral("scheduledStartTime"), earlier.toOffsetFromUtc(9 * 3600).toString(Qt::ISODate)},
						{QStringLiteral("title"), QStringLiteral("Edited")}});
					if (test.expected == Outcome::ExistingReservation || test.expected == Outcome::ExistingAmbiguous) {
						result = list(existing);
						if (!query.hasQueryItem(QStringLiteral("pageToken"))) {
							result.insert(QStringLiteral("nextPageToken"), QStringLiteral("more"));
						} else if (test.expected == Outcome::ExistingAmbiguous) {
							existing.insert(QStringLiteral("id"), QStringLiteral("oldTest0003"));
							result = list(existing);
						}
					} else if (test.expected == Outcome::VerticalKeyConflict && !query.hasQueryItem(QStringLiteral("pageToken"))) {
						result = list(existing);
						result.insert(QStringLiteral("nextPageToken"), QStringLiteral("more"));
					} else {
						existing.insert(QStringLiteral("id"), QStringLiteral("oldTest0003"));
						existing.insert(QStringLiteral("contentDetails"), QJsonObject{
							{QStringLiteral("boundStreamId"), test.conflictingStream},
							{QStringLiteral("enableAutoStart"), test.expected == Outcome::ReservationCheckFailed
								? (test.boundAutoStart.isUndefined() ? QJsonValue(QJsonValue::Undefined) : QJsonValue(QStringLiteral("true")))
								: QJsonValue(true)}});
						result = list(existing);
					}
				} else {
					result.insert(QStringLiteral("items"), QJsonArray{});
				}
			} else if (request.method == "POST" && path.endsWith(QStringLiteral("/liveBroadcasts"))) {
				writes.append(QStringLiteral("create"));
				const auto body = QJsonDocument::fromJson(request.body).object();
				check(checkedStreams && body.value(QStringLiteral("status")).toObject() == savedStatus &&
				      body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")) == QStringLiteral("Edited") &&
				      body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("scheduledStartTime")) == schedule &&
				      !body.value(QStringLiteral("contentDetails")).toObject().value(QStringLiteral("enableAutoStart")).toBool(true),
				      "manual insert checks the selected streams, defaults to private and keeps Auto-start off");
				if (test.expected == Outcome::CreateUnconfirmed) {
					reply(HttpResponse{503, {}, {}});
					return;
				}
				result = targetResponse(false, false);
				if (privacyWarning && !test.changeOnBind)
					result.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("privacyStatus"), test.visibility}});
			} else if (request.method == "POST" && path.endsWith(QStringLiteral("/bind"))) {
				writes.append(QStringLiteral("bind"));
				check(query.queryItemValue(QStringLiteral("streamId")) == streamId &&
				      query.queryItemValue(QStringLiteral("id")) == eventId, "manual reservation binds only the horizontal stream");
				result = targetResponse(false, true);
				if (privacyWarning && test.changeOnBind)
					result.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("privacyStatus"), test.visibility}});
				auto details = result.value(QStringLiteral("contentDetails")).toObject();
				details.insert(QStringLiteral("enableAutoStart"), test.boundAutoStart);
				result.insert(QStringLiteral("contentDetails"), details);
			} else if (request.method == "POST" && path.endsWith(QStringLiteral("/thumbnails/set"))) {
				++thumbnailUploads;
				const QString expectedId = test.expected == Outcome::ExistingReservation
								   ? QStringLiteral("oldTest0002") : eventId;
				check(request.url.host() == QStringLiteral("youtube.googleapis.com") &&
				      query.queryItemValue("videoId") == expectedId && query.queryItemValue("uploadType") == "media" &&
				      request.body == thumbnail.bytes &&
				      request.headers.contains({QByteArrayLiteral("Content-Type"), thumbnail.mimeType}),
				      "thumbnail media targets only the exact reviewed YouTube reservation");
				if (thumbnailUploads <= 2 && test.expected == Outcome::Created) {
					reply(HttpResponse{thumbnailUploads == 1 ? 503 : 403, {}, {}});
					return;
				}
				result = list(QJsonObject{{"default", QJsonObject{{"width", 120}}}});
			} else {
				check(false, "manual reservation must never enable auto-start or transition a broadcast");
			}
			reply(HttpResponse{200, QJsonDocument(result).toJson(QJsonDocument::Compact), {}});
		};
		OAuthConnector connector(nullptr, sender, directory.path());
		QObject::connect(&connector, &OAuthConnector::youtubeTemplateReady, &connector, [&](const YouTubeTemplatePreview &preview) {
			previewed = preview.privacy == QStringLiteral("private") && preview.autoStart == !test.dual &&
				    preview.verticalStream == (test.dual ? QStringLiteral("Portrait (ready)") : QString());
		});
		QObject::connect(&connector, &OAuthConnector::youtubeTemplateFinished, &connector,
				 [&](YouTubeTemplateOutcome outcome, const QString &id, const QString &label) {
			finished = outcome;
			resultId = id;
			resultLabel = label;
		});
		auto target = destination();
		target.youtubeDualOutput = test.dual;
		target.youtubeVerticalKey = verticalKey;
		check(connector.prepareYouTubeTemplate(target) && previewed && writes.isEmpty(), "public history previews a private reservation");
		connector.createYouTubeTemplate(QDateTime::fromString(schedule, Qt::ISODate).addMSecs(43765),
						{QStringLiteral("Edited"), {}, test.dual || privacyWarning, thumbnail});
		check(finished == test.expected, "manual reservation reports the expected result");
		if (test.expected == Outcome::Created) {
			const auto reservationWrites = writes;
			check(thumbnailUploads == 1 && connector.youtubeThumbnailStatus(eventId) == YouTubeThumbnailStatus::Failed,
			      "a failed thumbnail upload still reports the created reservation");
			check(!connector.uploadYouTubeThumbnail(QStringLiteral("oldTest0002")) &&
			      connector.uploadYouTubeThumbnail(eventId) && thumbnailUploads == 2 &&
			      connector.youtubeThumbnailStatus(eventId) == YouTubeThumbnailStatus::Failed &&
			      writes == reservationWrites, "permission errors preserve the reservation and keep retry confined to the thumbnail");
			check(connector.uploadYouTubeThumbnail(eventId) && thumbnailUploads == 3 &&
			      connector.youtubeThumbnailStatus(eventId) == YouTubeThumbnailStatus::Uploaded &&
			      writes == reservationWrites, "thumbnail retry does not create or bind again");
		} else {
			check(thumbnailUploads == 0, "a thumbnail is never uploaded to an existing or unconfirmed reservation automatically");
			if (test.expected == Outcome::ExistingReservation)
				check(!connector.uploadYouTubeThumbnail(resultId) && thumbnailUploads == 0 &&
				      connector.uploadYouTubeThumbnail(resultId, thumbnail) && thumbnailUploads == 1 && writes.isEmpty(),
				      "an existing reservation requires a new explicit image selection before uploading");
		}
		if (test.expected == Outcome::ExistingReservation || test.expected == Outcome::ExistingAmbiguous ||
		    test.expected == Outcome::ReservationCheckFailed) {
			const bool multiple = test.expected == Outcome::ExistingAmbiguous;
			check(writes.isEmpty() && !checkedStreams && connector.youtubeReservationCandidates().size() == (multiple ? 2 : 0) &&
			      resultId == (test.expected == Outcome::ExistingReservation ? QStringLiteral("oldTest0002") : QString()),
			      "same-minute matches across pages and invalid auto-start values stop all writes without choosing an arbitrary ID");
			continue;
		}
		if (test.expected == Outcome::KeyConflict || test.expected == Outcome::VerticalKeyConflict ||
		    test.expected == Outcome::ActiveKeyConflict) {
			check(resultId == QStringLiteral("oldTest0003") && writes.isEmpty(),
			      "a conflicting auto-start broadcast takes precedence over an existing slot and blocks all writes");
			continue;
		}
		check(checkedStreams, "manual preflight reads fresh status for exactly the selected streams");
		if (privacyWarning) {
			const auto original = writes;
			check(resultId == eventId && writes == (test.changeOnBind ? QStringList{QStringLiteral("create"), QStringLiteral("bind")}
									       : QStringList{QStringLiteral("create")}),
			      "unknown or unexpected visibility stops all later writes and retains a Studio link");
			connector.prepareYouTubeTemplate(target);
			check(finished == Outcome::RecoveredReservation && resultId == eventId && writes == original,
			      "a visibility warning leaves the exact reservation recoverable without a new insert");
			continue;
		}
		if (test.expected == Outcome::VerticalStreamUnavailable) {
			check(resultId.isEmpty() && writes.isEmpty(), "active or missing vertical streams block every write");
			continue;
		}
		if (test.expected == Outcome::CreateUnconfirmed) {
			check(writes == QStringList{QStringLiteral("create")} && resultId.isEmpty(), "uncertain insert leaves a pending record");
		} else {
			check(resultId == eventId && writes == QStringList{QStringLiteral("create"), QStringLiteral("bind")},
			      "manual reservations never enable Auto-start even when the binding response is inconsistent");
			check(resultLabel == (test.dual ? QStringLiteral("Portrait (ready)") : QString()),
			      "the result identifies only the selected vertical stream");
		}
		if (!test.dual || (test.expected != Outcome::Created && test.expected != Outcome::CreateUnconfirmed))
			continue;

		const auto originalWrites = writes;
		const auto recover = [&](const OutputTarget &selection, Outcome expected, const QString &label) {
			finished.reset();
			connector.prepareYouTubeTemplate(selection);
			check(finished == expected && resultId == eventId && resultLabel == label && writes == originalWrites,
			      "recovery checks the original vertical ID and never rewrites the reservation");
		};
		auto changed = target;
		changed.youtubeVerticalKey = QStringLiteral("other-vertical-key");
		recover(changed, Outcome::RecoveredKeysUnconfirmed, {});
		changed.youtubeVerticalKey.clear();
		recover(changed, Outcome::RecoveredKeysUnconfirmed, {});
		changed.youtubeDualOutput = false;
		recover(changed, Outcome::RecoveredKeysUnconfirmed, {});
		recover(target, Outcome::RecoveredReservation, QStringLiteral("Portrait (ready)"));

		const auto records = QDir(directory.path()).entryList({QStringLiteral("pending-v1-*")}, QDir::Files);
		check(records.size() == 1, "recovery retains a single pending record");
		if (records.size() != 1)
			continue;
		QFile record(directory.filePath(records.first()));
		check(record.open(QIODevice::ReadWrite), "read the isolated reservation fixture");
		if (!record.isOpen())
			continue;
		const auto bytes = record.readAll();
		check(!bytes.contains(verticalKey.toUtf8()) && !bytes.contains(verticalId.toUtf8()) && !bytes.contains(fixtureKey.toUtf8()),
		      "the pending record contains no raw stream IDs or keys");
		check(record.seek(bytes.size() - 1) && record.write("x") == 1, "damage the stored vertical fingerprint");
		record.close();
		finished.reset();
		connector.prepareYouTubeTemplate(target);
		check(finished == Outcome::StorageUnavailable && resultId.isEmpty() && writes == originalWrites && record.exists(),
		      "damaged vertical identity blocks creation and preserves the pending record");

		const auto fields = bytes.split('\n');
		check(fields.size() == 7 && fields.at(4) == "private" && fields.at(5) == "0" && fields.last().size() == 64,
		      "a new dual recovery record keeps the requested visibility, Auto-start and vertical fingerprint");
		check(record.resize(fields.mid(0, 4).join('\n').size()), "simulate a four-field legacy record without vertical identity");
		recover(target, Outcome::RecoveredKeysUnconfirmed, {});
		if (test.expected == Outcome::CreateUnconfirmed) {
			const auto titleEnd = bytes.indexOf('\n', bytes.indexOf('\n') + 1);
			check(record.resize(titleEnd), "simulate a two-field record without a video ID");
			recover(target, Outcome::RecoveredKeysUnconfirmed, {});
			recover(target, Outcome::RecoveredKeysUnconfirmed, {});
		}
		connector.acknowledgeYouTubeReservation(eventId);
		check(finished == Outcome::PendingCleared && !record.exists(), "unverified legacy selections can be acknowledged after Studio review");

		changed.youtubeDualOutput = true;
		for (const auto &invalid : {QString(), fixtureKey}) {
			changed.youtubeVerticalKey = invalid;
			finished.reset();
			connector.prepareYouTubeTemplate(changed);
			check(finished == Outcome::VerticalStreamUnavailable && writes == originalWrites && !record.exists(),
			      "a fresh reservation rejects missing or identical keys before creation");
		}
	}
}

void YouTubeReservationFixture::testEditorLock() const
{
	using namespace dsk;
	QTemporaryDir directory;
	check(directory.isValid(), "editor reservation test uses isolated state");
	if (!directory.isValid())
		return;
	PlatformPresetRegistry platforms;
	HttpClient::Completion resume;
	const auto sender = [&](HttpRequest request, HttpClient::Completion reply) {
		const auto status = QUrlQuery(request.url).queryItemValue(QStringLiteral("broadcastStatus"));
		if (request.url.host() == QStringLiteral("oauth2.googleapis.com") || status == QStringLiteral("upcoming")) {
			resume = std::move(reply);
			return;
		}
		const bool streams = request.url.path().endsWith(QStringLiteral("/liveStreams"));
		check(request.method == "GET" && (streams || status == QStringLiteral("completed")),
		      "the editor test performs only fixture lookups");
		reply(HttpResponse{200, QJsonDocument(list(streams ? stream : previous)).toJson(), {}});
	};
	TargetEditDialog dialog(platforms, nullptr, sender, directory.path());
	auto target = destination();
	target.id = QStringLiteral("editor-lock");
	target.name = QStringLiteral("Editor fixture");
	target.serverUrl = QStringLiteral("rtmps://a.rtmps.youtube.com/live2");
	target.encoderGroup = EncoderGroup::DskHorizontalCanvas;
	dialog.setTarget(target);
	auto *prepare = dialog.findChild<QPushButton *>(QStringLiteral("dskYouTubeReuseTemplate"));
	auto *buttons = dialog.findChild<QDialogButtonBox *>();
	auto *connector = dialog.findChild<OAuthConnector *>();
	check(prepare && buttons && connector, "editor exposes reservation and save controls");
	if (!prepare || !buttons || !connector)
		return;
	const auto checkControls = [&](bool enabled) {
		for (const auto *name : {"dskOutputDirection", "dskYouTubeStream", "dskYouTubeVerticalStream",
					 "dskYouTubeDualHorizontalSource", "dskTargetServer", "dskTargetStreamKey",
					 "dskUsePresetServer", "dskYouTubeBroadcastMode", "dskYouTubeReuseTemplate"}) {
			const auto *control = dialog.findChild<QWidget *>(QString::fromLatin1(name));
			check(control && control->isEnabled() == enabled, "reservation inputs follow the in-flight operation");
		}
		check(buttons->button(QDialogButtonBox::Ok)->isEnabled() == enabled, "save follows the reservation lock");
	};
	const auto deliver = [&](HttpResponse response) {
		check(bool(resume), "a lookup is actually pending");
		if (resume) {
			auto reply = std::move(resume);
			resume = {};
			reply(std::move(response));
		}
	};
	const HttpResponse token{200, QByteArrayLiteral("{\"access_token\":\"fixture-access\"}"), {}};
	auto *key = dialog.findChild<QLineEdit *>(QStringLiteral("dskTargetStreamKey"));
	auto *reveal = dialog.findChild<QCheckBox *>(QStringLiteral("dskShowStreamKey"));
	if (reveal)
		reveal->setChecked(true);
	prepare->click();
	checkControls(false);
	check(key && reveal && !reveal->isChecked() && !reveal->isEnabled() && key->echoMode() == QLineEdit::Password,
	      "starting a reservation masks a previously revealed fixture key");
	dialog.accept();
	check(dialog.result() != QDialog::Accepted && connector->isPreparingYouTubeTemplate(),
	      "keyboard acceptance cannot save during a lookup");
	deliver({503, {}, {}});
	checkControls(true);
	for (int attempt = 0; attempt < 3; ++attempt) {
		const bool confirm = attempt != 0;
		prepare->click();
		checkControls(false);
		bool shown = false;
		QTimer::singleShot(0, &dialog, [&] {
			auto *confirmation = qobject_cast<QDialog *>(QApplication::activeModalWidget());
			if (!confirmation || confirmation == &dialog)
				return;
			shown = true;
			checkControls(false);
			if (auto *when = confirmation->findChild<QDateTimeEdit *>())
				when->setDateTime(QDateTime::fromString(schedule, Qt::ISODate).toLocalTime());
			if (confirm)
				confirmation->accept();
			else
				confirmation->reject();
		});
		deliver(token);
		check(shown && connector->isCreatingYouTubeTemplate() == confirm,
		      "cancel releases the lock while confirmation retains it through preflight");
		if (attempt == 1) {
			checkControls(false);
			deliver({503, {}, {}});
		} else if (attempt == 2) {
			auto first = targetResponse(false, true);
			first.insert(QStringLiteral("id"), QStringLiteral("oldTest0002"));
			first.insert(QStringLiteral("snippet"), QJsonObject{{QStringLiteral("scheduledStartTime"), schedule},
										{QStringLiteral("title"), QStringLiteral("Same title")}});
			auto second = first;
			second.insert(QStringLiteral("id"), QStringLiteral("oldTest0003"));
			// Intercept HTTPS inside this test process. No browser or real Studio is involved.
			QTextBrowser receiver;
			QUrl opened;
			QObject::connect(&receiver, &QTextBrowser::anchorClicked, [&](const QUrl &url) { opened = url; });
			QDesktopServices::setUrlHandler(QStringLiteral("https"), &receiver, "anchorClicked");
			bool picked = false;
			QTimer::singleShot(0, &dialog, [&] {
				auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
				if (!message)
					return;
				for (auto *button : message->buttons()) {
					if (message->buttonRole(button) != QMessageBox::AcceptRole)
						continue;
					QTimer::singleShot(0, &dialog, [&] {
						auto *picker = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
						if (!picker)
							return;
						auto *options = picker->findChild<QComboBox *>();
						picked = options && options->count() == 3 && options->currentIndex() == 0 &&
							 options->itemText(2).contains(QStringLiteral("oldTest0003"));
						if (picked)
							options->setCurrentIndex(2);
						picker->accept();
					});
					button->click();
					return;
				}
				message->reject();
			});
			deliver({200, QJsonDocument(QJsonObject{{QStringLiteral("items"), QJsonArray{first, second}}}).toJson(), {}});
			QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
			check(picked && opened == QUrl(QStringLiteral("https://studio.youtube.com/video/oldTest0003/livestreaming")),
			      "same-title matches require a choice and route to the explicitly selected Studio video");
		}
		checkControls(true);
	}
	target.youtubeDualOutput = true;
	dialog.setTarget(target);
	OAuthConnectionResult options;
	options.authMode = TargetAuthMode::YouTubeOAuth;
	options.youtubeStreamRefresh = true;
	options.youtubeStreams = {{QStringLiteral("vertical"), QStringLiteral("Portrait"), target.serverUrl,
				   QStringLiteral("temporary-vertical"), {}}};
	QMetaObject::invokeMethod(&dialog, "handleOAuthFinished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, options));
	auto *vertical = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeVerticalStream"));
	if (!vertical)
		return;
	vertical->setCurrentIndex(1);
	vertical->setCurrentIndex(0);
	std::optional<YouTubeTemplateOutcome> result;
	QObject::connect(connector, &OAuthConnector::youtubeTemplateFinished, connector,
			 [&](YouTubeTemplateOutcome outcome) { result = outcome; });
	prepare->click();
	checkControls(false);
	deliver(token);
	check(!dialog.validateForSave() && result == YouTubeTemplateOutcome::VerticalStreamUnavailable,
	      "a cleared vertical selection blocks saving and reservation creation");
	checkControls(true);
}

// Runs the short retry timers that title requests use.
void settleTitles()
{
	for (int n = 0; n < 24; ++n) {
		QApplication::processEvents(QEventLoop::AllEvents, 5);
		QThread::msleep(1);
	}
}

dsk::OutputTarget titleTarget(dsk::TargetAuthMode mode, const QString &id, const QString &account = {})
{
	dsk::OutputTarget target;
	target.id = id;
	target.name = id;
	target.authMode = mode;
	target.platformId = mode == dsk::TargetAuthMode::YouTubeOAuth ? "youtube" : mode == dsk::TargetAuthMode::KickOAuth ? "kick" : "twitch";
	target.authAccountName = account;
	target.oauthRefreshTokenRef = "ref-" + id;
	if (mode == dsk::TargetAuthMode::YouTubeOAuth) {
		target.oauthClientId = "fixture-client";
		target.oauthClientSecret = "fixture-secret";
	}
	return target;
}

// A stand-in for the account relay, Google's token endpoint and the credential vault.
struct TitleVault {
	QMap<QString, QString> saved;
	QVector<dsk::HttpRequest> requests;
	std::function<dsk::HttpResponse(const dsk::HttpRequest &)> answer;
	QVector<QPair<dsk::HttpRequest, dsk::HttpClient::Completion>> held;
	bool hold = false, writable = true, readable = true;
	int issued = 0, writes = 0;

	dsk::HttpResponse token(const dsk::HttpRequest &request)
	{
		const auto suffix = QByteArray::number(++issued);
		if (request.url.host() == "oauth2.googleapis.com")
			return {200, R"({"access_token":"access-)" + suffix + R"(","expires_in":3600})", {}};
		const bool twitch = request.url.path().contains("twitch");
		return {200, R"({"access_token":"access-)" + suffix + R"(","refresh_token":"refresh-)" + suffix +
			R"(","profile":"multistream-account","token_type":"bearer","expires_in":3600,"client_id":")" + QByteArray(twitch ? "client" : "kick-client") + R"("})", {}};
	}
	dsk::TitleAccess *access(QObject *parent = nullptr)
	{
		return new dsk::TitleAccess(parent,
			[this](dsk::HttpRequest request, dsk::HttpClient::Completion done) {
				requests.append(request);
				if (hold)
					held.append({request, std::move(done)});
				else
					done(answer ? answer(request) : token(request));
			},
			[this](const QString &ref, QString *secret) {
				if (!readable)
					return dsk::SecretReadResult::Error;
				if (!saved.contains(ref))
					return dsk::SecretReadResult::NotFound;
				*secret = saved.value(ref);
				return dsk::SecretReadResult::Found;
			},
			[this](const QString &ref, const QString &secret) {
				if (!writable)
					return false;
				++writes;
				saved[ref] = secret;
				return true;
			});
	}
};

void testTitleAccess()
{
	using State = dsk::TitleToken::State;
	const auto kick = titleTarget(dsk::TargetAuthMode::KickOAuth, "kick", "Kick");
	const auto twitch = titleTarget(dsk::TargetAuthMode::TwitchOAuth, "twitch", "Twitch");
	const auto youtube = titleTarget(dsk::TargetAuthMode::YouTubeOAuth, "youtube");
	auto ask = [](dsk::TitleAccess *access, const dsk::OutputTarget &target) {
		dsk::TitleToken token;
		int calls = 0;
		access->request(target, [&](dsk::TitleToken value) { token = value; ++calls; });
		check(calls == 1, "title access answers exactly once");
		return token;
	};
	auto fresh = [&](TitleVault &vault) {
		vault.saved = {{"ref-kick", "k0"}, {"ref-twitch", "t0"}, {"ref-youtube", "y0"}};
		return std::unique_ptr<dsk::TitleAccess>(vault.access());
	};
	{
		TitleVault vault;
		auto access = fresh(vault);
		const auto first = ask(access.get(), kick);
		check(first.state == State::Ready && vault.saved["ref-kick"] == "refresh-1" && vault.requests.size() == 1,
		      "a rotated Kick connection is saved to the destination");
		const auto body = QJsonDocument::fromJson(vault.requests[0].body).object();
		check(vault.requests[0].url.scheme() == "https" && body.value("refresh_token") == "k0" &&
		      body.value("grant_type") == "refresh_token" && body.value("profile") == "multistream-account",
		      "the saved destination connection is renewed through the relay");
		check(ask(access.get(), kick).token == first.token && vault.requests.size() == 1, "a valid access token is reused");
		access->reject(kick, "unrelated");
		check(ask(access.get(), kick).token == first.token, "only the refused token is dropped");
		access->reject(kick, first.token);
		check(ask(access.get(), kick).token != first.token &&
		      QJsonDocument::fromJson(vault.requests[1].body).object().value("refresh_token") == "refresh-1",
		      "a refused token is replaced using the rotated connection");
		const auto t = ask(access.get(), twitch);
		check(t.state == State::Ready && t.client == "client", "Twitch returns its public client ID");
		const auto y = ask(access.get(), youtube);
		check(y.state == State::Ready && vault.saved["ref-youtube"] == "y0", "YouTube keeps its saved connection");
		// Another account was connected to the same destination.
		vault.saved["ref-kick"] = "other-account";
		vault.saved["ref-youtube"] = "other-channel";
		const auto before = vault.requests.size();
		check(ask(access.get(), kick).token != first.token && ask(access.get(), youtube).token != y.token &&
		      vault.requests.size() == before + 2, "reconnecting another account never reuses the old access token");
	}
	{
		TitleVault vault;
		auto access = fresh(vault);
		vault.hold = true;
		int ready = 0;
		for (int n = 0; n < 3; ++n)
			access->request(kick, [&](dsk::TitleToken value) { ready += value.state == State::Ready; });
		check(vault.held.size() == 1, "simultaneous requests renew a single-use connection once");
		auto pending = vault.held.takeFirst();
		pending.second(vault.token(pending.first));
		check(ready == 3 && vault.saved["ref-kick"] == "refresh-1", "every waiting request gets the renewed token");
		access->reject(kick, "access-1");
		access->request(kick, [](dsk::TitleToken) {});
		pending = vault.held.takeFirst();
		vault.saved["ref-kick"] = "replaced";
		pending.second(vault.token(pending.first));
		check(vault.saved["ref-kick"] == "replaced", "a late renewal never overwrites a new connection");
		access->request(kick, [](dsk::TitleToken) {});
		pending = vault.held.takeFirst();
		vault.saved.remove("ref-kick");
		pending.second(vault.token(pending.first));
		check(!vault.saved.contains("ref-kick"), "a late renewal never restores a removed connection");
		vault.saved["ref-kick"] = "k1";
		access->request(kick, [](dsk::TitleToken) {});
		pending = vault.held.takeFirst();
		access.reset();
		pending.second(vault.token(pending.first));
		check(vault.saved["ref-kick"] == "k1", "a reply after shutdown is ignored");
	}
	{
		TitleVault vault;
		auto access = fresh(vault);
		vault.writable = false;
		const auto first = ask(access.get(), kick);
		check(first.state == State::Ready && vault.saved["ref-kick"] == "k0", "a failed save does not block the title change");
		access->reject(kick, first.token);
		vault.writable = true;
		check(ask(access.get(), kick).state == State::Ready &&
		      QJsonDocument::fromJson(vault.requests[1].body).object().value("refresh_token") == "refresh-1" &&
		      vault.saved["ref-kick"] == "refresh-2", "an unsaved renewal is kept and saved later");
		access->reject(kick, "access-2");
		vault.writable = false;
		ask(access.get(), kick);
		vault.writable = true;
		vault.saved["ref-kick"] = "new-login";
		check(ask(access.get(), kick).state == State::Ready &&
		      QJsonDocument::fromJson(vault.requests.last().body).object().value("refresh_token") == "new-login" &&
		      vault.saved["ref-kick"] == "refresh-4", "a new login wins over an older unsaved renewal");
	}
	struct Case { const dsk::OutputTarget *target; int code; QByteArray body; State state; };
	const Case cases[] = {
		{&kick, 401, R"({"code":"provider_rejected"})", State::Reconnect},
		{&kick, 403, R"({"code":"scope_mismatch"})", State::Reconnect},
		{&kick, 401, "{}", State::Retry},
		{&kick, 429, R"({"code":"rate_limited"})", State::Retry},
		{&kick, 502, R"({"code":"provider_unavailable"})", State::Retry},
		{&kick, 0, {}, State::Retry},
		{&kick, 200, "not json", State::Retry},
		{&youtube, 400, R"({"error":"invalid_grant"})", State::Reconnect},
		{&youtube, 401, {}, State::Reconnect},
		{&youtube, 400, R"({"error":"invalid_request"})", State::Retry},
		{&youtube, 429, {}, State::Retry},
		{&youtube, 503, {}, State::Retry},
	};
	for (const auto &item : cases) {
		TitleVault vault;
		auto access = fresh(vault);
		vault.answer = [&](const dsk::HttpRequest &) { return dsk::HttpResponse{item.code, item.body, {}}; };
		check(ask(access.get(), *item.target).state == item.state, "tell a lost connection from a temporary failure");
		check(vault.saved["ref-kick"] == "k0" && vault.saved["ref-youtube"] == "y0", "a failure keeps the saved connection");
		vault.answer = {};
		check(ask(access.get(), *item.target).state == State::Ready, "failures are not cached");
	}
	{
		TitleVault vault;
		auto access = fresh(vault);
		vault.readable = false;
		check(ask(access.get(), kick).state == State::Retry, "an unreadable vault is temporary");
		vault.readable = true;
		vault.saved.clear();
		check(ask(access.get(), kick).state == State::Reconnect, "a missing connection needs a reconnect");
		auto bare = kick;
		bare.oauthRefreshTokenRef.clear();
		check(!dsk::TitleAccess::connected(bare) && ask(access.get(), bare).state == State::Reconnect &&
		      vault.requests.isEmpty(), "a destination without a connection sends nothing");
	}
}

void testStandaloneTitles()
{
	int writes = 0, loops = 0;
	bool stale = false;
	QString twitchTitle = "Old", kickTitle = "Old";
	auto send = [&](dsk::HttpRequest req, dsk::HttpClient::Completion done) {
		dsk::HttpResponse reply;
		reply.statusCode = 200;
		if (req.url.scheme() == "http") {
			++loops;
			check(req.headers.isEmpty(), "no OAuth credentials to Viewer");
			done(reply);
			return;
		}
		const auto host = req.url.host();
		const auto path = req.url.path();
		check(req.url.scheme() == "https" && !req.headers.isEmpty(), "authenticated HTTPS title request");
		if (req.method != "GET") {
			++writes;
			const auto body = QJsonDocument::fromJson(req.body).object();
			if (host == "www.googleapis.com") {
				const auto snippet = body.value("snippet").toObject();
				check(req.headers.contains({QByteArray("If-Match"), QByteArray("\"v1\"")}), "conditional update uses item version");
				check(req.method == "PUT" && body.value("id") == "abcdefghijk" &&
				      snippet.value("title") == "New" && snippet.value("description") == "keep" &&
				      snippet.value("categoryId") == "20" && snippet.value("tags").toArray().size() == 1 &&
				      !body.contains("status"), "exact YouTube ID and retained metadata");
				reply.body = req.body;
			} else {
				check(req.method == "PATCH" && body.size() == 1, "title-only patch");
				(host == "api.twitch.tv" ? twitchTitle : kickTitle) = "New";
				if (host == "api.twitch.tv")
					check(req.url.query() == "broadcaster_id=123" && body.value("title") == "New", "Twitch owner");
				else
					check(host == "api.kick.com" && body.value("stream_title") == "New", "Kick title");
				reply.statusCode = 204;
			}
		} else if (host == "api.twitch.tv" && path.endsWith("/channels"))
			reply.body = R"({"data":[{"broadcaster_id":"123","title":")" + twitchTitle.toUtf8() + R"("}]})";
		else if (host == "api.kick.com" && path.endsWith("/channels"))
			reply.body = R"({"data":[{"broadcaster_user_id":456,"stream_title":")" + kickTitle.toUtf8() + R"("}]})";
		else if (host == "api.twitch.tv")
			reply.body = R"({"data":[{"id":"123","display_name":"Twitch fixture"}]})";
		else if (host == "api.kick.com")
			reply.body = R"({"data":[{"user_id":456,"name":"Kick fixture"}]})";
		else if (path.endsWith("/channels"))
			reply.body = R"({"items":[{"id":"channel","snippet":{"title":"Test"}}]})";
		else if (path.endsWith("/liveBroadcasts"))
			reply.body = req.url.query().contains("=active") ? R"({"items":[]})" :
				R"({"items":[{"id":"abcdefghijk","snippet":{"channelId":"channel","title":"Old"},"status":{"lifeCycleStatus":"ready","privacyStatus":"private"}}]})";
		else
			reply.body = stale ? R"({"items":[]})" :
				R"({"items":[{"id":"abcdefghijk","etag":"v1","status":{"privacyStatus":"private"},"snippet":{"channelId":"channel","title":"Old","description":"keep","categoryId":"20","tags":["tag"]}}]})";
		done(reply);
	};
	TitleVault vault;
	std::unique_ptr<dsk::TitleAccess> access(vault.access());
	dsk::StreamTitleDialog dialog(nullptr, [] { return QVector<dsk::OutputTarget>{}; }, access.get(), send);
	check(!dialog.findChild<QComboBox *>("title-source") && loops == 0 && vault.requests.isEmpty() &&
	      dialog.findChild<QLabel *>("title-status")->text().contains("destination settings") &&
	      dialog.findChild<QLabel *>("title-state-kick")->text() == "Not connected",
	      "without a connected destination the window points to the destination settings");
	dsk::TitleSession session(nullptr, send);
	session.authorize("youtube", "fixture", {});
	session.authorize("kick", "fixture", {});
	session.authorize("twitch", "fixture", "fixture");
	QJsonObject accounts;
	session.connections([&](QJsonObject rows) { accounts = rows; });
	check(accounts.size() == 3, "three providers connected without Viewer");
	QJsonObject events;
	session.broadcasts([&](QJsonObject rows) { events = rows; });
	check(events.value("broadcasts").toArray().size() == 1, "standalone event listing");
	QJsonObject input{{"platforms",QJsonArray{"kick","youtube","twitch"}},{"title","New"},
			  {"expectedAccounts",accounts},{"youtubeBroadcastId","abcdefghijk"},{"previousTitle","Old"},{"previousPrivacy","private"}};
	QJsonObject result;
	auto update = [&] { session.update(input, [&](QJsonObject value) { result = value; }); };
	update();
	check(writes == 3 && result.value("results").toArray().size() == 3 && loops == 0, "direct bulk writes");
	stale = true;
	update();
	check(writes == 3 && result.value("notSent").toBool(), "missing video cancels entire batch");
	stale = false;
	session.setWriteGuard([&] { return writes == 3; });
	update();
	const auto partial = result.value("results").toArray();
	check(writes == 4 && result.value("contextChanged").toBool() && partial.size() == 3 &&
	      partial.at(0).toObject().value("ok").toBool() && partial.at(1).toObject().value("notSent").toBool() &&
	      partial.at(2).toObject().value("notSent").toBool(), "stop remaining destinations after context change");
	session.setWriteGuard({});
	input.insert("expectedAccounts",QJsonObject{});
	update();
	check(writes == 4 && result.isEmpty(), "account drift cancels entire batch");
}

void testKickTitleRecovery()
{
	for (int scenario = 0; scenario < 6; ++scenario) {
		int reads = 0;
		bool broken = true;
		auto send = [&](dsk::HttpRequest request, dsk::HttpClient::Completion done) {
			check(request.method == "GET" && request.url.host() == "api.kick.com" &&
			      request.url.path() == "/public/v1/users", "Kick identity check cannot write");
			++reads;
			dsk::HttpResponse reply{200, R"({"data":[{"user_id":42,"name":"Connected"}]})", {}};
			if (broken) {
				switch (scenario) {
				case 0: reply.statusCode = 503; break;
				case 1: reply.body = R"({"data":[]})"; break;
				case 2: reply.body = R"({"data":[{"user_id":42,"name":" "}]})"; break;
				case 3: reply.body = R"({"data":[{"user_id":0,"name":"Invalid"}]})"; break;
				case 4: reply.statusCode = 401; break;
				case 5: reply = {403, R"({"error":"insufficient_scope"})", {}}; break;
				}
			}
			done(reply);
		};
		TitleVault vault;
		vault.saved["ref-kick"] = "saved";
		std::unique_ptr<dsk::TitleAccess> access(vault.access());
		const QVector<dsk::OutputTarget> targets{titleTarget(dsk::TargetAuthMode::KickOAuth, "kick", "Registered")};
		dsk::StreamTitleDialog dialog(nullptr, [&] { return targets; }, access.get(), send);
		settleTitles();
		auto *box = dialog.findChild<QCheckBox *>("title-kick");
		auto *state = dialog.findChild<QLabel *>("title-state-kick");
		check(!box->isEnabled() && dialog.findChild<QLabel *>("title-status")->text().contains("Kick") &&
		      state->text() == (scenario < 4 ? "Not verified" : "Reconnect needed"),
		      "unverified Kick shows its state and a reason");
		check(reads == (scenario == 0 || scenario == 4 ? 2 : 1), "one retry after an outage or a refused token");
		broken = false;
		dialog.findChild<QPushButton *>("title-refresh")->click();
		settleTitles();
		check(box->isEnabled() && !box->isChecked() && state->text() == "Connected",
		      "refresh recovers Kick without selecting it");
	}
}

void testTitleWriteOutcomes()
{
	using Mode = dsk::TargetAuthMode;
	for (const bool kick : {true, false}) {
		const QString key = kick ? "kick" : "twitch";
		// 0: token refused once, 1: reply lost after applying, 2: accepted without effect, 3: server error without effect
		for (int scenario = 0; scenario < 4; ++scenario) {
			TitleVault vault;
			vault.saved["ref-one"] = "saved";
			std::unique_ptr<dsk::TitleAccess> access(vault.access());
			const QVector<dsk::OutputTarget> targets{titleTarget(kick ? Mode::KickOAuth : Mode::TwitchOAuth, "one", "Owner")};
			QVector<QByteArray> writers;
			QString title = "Old";
			auto send = [&](dsk::HttpRequest request, dsk::HttpClient::Completion done) {
				if (request.method == "GET") {
					const bool channel = request.url.path().endsWith("/channels");
					QJsonObject row = channel
						? QJsonObject{{"broadcaster_id", "7"}, {"broadcaster_user_id", 7}, {"title", title}, {"stream_title", title}}
						: QJsonObject{{"id", "7"}, {"user_id", 7}, {"display_name", "Owner"}, {"name", "Owner"}};
					done({200, QJsonDocument(QJsonObject{{"data", QJsonArray{row}}}).toJson(), {}});
					return;
				}
				for (const auto &header : request.headers)
					if (header.first == "Authorization")
						writers << header.second;
				if (scenario == 0 && writers.size() == 1) {
					done({401, "{}", {}});
					return;
				}
				if (scenario < 2)
					title = QJsonDocument::fromJson(request.body).object().value(kick ? "stream_title" : "title").toString();
				dsk::HttpResponse reply{scenario == 3 ? 503 : 204, {}, {}};
				if (scenario == 1)
					reply = {0, {}, "timed out"};
				done(reply);
			};
			dsk::StreamTitleDialog dialog(nullptr, [&] { return targets; }, access.get(), send);
			settleTitles();
			dialog.findChild<QLineEdit *>("title-input")->setText("New Title");
			dialog.findChild<QCheckBox *>("title-" + key)->click();
			auto *apply = dialog.findChild<QPushButton *>("title-apply");
			apply->click();
			QEventLoop wait;
			QTimer::singleShot(QApplication::doubleClickInterval() + 100, &wait, &QEventLoop::quit);
			wait.exec();
			apply->click();
			settleTitles();
			const auto text = dialog.findChild<QLabel *>("title-status")->text();
			if (scenario == 0)
				check(writers.size() == 2 && writers[0] != writers[1] && text.contains("Updated") && vault.issued == 2,
				      "a refused write is sent again once with a renewed token");
			else
				check(writers.size() == 1 && text.contains(scenario == 1 ? "Updated" : kick && scenario == 2 ? "accepted by Kick" : "Unconfirmed"),
				      "an unclear write is never repeated and reports what the service shows");
		}
	}
	for (const bool kick : {true, false}) {
		const QString key = kick ? "kick" : "twitch";
		TitleVault vault;
		vault.saved = {{"ref-one", "first"}, {"ref-two", "second"}};
		std::unique_ptr<dsk::TitleAccess> access(vault.access());
		const auto mode = kick ? Mode::KickOAuth : Mode::TwitchOAuth;
		const QVector<dsk::OutputTarget> targets{titleTarget(mode, "one", "First"), titleTarget(mode, "two", "Second")};
		auto send = [&](dsk::HttpRequest request, dsk::HttpClient::Completion done) {
			check(request.method == "GET", "choosing an account cannot write");
			done({200, R"({"data":[{"id":"7","user_id":7,"display_name":"Second","name":"Second"}]})", {}});
		};
		auto dialog = std::make_unique<dsk::StreamTitleDialog>(nullptr, [&] { return targets; }, access.get(), send);
		settleTitles();
		auto *picker = dialog->findChild<QComboBox *>("title-account-" + key);
		auto *box = dialog->findChild<QCheckBox *>("title-" + key);
		check(picker && !picker->isHidden() && picker->count() == 3 && vault.requests.isEmpty() && !box->isEnabled(),
		      "two accounts require a choice before any connection is used");
		picker->setCurrentIndex(2);
		settleTitles();
		check(box->isEnabled() && vault.requests.size() == 1 && vault.saved["ref-one"] == "first" &&
		      vault.saved["ref-two"] == "refresh-1", "only the chosen account is connected");
		vault.hold = true;
		picker->setCurrentIndex(1);
		settleTitles();
		check(vault.held.size() == 1, "changing the account renews its own connection");
		dialog.reset();
		auto pending = vault.held.takeFirst();
		pending.second(vault.token(pending.first));
		check(vault.saved["ref-one"] == "refresh-2", "closing the window keeps a renewed connection");
	}
}

void testLinkedGenres()
{
	bool duplicate = false, game = true, kickSet = false, twitchSet = false;
	int writes = 0, searches = 0, lists = 0;
	dsk::HttpClient::Completion stale;
	auto send = [&](dsk::HttpRequest req, dsk::HttpClient::Completion done) {
		const auto path = req.url.path();
		dsk::HttpResponse r{200, {}, {}};
		if (req.method != "GET") {
			++writes;
			const auto body = QJsonDocument::fromJson(req.body).object();
			if (path.endsWith("/videos")) {
				const auto snippet = body.value("snippet").toObject();
				check(snippet.value("title") == "Original" && snippet.value("description") == "Keep" &&
				      snippet.value("categoryId") == "20", "genre-only YouTube update preserves title and description");
				r.body = req.body;
			} else if (req.url.host() == "api.kick.com") {
				check(body.size() == 1 && body.value("category_id").toInt() == 42, "Kick uses numeric category only");
				kickSet = true;
			} else {
				check(body.size() == 1 && body.value("game_id") == "123", "Twitch uses game id only");
				twitchSet = true;
			}
		} else if (path.endsWith("/users")) {
			r.body = R"({"data":[{"user_id":9,"name":"Kick","id":"8","display_name":"Twitch"}]})";
		} else if (path.endsWith("/channels") && req.url.host() == "api.kick.com") {
			r.body = kickSet ? R"({"data":[{"broadcaster_user_id":9,"stream_title":"x","category":{"id":42}}]})" : R"({"data":[]})";
		} else if (path.endsWith("/channels") && req.url.host() == "api.twitch.tv") {
			r.body = twitchSet ? R"({"data":[{"broadcaster_id":"8","title":"x","game_id":"123"}]})" : R"({"data":[]})";
		} else if (path.endsWith("/channels")) {
			r.body = R"({"items":[{"id":"yt","snippet":{"title":"YouTube"}}]})";
		} else if (path.endsWith("/videoCategories")) {
			++lists;
			r.body = R"({"items":[{"id":"20","snippet":{"assignable":true,"title":"Games"}},{"id":"10","snippet":{"assignable":true,"title":"Music"}},{"id":"4","snippet":{"assignable":false,"title":"Blocked"}}]})";
		} else if (path.endsWith("/search/categories")) {
			++searches;
			check(!req.url.query().contains("intermediate"), "superseded search never reaches Twitch");
			if (req.url.query().contains("earlier")) {
				stale = std::move(done);
				return;
			}
			r.body = R"({"data":[{"id":"123","name":"Sample Game"}]})";
		} else if (path.endsWith("/games")) {
			r.body = game ? R"({"data":[{"id":"123","igdb_id":"45"}]})" : R"({"data":[{"id":"123","igdb_id":""}]})";
		} else if (path == "/public/v2/categories") {
			r.body = duplicate ? R"({"data":[{"id":42,"name":"sample game"},{"id":43,"name":"SAMPLE GAME"}]})"
					   : R"({"data":[{"id":42,"name":"sample game"},{"id":44,"name":"Similar"}]})";
		} else if (path.endsWith("/liveBroadcasts")) {
			r.body = req.url.query().contains("=active") ? R"({"items":[]})" :
				R"({"items":[{"id":"abcdefghijk","snippet":{"channelId":"yt","title":"Original"},"status":{"lifeCycleStatus":"ready","privacyStatus":"private"}}]})";
		} else if (path.endsWith("/videos")) {
			r.body = R"({"items":[{"id":"abcdefghijk","etag":"v1","status":{"privacyStatus":"private"},"snippet":{"channelId":"yt","title":"Original","description":"Keep","categoryId":"10"}}]})";
		} else {
			check(false, "unexpected genre endpoint");
		}
		done(r);
	};
	TitleVault vault;
	vault.saved = {{"ref-twitch", "t"}, {"ref-kick", "k"}, {"ref-youtube", "y"}};
	std::unique_ptr<dsk::TitleAccess> access(vault.access());
	const QVector<dsk::OutputTarget> targets{titleTarget(dsk::TargetAuthMode::TwitchOAuth, "twitch", "Twitch"),
		titleTarget(dsk::TargetAuthMode::KickOAuth, "kick", "Kick"), titleTarget(dsk::TargetAuthMode::YouTubeOAuth, "youtube")};
	dsk::StreamTitleDialog dialog(nullptr, [&] { return targets; }, access.get(), send);
	auto *tw = dialog.findChild<QComboBox *>("genre-twitch");
	auto *kick = dialog.findChild<QComboBox *>("genre-kick");
	auto *yt = dialog.findChild<QComboBox *>("genre-youtube");
	auto *query = dialog.findChild<QLineEdit *>("genre-query-twitch");
	auto pick = [](QComboBox *box, int index) {
		box->setCurrentIndex(index);
		box->activated(index);
	};
	auto wait = [](int ms) {
		QEventLoop loop;
		QTimer::singleShot(ms, &loop, &QEventLoop::quit);
		loop.exec();
	};
	query->setText("earlier");
	wait(500);
	query->setText("intermediate");
	wait(500);
	query->setText("sample");
	wait(500);
	check(bool(stale) && searches == 1, "only one in-flight lookup per provider");
	if (stale)
		stale({200, R"({"data":[]})", {}});
	check(searches == 2 && tw->count() == 2 && yt->count() == 3, "late response discarded and unassignable categories excluded");
	pick(tw, 1);
	check(kick->currentData() == "42" && yt->currentData() == "20", "unique normalized match and verified game linked");
	game = false;
	duplicate = true;
	pick(tw, 1);
	check(!kick->currentIndex() && !yt->currentIndex(), "ambiguous matches and unverified games are not selected");
	pick(kick, 2);
	pick(yt, 2);
	game = true;
	pick(tw, 1);
	check(kick->currentData() == "43" && yt->currentData() == "10", "manual selections survive linking");
	pick(kick, 1);
	pick(yt, 1);
	for (const auto &key : {"twitch","kick","youtube"})
		check(dialog.findChild<QCheckBox *>("title-" + QString(key))->isChecked(), "picking a category selects its destination");
	dialog.findChild<QComboBox *>("title-broadcast")->setCurrentIndex(1);
	auto *apply = dialog.findChild<QPushButton *>("title-apply");
	apply->click();
	check(writes == 0 && dialog.findChild<QLabel *>("title-status")->text().contains("Games"), "review linked categories before sending");
	wait(QApplication::doubleClickInterval()+100);
	apply->click();
	check(writes == 3 && dialog.findChild<QLabel *>("title-status")->text().count("Updated") == 3,
	      "genre-only update is confirmed on all three destinations");
	check(!tw->currentIndex() && !yt->currentIndex() && !kick->currentIndex(), "later edits cannot replay categories");
	for (int n = 0; n < 10; ++n)
		dialog.findChild<QPushButton *>("genre-reset")->click();
	check(lists == 1 && yt->count() == 3, "reset keeps assignable categories without extra YouTube requests");
}

void testTitleDialogHeight()
{
	TitleVault vault;
	vault.saved = {{"ref-twitch", "t"}, {"ref-kick", "k"}};
	std::unique_ptr<dsk::TitleAccess> access(vault.access());
	const QVector<dsk::OutputTarget> targets{titleTarget(dsk::TargetAuthMode::TwitchOAuth, "twitch", "Twitch"),
		titleTarget(dsk::TargetAuthMode::KickOAuth, "kick", "Kick")};
	auto send = [](dsk::HttpRequest, dsk::HttpClient::Completion done) {
		done({200, R"({"data":[{"id":"7","user_id":7,"broadcaster_id":"7","broadcaster_user_id":7,"display_name":"Owner","name":"Owner","title":"Old","stream_title":"Old"}]})", {}});
	};
	dsk::StreamTitleDialog dialog(nullptr, [&] { return targets; }, access.get(), send);
	dialog.show();
	settleTitles();
	auto *status = dialog.findChild<QLabel *>("title-status");
	const int empty = dialog.height();
	check(dialog.findChild<QComboBox *>("genre-twitch")->isVisible() && dialog.findChild<QLineEdit *>("title-input")->isVisible(),
	      "title and category are on one screen");
	auto *input = dialog.findChild<QLineEdit *>("title-input");
	input->setText("New Title");
	dialog.findChild<QCheckBox *>("title-twitch")->click();
	dialog.findChild<QPushButton *>("title-apply")->click();
	settleTitles();
	check(status->isVisible() && dialog.height() > empty, "the review text gets its own height");
	dialog.findChild<QPushButton *>("title-refresh")->click();
	settleTitles();
	check(dialog.height() == empty, "going back removes the extra height");
	dialog.resize(dialog.width(), empty + 80);
	settleTitles();
	check(dialog.height() == empty + 80, "height added by the user is kept");
}

void testStreamTitleDialog()
{
	int posts = 0, logins = 0, youtubeReads = 0, readBacks = 0;
	bool denyScope = false, quota = false, missingTag = false;
	QByteArray startingState;
	bool mixedStates = false;
	bool emptyList = false, holdList = false, listQuota = false, queueTwitch = false;
	dsk::HttpClient::Completion lateList;
	bool missing = false, profileCurrent = true, changeDuringLookup = false;
	int writeStatus = 403;
	bool listUnauthorized = false, accountUnavailable = false, videoUnauthorized = false;
	bool switchDuringIdentity = false, switchDuringList = false, twitchUnavailable = false;
	bool privacyDuringIdentity = false, videoPublic = false, omitPrivacy = false;
	bool changed = false, eventChanged = false, unavailable = false, expired = false;
	auto target = titleTarget(dsk::TargetAuthMode::YouTubeOAuth, "saved");
	target.name = "YouTube fixture";
	QVector<dsk::OutputTarget> targets{target, titleTarget(dsk::TargetAuthMode::TwitchOAuth, "twitch", "Registered"),
					   titleTarget(dsk::TargetAuthMode::KickOAuth, "kick", "Registered")};
	bool applied = true;
	QStringList sent;
	dsk::HttpClient::Completion finish;
	TitleVault vault;
	vault.saved = {{"ref-saved", "y"}, {"ref-other", "y2"}, {"ref-twitch", "t"}, {"ref-kick", "k"}};
	vault.answer = [&](const dsk::HttpRequest &request) {
		++logins;
		if (expired && request.url.host() == "oauth2.googleapis.com")
			return dsk::HttpResponse{400, R"({"error":"invalid_grant"})", {}};
		return vault.token(request);
	};
	std::unique_ptr<dsk::TitleAccess> access(vault.access());
	auto send = [&](dsk::HttpRequest req, dsk::HttpClient::Completion done) {
		const auto host = req.url.host();
		check(req.url.scheme() == "https" && (host == "www.googleapis.com" || host == "api.twitch.tv" ||
		      host == "api.kick.com"), "only direct service endpoints are used");
		const auto path = req.url.path();
		dsk::HttpResponse reply;
		reply.statusCode = 200;
		if (req.method == "GET" && host == "www.googleapis.com")
			++youtubeReads;
		if (req.method != "GET") {
			++posts;
			sent << host;
			const auto payload = QJsonDocument::fromJson(req.body).object();
			if (host == "www.googleapis.com") {
				check(payload.value("id") == "12345678901" &&
				      payload.value("snippet").toObject().value("title") == "New Title", "confirmed video only");
				check(req.headers.contains({QByteArray("If-Match"), QByteArray("\"v2\"")}), "quoted ETag used once");
				reply.statusCode = writeStatus;
			} else {
				check(payload.value(host == "api.twitch.tv" ? "title" : "stream_title") == "New Title", "normalized title");
				finish = std::move(done);
				return;
			}
		} else if (host != "www.googleapis.com" && path.endsWith("/channels")) {
			++readBacks;
			reply.body = R"({"data":[{"broadcaster_id":"original","broadcaster_user_id":456,"title":"TITLE","stream_title":"TITLE"}]})";
			reply.body.replace("TITLE", applied ? "New Title" : "Old Title");
			if (changed)
				reply.body.replace("original", "other");
		} else if (host == "api.twitch.tv") {
			reply.body = R"({"data":[{"id":"original","display_name":"Twitch fixture"}]})";
			if (changed)
				reply.body.replace("original", "other");
			if (twitchUnavailable)
				reply.statusCode = 503;
			if (privacyDuringIdentity)
				eventChanged = true;
			if (queueTwitch) {
				QMetaObject::invokeMethod(qApp, [done, reply] { done(reply); }, Qt::QueuedConnection);
				return;
			}
		} else if (host == "api.kick.com") {
			reply.body = R"({"data":[{"user_id":456,"name":"Kick fixture"}]})";
		} else if (path.endsWith("/channels")) {
			reply.body = R"({"items":[{"id":"yt","snippet":{"title":"YT fixture"}}]})";
			if (switchDuringIdentity)
				profileCurrent = false;
			if (accountUnavailable)
				reply.statusCode = 503;
			if (denyScope || quota) {
				reply.statusCode = 403;
				reply.body = denyScope ? R"({"error":{"errors":[{"reason":"insufficientPermissions"}]}})" :
							  R"({"error":{"errors":[{"reason":"quotaExceeded"}]}})";
			}
		} else if (path.endsWith("/liveBroadcasts")) {
			reply.body = req.url.query().contains("=active") ? R"({"items":[]})" :
				R"({"items":[{"id":"bad","snippet":{"channelId":"yt"},"status":{"lifeCycleStatus":"ready"}},{"id":"abcdefghijk","snippet":{"channelId":"yt","title":"First"},"status":{"lifeCycleStatus":"ready"}},{"id":"12345678901","snippet":{"channelId":"yt","title":"Second","scheduledStartTime":"2026-12-21T04:00:00Z"},"status":{"privacyStatus":"private","lifeCycleStatus":"ready"}}]})";
			if (eventChanged)
				reply.body.replace("private", "public");
			if (unavailable)
				reply.statusCode = 503;
			if (!startingState.isEmpty()) {
				if (req.url.query().contains("=active")) {
					reply.body = R"({"items":[{"id":"12345678901","snippet":{"channelId":"yt","title":"Second","scheduledStartTime":"2026-12-21T04:00:00Z"},"status":{"privacyStatus":"private","lifeCycleStatus":"PHASE"}}]})";
					reply.body.replace("PHASE", startingState);
				} else if (!mixedStates) {
					reply.body = R"({"items":[]})";
				}
			}
			if (emptyList)
				reply.body = R"({"items":[]})";
			if (holdList) {
				lateList = std::move(done);
				return;
			}
			if (listQuota)
				reply.statusCode = 429;
			if (listUnauthorized)
				reply.statusCode = 401;
			if (switchDuringList)
				profileCurrent = false;
		} else if (path.endsWith("/videos")) {
			if (changeDuringLookup)
				profileCurrent = false;
			if (missing) {
				reply.body = R"({"items":[]})";
				done(reply);
				return;
			}
			check(req.url.query().contains("snippet,status"), "final video read includes privacy");
			reply.body = R"({"items":[{"id":"12345678901","etag":"\"v2\"","status":{"privacyStatus":"private"},"snippet":{"title":"Second","description":"","categoryId":"20","channelId":"yt"}}]})";
			if (missingTag)
				reply.body.replace("etag", "ignored");
			if (videoUnauthorized)
				reply.statusCode = 401;
			if (videoPublic)
				reply.body.replace("private", "public");
			if (omitPrivacy)
				reply.body.replace("privacyStatus", "omitted");
		} else if (req.url.path().endsWith("/videoCategories")) {
			reply.body = R"({"items":[{"id":"20","snippet":{"assignable":true,"title":"Games"}}]})";
		} else {
			check(false, "unexpected title request");
		}
		done(reply);
	};
	dsk::StreamTitleDialog dialog(nullptr, [&] { return targets; }, access.get(), send, [&] { return profileCurrent; });
	dialog.show();
	QApplication::processEvents();
	auto *account = dialog.findChild<QComboBox *>("title-account");
	auto *ytState = dialog.findChild<QLabel *>("title-state-youtube");
	for (const auto *button : dialog.findChildren<QPushButton *>())
		check(!button->objectName().contains("login") && !button->text().contains("Log in"), "no separate title login");
	check(logins == 3 && account->isHidden() && ytState->text() == "Connected", "saved destinations connect automatically");
	auto *twitchName = dialog.findChild<QLabel *>("title-name-twitch");
	check(twitchName->text() == "Twitch fixture", "show the actual account of the saved connection");
	auto *edit = dialog.findChild<QLineEdit *>("title-input");
	auto *events = dialog.findChild<QComboBox *>("title-broadcast");
	auto *twitch = dialog.findChild<QCheckBox *>("title-twitch");
	auto *youtube = dialog.findChild<QCheckBox *>("title-youtube");
	auto *apply = dialog.findChild<QPushButton *>("title-apply");
	auto *status = dialog.findChild<QLabel *>("title-status");
	edit->setText(QString(101, 'a'));
	twitch->click();
	check(!apply->isEnabled(), "overlong title blocked");
	edit->setText("  New   Title  ");
	check(apply->isEnabled(), "a single destination is sufficient");
	youtube->click();
	check(!apply->isEnabled() && events->count() == 3, "YouTube requires a specific valid event");
	events->setCurrentIndex(2);
	check(events->currentText().contains("Private") && events->currentText().contains("Scheduled") &&
	      events->currentText().contains("2026/12/"), "event labels distinguish privacy, schedule and lifecycle");
	edit->setText("Bad <title>");
	check(!apply->isEnabled(), "invalid YouTube title blocks the whole batch");
	edit->setText(QString(100, QChar(0x3042)));
	apply->click();
	QApplication::processEvents();
	check(youtube->height() >= youtube->minimumSizeHint().height() &&
	      events->mapTo(&dialog, QPoint(0, events->height())).y() <= status->mapTo(&dialog, QPoint()).y(),
	      "long review keeps service rows and broadcast selector clear of confirmation text");
	dialog.findChild<QPushButton *>("title-refresh")->click();
	edit->setText("  New   Title  ");
	auto settle = [&] {
		if (!queueTwitch)
			settleTitles();
	};
	auto confirm = [&] {
		apply->click();
		check(!apply->isEnabled(), "double click cannot confirm the review");
		QEventLoop wait;
		QTimer::singleShot(QApplication::doubleClickInterval() + 100, &wait, &QEventLoop::quit);
		wait.exec();
		apply->click();
		settle();
	};
	auto complete = [&](dsk::HttpResponse reply) {
		finish(std::move(reply));
		settle();
	};
	auto press = [&](QAbstractButton *button) {
		button->click();
		settle();
	};
	confirm();
	apply->click();
	check(posts == 2 && sent == QStringList{"www.googleapis.com", "api.twitch.tv"},
	      "batch updates only selected accounts and the chosen YouTube event once");
	if (!finish)
		return;
	complete({204, {}, {}});
	check(status->text().contains("Updated") && status->text().contains("Update failed") && !apply->isEnabled(),
	      "partial results distinguish successes and clear selections");
	const int beforeTwitch = youtubeReads;
	twitch->click();
	confirm();
	check(youtubeReads == beforeTwitch, "Twitch-only confirmation does not query YouTube");
	check(posts == 3 && sent.last() == "api.twitch.tv", "a single title change carries no stale YouTube selection");
	applied = false;
	complete({});
	applied = true;
	check(status->text().contains("Unconfirmed") && posts == 3, "unknown delivery never retries");
	twitch->click();
	changed = true;
	confirm();
	check(posts == 3 && !apply->isEnabled(), "account change during review blocks the write");
	auto *reload = dialog.findChild<QPushButton *>("title-refresh");
	press(reload);
	dialog.findChild<QCheckBox *>("title-kick")->click();
	confirm();
	check(posts == 4 && sent.last() == "api.kick.com", "newly authorized Kick requires reselection");
	complete({204, {}, {}});
	check(status->text().contains("Updated"), "direct update result");
	unavailable = true;
	press(youtube);
	check(!youtube->isChecked() && !apply->isEnabled(), "broadcast list failure blocks submission");
	check(status->text().contains("Could not load"), "503 is not an empty list");
	unavailable = false;
	emptyList = true;
	press(youtube);
	check(status->text().contains("No scheduled"), "successful empty list has its own message");
	emptyList = false;
	press(youtube);
	twitchUnavailable = true;
	press(reload);
	listQuota = true;
	press(youtube);
	check(status->text().contains("Twitch  ·  Could not verify") && status->text().contains("YouTube API limit"),
	      "list quota does not hide an earlier Twitch outage");
	twitchUnavailable = false;
	dsk::TitleSession::expireQuotaForTest();
	press(reload);
	press(youtube);
	check(dsk::TitleSession::quotaLimited() && status->text().contains("API limit"), "429 pauses YouTube");
	const auto beforePause = youtubeReads;
	press(youtube);
	check(youtubeReads == beforePause && twitch->isEnabled(), "quota blocks repeated lists only");
	dsk::TitleSession::expireQuotaForTest();
	listQuota = false;
	twitch->click();
	press(youtube);
	events->setCurrentIndex(2);
	eventChanged = true;
	confirm();
	check(posts == 4 && status->text().contains("Nothing sent") && !apply->isEnabled(),
	      "a visibility change during review cancels the entire batch before posting");
	expired = true;
	vault.saved["ref-saved"] = "expired";
	press(reload);
	check(ytState->text() == "Reconnect needed" && !youtube->isEnabled(), "expired YouTube requires explicit login");
	expired = eventChanged = false;
	vault.saved["ref-saved"] = "reconnected";
	press(reload);
	check(ytState->text() == "Connected" && youtube->isEnabled(), "reconnecting in destination settings restores title access");
	auto selectVideo = [&] {
		press(youtube);
		events->setCurrentIndex(2);
		check(apply->isEnabled(), "video ready for explicit confirmation");
	};
	// Cancel before YouTube's identity lookup starts, then retry without reloading.
	queueTwitch = true;
	twitch->click();
	selectVideo();
	confirm();
	check(reload->text() == "Cancel", "multi-account verification is pending");
	press(reload);
	queueTwitch = false;
	QApplication::processEvents();
	const int readsAfterCancel = youtubeReads;
	press(youtube);
	check(youtube->isChecked() && events->count() == 3 && youtubeReads > readsAfterCancel && posts == 4,
	      "cancelled identity check preserves YouTube listing and ignores late replies");
	press(reload);
	twitch->click();
	selectVideo();
	twitchUnavailable = quota = true;
	confirm();
	check(posts == 4 && status->text().contains("Nothing sent") && status->text().contains("Twitch") &&
	      status->text().contains("retry") && status->text().contains("YouTube API limit"),
	      "preflight lists both Twitch outage and YouTube quota before any write");
	check(!twitch->isEnabled() && !youtube->isEnabled() && dialog.findChild<QCheckBox *>("title-kick")->isEnabled(),
	      "only failed destinations lose verified status");
	twitchUnavailable = quota = false;
	dsk::TitleSession::expireQuotaForTest();
	press(reload);
	check(twitch->isEnabled() && youtube->isEnabled(), "both connections recover on refresh");
	selectVideo();
	holdList = true;
	confirm();
	check(reload->isEnabled() && reload->text() == "Cancel" && lateList, "cancel available during verification");
	press(reload);
	holdList = false;
	lateList({200, R"({"items":[]})", {}});
	check(posts == 4 && status->text().contains("Cancelled"), "cancel ignores late list response");
	auto *deadline = dialog.findChild<QTimer *>("title-deadline");
	selectVideo();
	holdList = true;
	confirm();
	check(deadline && deadline->isActive(), "verification deadline armed");
	QMetaObject::invokeMethod(deadline, "timeout");
	holdList = false;
	lateList({});
	check(posts == 4 && status->text().contains("timed out"), "deadline prevents late writes");
	check(deadline->interval() == 45000, "production deadline is 45 seconds");
	deadline->setInterval(30);
	queueTwitch = true;
	twitch->click();
	confirm();
	check(deadline->isActive() && posts == 4, "verification response queued before UI stall");
	QThread::msleep(60);
	QApplication::processEvents();
	check(posts == 4 && status->text().contains("timed out"), "queued identity cannot start a write after the deadline");
	queueTwitch = false;
	deadline->setInterval(45000);
	for (const auto *phase : {"testStarting", "liveStarting"}) {
		startingState = phase;
		press(reload);
		press(youtube);
		check(events->count() == 2 && events->itemText(1).contains("Starting") &&
		      status->text().contains("cannot be edited"), "starting-only list is visible with refresh instructions");
		const auto flags = events->model()->flags(events->model()->index(1, 0));
		check(!(flags & Qt::ItemIsEnabled) && !(flags & Qt::ItemIsSelectable), "starting event is disabled");
		events->setCurrentIndex(1);
		check(!apply->isEnabled(), "forced starting selection cannot reach confirmation");
	}
	mixedStates = true;
	press(reload);
	press(youtube);
	check(events->count() == 3 && !(events->model()->flags(events->model()->index(2, 0)) & Qt::ItemIsEnabled),
	      "transition overrides a duplicate ready ID across pages");
	events->setCurrentIndex(1);
	check(apply->isEnabled(), "other ready event remains selectable");
	mixedStates = false;
	startingState.clear();
	press(reload);
	selectVideo();
	twitch->click();
	startingState = "liveStarting";
	confirm();
	check(posts == 4 && status->text().contains("Nothing sent"), "starting during confirmation stops all writes");
	startingState.clear();
	quota = true;
	press(reload);
	check(!youtube->isEnabled() && ytState->text() != "Reconnect needed", "quota exhaustion is not a permission failure");
	check(status->text().contains("API limit") && dsk::TitleSession::quotaLimited(), "quota reason displayed");
	const int beforeRetry = youtubeReads;
	const int beforeLoginRetry = logins;
	for (int i = 0; i < 2; ++i) {
		dsk::StreamTitleDialog reopened(nullptr, [&] { return targets; }, access.get(), send);
		check(reopened.findChild<QLabel *>("title-status")->text().contains("API limit"),
		      "new window explains shared quota pause");
	}
	check(logins == beforeLoginRetry && youtubeReads == beforeRetry, "reopening cannot retry saved YouTube during pause");
	press(reload);
	check(youtubeReads == beforeRetry && twitch->isEnabled(), "refresh respects quota pause");
	twitchUnavailable = true;
	press(reload);
	check(status->text().contains("Twitch  ·  Could not verify") && status->text().contains("YouTube API limit") &&
	      !twitch->isEnabled() && dialog.findChild<QCheckBox *>("title-kick")->isEnabled() && youtubeReads == beforeRetry,
	      "Twitch outage and YouTube quota are both visible while Kick stays available");
	twitchUnavailable = false;
	press(reload);
	check(!status->text().contains("Twitch") && status->text().contains("API limit") && twitch->isEnabled(),
	      "only the recovered service warning clears");
	dsk::TitleSession::expireQuotaForTest();
	quota = false;
	denyScope = true;
	press(reload);
	check(ytState->text() == "Reconnect needed" && !youtube->isEnabled() && status->text().contains("Permission"),
	      "explicit scope failure offers reauthorization");
	denyScope = false;
	press(reload);
	check(youtube->isEnabled(), "new grant recovers after permission failure");
	accountUnavailable = true;
	press(reload);
	check(!youtube->isEnabled() && ytState->text() != "Reconnect needed" && status->text().contains("retry"),
	      "503 during YouTube identity lookup offers refresh instead of login");
	accountUnavailable = false;
	press(reload);
	check(youtube->isEnabled(), "saved YouTube recovers on refresh");
	twitchUnavailable = true;
	twitch->click();
	confirm();
	check(posts == 4 && dialog.findChild<QLabel *>("title-state-twitch")->text() == "Not verified" &&
	      status->text().contains("Nothing sent"), "failed verification does not revoke Twitch grant");
	twitchUnavailable = false;
	press(reload);
	check(twitch->isEnabled(), "Twitch recovers with original grant");
	twitch->click();
	selectVideo();
	privacyDuringIdentity = true;
	confirm();
	check(posts == 4 && status->text().contains("Nothing sent"), "verify broadcast after provider checks");
	privacyDuringIdentity = eventChanged = false;
	for (auto *failure : {&videoPublic, &omitPrivacy}) {
		*failure = true;
		twitch->click();
		selectVideo();
		confirm();
		check(posts == 4 && status->text().contains("Nothing sent"), "final privacy mismatch stops all writes");
		*failure = false;
	}
	for (auto *failure : {&videoUnauthorized, &listUnauthorized}) {
		selectVideo();
		*failure = true;
		confirm();
		check(posts == 4 && status->text().contains("Connection expired") && status->text().contains("Nothing sent") &&
		      ytState->text() == "Reconnect needed" && twitch->isEnabled(), "preflight 401 reports expiration and no delivery");
		*failure = false;
		press(reload);
	}
	switchDuringIdentity = true;
	press(reload);
	check(!youtube->isEnabled() && !twitch->isEnabled() && status->text().contains("Reopen"),
	      "ignore late identity response from previous profile");
	profileCurrent = true;
	switchDuringIdentity = false;
	press(reload);
	switchDuringList = true;
	press(youtube);
	check(!youtube->isEnabled() && events->count() == 0 && status->text().contains("Reopen"),
	      "ignore late broadcast list from previous profile");
	switchDuringList = false;
	profileCurrent = true;
	press(reload);
	selectVideo();
	missingTag = true;
	confirm();
	check(posts == 4 && status->text().contains("No titles updated"), "missing version prevents unconditional update");
	missingTag = false;
	selectVideo();
	missing = true;
	confirm();
	check(posts == 4 && status->text().contains("Nothing sent") && !status->text().contains("Unconfirmed"),
	      "missing video before the first write is unambiguously unsent");
	missing = false;
	press(reload);
	selectVideo();
	writeStatus = 401;
	confirm();
	check(posts == 6 && status->text().contains("Connection expired") && ytState->text() == "Reconnect needed" && !youtube->isEnabled() && twitch->isEnabled() &&
	      events->count() == 0, "401 invalidates only expired account and its event");
	press(reload);
	listUnauthorized = true;
	press(youtube);
	check(ytState->text() == "Reconnect needed" && !youtube->isEnabled() && status->text().contains("Connection expired") &&
	      twitch->isEnabled(), "expired list request clears YouTube only");
	listUnauthorized = false;
	press(reload);
	selectVideo();
	const auto previous = targets;
	targets.clear();
	confirm();
	check(posts == 6 && !youtube->isEnabled() && status->text().contains("Reopen"), "removed target blocks old grant");
	targets = previous;
	press(reload);
	selectVideo();
	changeDuringLookup = true;
	confirm();
	check(posts == 6 && status->text().contains("Not sent") && !youtube->isEnabled(),
	      "profile switch during final lookup blocks write");
	check(twitchName->text().isEmpty() && account->count() == 0, "stale profile labels and picker cleared");
	profileCurrent = true;
	changeDuringLookup = false;
	press(reload);
	twitch->click();
	selectVideo();
	writeStatus = 412;
	confirm();
	check(posts == 7 && sent.last() == "www.googleapis.com" && status->text().contains("No titles updated"),
	      "version conflict stops remaining services and never retries");
	twitch->click();
	confirm();
	profileCurrent = false;
	complete({204, {}, {}});
	check(posts == 8 && twitchName->text().isEmpty() && status->text().contains("Updated") &&
	      status->text().contains("Reopen"), "late response retains result without old profile names");
	profileCurrent = true;
	press(reload);
	twitch->click();
	dialog.findChild<QCheckBox *>("title-kick")->click();
	confirm();
	check(posts == 9 && !reload->isEnabled(), "no cancellation once a write has started");
	QMetaObject::invokeMethod(deadline, "timeout");
	complete({204, {}, {}});
	check(posts == 9 && status->text().contains("Kick  ·  Unconfirmed") && status->text().contains("Twitch  ·  Not sent"),
	      "write timeout distinguishes unknown and unsent, ignores late success");
	target.id = "other";
	target.authAccountName = "Second channel";
	targets.append(target);
	expired = false;
	const int lastPosts = posts;
	dsk::StreamTitleDialog multiple(nullptr, [&] { return targets; }, access.get(), send);
	auto *picker = multiple.findChild<QComboBox *>("title-account");
	auto *choice = multiple.findChild<QCheckBox *>("title-youtube");
	check(!picker->isHidden() && !choice->isEnabled(), "multiple accounts must be selected explicitly");
	check(picker->itemText(1) != picker->itemText(2) && picker->itemText(2).contains("Second channel") &&
	      picker->itemData(1) == "saved" && picker->itemData(2) == "other",
	      "same-name registrations show the channel and keep their target IDs");
	picker->setCurrentIndex(1);
	choice->click();
	picker->setCurrentIndex(2);
	check(choice->isEnabled() && !choice->isChecked() &&
	      multiple.findChild<QComboBox *>("title-broadcast")->count() == 0, "changing account invalidates event");
	expired = true;
	dsk::OutputTarget first = targets[0];
	access->reject(first, "access-1");
	vault.saved["ref-saved"] = "expired";
	picker->setCurrentIndex(1);
	settleTitles();
	check(picker->currentData() == "saved" && !choice->isEnabled() &&
	      multiple.findChild<QLabel *>("title-state-youtube")->text() == "Reconnect needed" && posts == lastPosts,
	      "an expired registration stays selected and explains what to do");
	expired = false;
	press(multiple.findChild<QPushButton *>("title-refresh"));
	check(choice->isEnabled() && !choice->isChecked(), "reconnecting in the settings recovers after a refresh");
	picker->setCurrentIndex(2);
	settleTitles();
	targets[0].authAccountName = target.authAccountName;
	multiple.findChild<QPushButton *>("title-refresh")->click();
	check(picker->itemText(1) != picker->itemText(2) && picker->currentData() == "other",
	      "identical registration and channel names remain distinguishable after refresh");
}

void testYouTubeTemplateConfirmation()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget target;
	target.id = QStringLiteral("reuse-confirmation");
	target.platformId = QStringLiteral("youtube");
	target.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	target.oauthRefreshTokenRef = QStringLiteral("test-reference-only");
	target.youtubeDualOutput = true;
	target.encoderGroup = dsk::EncoderGroup::DskHorizontalCanvas;
	dialog.setTarget(target);
	auto *button = dialog.findChild<QPushButton *>(QStringLiteral("dskYouTubeReuseTemplate"));
	check(button && !button->isHidden(), "connected YouTube destinations expose the reuse action");

	QTemporaryDir images;
	const auto validPath = images.filePath(QStringLiteral("preview.png"));
	const auto invalidPath = images.filePath(QStringLiteral("broken.png"));
	QImage image(1280, 720, QImage::Format_RGB32);
	image.fill(Qt::blue);
	check(image.save(validPath), "write a valid PNG thumbnail fixture");
	QFile invalidImage(invalidPath);
	check(invalidImage.open(QIODevice::WriteOnly) && invalidImage.write("invalid PNG") == 11,
	      "write an invalid PNG thumbnail fixture");
	invalidImage.close();
	const auto oversizedPath = images.filePath(QStringLiteral("oversized.png"));
	check(image.save(oversizedPath), "write a PNG for the oversized file fixture");
	QFile oversizedImage(oversizedPath);
	check(oversizedImage.open(QIODevice::ReadWrite) && oversizedImage.resize(dsk::MaxYouTubeThumbnailBytes + 1),
	      "make the PNG one byte larger than the thumbnail limit");
	oversizedImage.close();

	bool inspected = false;
	QTimer::singleShot(0, &dialog, [&] {
		auto *confirmation = qobject_cast<QDialog *>(QApplication::activeModalWidget());
		if (!confirmation || confirmation == &dialog)
			return;
		inspected = true;
		const auto *schedule = confirmation->findChild<QDateTimeEdit *>();
		check(schedule && schedule->dateTime() > QDateTime::currentDateTime() &&
		      schedule->time().second() == 0 && schedule->time().msec() == 0 &&
		      schedule->minimumTime().second() == 0 && schedule->minimumTime().msec() == 0 &&
		      schedule->calendarPopup(), "confirmation lets users choose the scheduled date and time");
		const auto labels = confirmation->findChildren<QLabel *>();
		auto hasLabel = [&labels](const QString &value) {
			return std::any_of(labels.cbegin(), labels.cend(), [&value](const QLabel *label) {
				return label->text() == value;
			});
		};
		const auto *title = confirmation->findChild<QLineEdit *>(QStringLiteral("dskReservationTitle"));
		const auto *visibility = confirmation->findChild<QComboBox *>(QStringLiteral("dskReservationVisibility"));
		const auto *autoStart = confirmation->findChild<QCheckBox *>(QStringLiteral("dskReservationAutoStart"));
		check(title && title->text() == QStringLiteral("Fixture source") &&
		      visibility && visibility->currentData() == QStringLiteral("private") &&
		      autoStart && !autoStart->isEnabled() && !autoStart->isChecked() &&
		      hasLabel(QStringLiteral("Named horizontal key")) && hasLabel(QStringLiteral("Named vertical key")),
		      "dual reservation preview identifies both keys and keeps Auto-start off until vertical setup");
		auto *choose = confirmation->findChild<QPushButton *>(QStringLiteral("dskYouTubeThumbnailChoose"));
		auto *clear = confirmation->findChild<QPushButton *>(QStringLiteral("dskYouTubeThumbnailClear"));
		const auto *preview = confirmation->findChild<QLabel *>(QStringLiteral("dskYouTubeThumbnailPreview"));
		const auto *error = confirmation->findChild<QLabel *>(QStringLiteral("dskYouTubeThumbnailError"));
		check(choose && clear && preview && error, "thumbnail picker is present in the reservation confirmation");
		if (choose && clear && preview && error) {
			const auto selectImage = [choose](const QString &path) {
				bool selected = false;
				QTimer fileChooserAction;
				fileChooserAction.setSingleShot(true);
				QObject::connect(&fileChooserAction, &QTimer::timeout, [&] {
					auto *modal = QApplication::activeModalWidget();
					auto *picker = qobject_cast<QFileDialog *>(modal);
					if (!picker) {
						if (auto *other = qobject_cast<QDialog *>(modal))
							other->reject();
						return;
					}
					QTimer::singleShot(1000, picker, &QDialog::reject);
					const QFileInfo fixture(path);
					picker->setDirectory(fixture.absolutePath());
					if (auto *fileName = picker->findChild<QLineEdit *>(QStringLiteral("fileNameEdit")))
						fileName->setText(fixture.fileName());
					static_cast<QDialog *>(picker)->accept();
					selected = picker->result() == QDialog::Accepted;
				});
				fileChooserAction.start(100);
				choose->click();
				check(selected, "select the fixture through the file chooser");
			};
			selectImage(invalidPath);
			const auto invalidMessage = error->text();
			check(error->isVisible() && preview->isHidden() && clear->isHidden(),
			      "an invalid file shows an error and leaves the thumbnail unset");
			selectImage(validPath);
			check(error->isHidden() && preview->isVisible() && !preview->pixmap().isNull() && clear->isVisible(),
			      "a valid file clears the error and displays its preview");
			const auto selectedPreview = preview->pixmap().cacheKey();
			selectImage(oversizedPath);
			check(error->text().startsWith(invalidMessage) && error->text().size() > invalidMessage.size(),
			      "a failed replacement explicitly explains that the previous image remains selected");
			check(error->isVisible() && preview->isVisible() && preview->pixmap().cacheKey() == selectedPreview,
			      "an oversized replacement leaves the previous valid selection visible");
			clear->click();
			check(error->isHidden() && preview->isHidden() && preview->pixmap().isNull() && clear->isHidden(),
			      "removing the selection clears the thumbnail preview");
		}

		confirmation->reject();
	});
	const dsk::YouTubeTemplatePreview preview{
		QStringLiteral("Fixture source"), QStringLiteral("Named horizontal key"), QStringLiteral("private"), true, false, QStringLiteral("Named vertical key")};
	check(QMetaObject::invokeMethod(&dialog, "confirmYouTubeTemplate", Qt::DirectConnection,
					Q_ARG(dsk::YouTubeTemplatePreview, preview)) && inspected,
	      "cancel closes the preview without creating a broadcast");
	inspected = false;
	QTimer::singleShot(0, &dialog, [&] {
		auto *confirmation = qobject_cast<QDialog *>(QApplication::activeModalWidget());
		if (!confirmation || confirmation == &dialog)
			return;
		const auto *visibility = confirmation->findChild<QComboBox *>(QStringLiteral("dskReservationVisibility"));
		const auto *autoStart = confirmation->findChild<QCheckBox *>(QStringLiteral("dskReservationAutoStart"));
		inspected = visibility && visibility->currentData() == QStringLiteral("private") &&
			    visibility->findData(QStringLiteral("public")) >= 0 && visibility->findData(QStringLiteral("unlisted")) >= 0 &&
			    autoStart && autoStart->isEnabled() && autoStart->isChecked();
		confirmation->reject();
	});
	auto horizontalPreview = preview;
	horizontalPreview.verticalStream.clear();
	check(QMetaObject::invokeMethod(&dialog, "confirmYouTubeTemplate", Qt::DirectConnection,
					Q_ARG(dsk::YouTubeTemplatePreview, horizontalPreview)) && inspected,
	      "horizontal reservation shares the same confirmation and lets the user choose a private manual start");
	for (const auto outcome : {dsk::YouTubeTemplateOutcome::Created, dsk::YouTubeTemplateOutcome::RecoveredReservation,
				   dsk::YouTubeTemplateOutcome::AutoStartUnconfirmed}) {
		bool checkedVerticalNotice = false;
		QTimer::singleShot(0, &dialog, [&] {
			auto *result = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
			if (!result)
				return;
			checkedVerticalNotice = result->informativeText().contains(preview.verticalStream) &&
				(outcome != dsk::YouTubeTemplateOutcome::AutoStartUnconfirmed ||
				 result->text().contains(QStringLiteral("Auto-start could not be verified"))) &&
				result->informativeText().contains(QStringLiteral("before sending")) &&
				result->informativeText().contains(QStringLiteral("horizontal only")) &&
				result->informativeText().contains(QStringLiteral("save the destination"));
			result->reject();
		});
		check(QMetaObject::invokeMethod(&dialog, "showYouTubeTemplateResult", Qt::DirectConnection,
						Q_ARG(dsk::YouTubeTemplateOutcome, outcome),
						Q_ARG(QString, QStringLiteral("oldTest0002")), Q_ARG(QString, preview.verticalStream)) && checkedVerticalNotice,
		      "dual-output result highlights the vertical setup before sending and the risk of horizontal-only startup");
	}
	for (const auto outcome : {dsk::YouTubeTemplateOutcome::RecoveredKeysUnconfirmed,
				   dsk::YouTubeTemplateOutcome::PrivacyMismatch, dsk::YouTubeTemplateOutcome::PrivacyUnconfirmed,
				   dsk::YouTubeTemplateOutcome::VerticalKeyConflict, dsk::YouTubeTemplateOutcome::ExistingReservation}) {
		bool checked = false;
		QTimer::singleShot(0, &dialog, [&] {
			auto *result = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
			if (!result)
				return;
			const bool recovery = outcome == dsk::YouTubeTemplateOutcome::RecoveredKeysUnconfirmed;
			const bool conflict = outcome == dsk::YouTubeTemplateOutcome::VerticalKeyConflict;
			const bool mismatch = outcome == dsk::YouTubeTemplateOutcome::PrivacyMismatch;
			const bool unknown = outcome == dsk::YouTubeTemplateOutcome::PrivacyUnconfirmed;
			const auto buttons = result->buttons();
			const bool canAcknowledge = std::any_of(buttons.cbegin(), buttons.cend(), [](const QAbstractButton *button) {
				return button->text().contains(QStringLiteral("I checked this reservation"));
			});
			checked = !result->informativeText().contains(preview.verticalStream) && canAcknowledge == recovery &&
				  (!mismatch || (result->icon() == QMessageBox::Warning && result->text().contains(QStringLiteral("visibility differs")))) &&
				  (!unknown || (result->icon() == QMessageBox::Warning && result->text().contains(QStringLiteral("did not confirm")))) &&
				  (!recovery || result->text().contains(QStringLiteral("could not be matched"))) &&
				  (!conflict || result->text().contains(QStringLiteral("vertical key")));
			result->reject();
		});
		check(QMetaObject::invokeMethod(&dialog, "showYouTubeTemplateResult", Qt::DirectConnection,
						Q_ARG(dsk::YouTubeTemplateOutcome, outcome),
						Q_ARG(QString, QStringLiteral("oldTest0002")), Q_ARG(QString, preview.verticalStream)) && checked,
		      "unverified results never suggest the editor's vertical key and preserve the recovery action");
	}
	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("ja-JP"));
	for (const auto outcome : {dsk::YouTubeTemplateOutcome::PrivacyMismatch, dsk::YouTubeTemplateOutcome::PrivacyUnconfirmed}) {
		bool checked = false;
		QTimer::singleShot(0, &dialog, [&] {
			auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
			if (!message)
				return;
			const auto expected = outcome == dsk::YouTubeTemplateOutcome::PrivacyMismatch
				? QStringLiteral("公開範囲が指定と異なります") : QStringLiteral("公開範囲を確認できませんでした");
			checked = message->text().contains(expected) && message->text().contains(QStringLiteral("YouTube Studio"));
			message->reject();
		});
		QMetaObject::invokeMethod(&dialog, "showYouTubeTemplateResult", Qt::DirectConnection,
					  Q_ARG(dsk::YouTubeTemplateOutcome, outcome), Q_ARG(QString, QStringLiteral("oldTest0002")),
					  Q_ARG(QString, preview.verticalStream));
		check(checked, "Japanese warnings distinguish altered visibility from a missing confirmation");
	}
	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("en-US"));
	target.youtubeDualOutput = false;
	target.encoderGroup = dsk::EncoderGroup::DskVertical;
	dialog.setTarget(target);
	check(button && button->isHidden(), "vertical-only destinations do not offer horizontal template creation");
}

void testYouTubeStreamSelectionAfterLogin()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = QStringLiteral("youtube-stream-selection");
	input.name = QStringLiteral("New Target");
	input.platformId = QStringLiteral("youtube");
	input.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	input.serverUrl = QStringLiteral("rtmp://a.rtmp.youtube.com/live2");
	dialog.setTarget(input);

	auto *connector = dialog.findChild<dsk::OAuthConnector *>();
	check(connector != nullptr, "YouTube stream selection test finds the OAuth connector");
	if (!connector)
		return;

	dsk::OAuthConnectionResult result;
	result.authMode = dsk::TargetAuthMode::YouTubeOAuth;
	result.accountName = QStringLiteral("YouTube");
	result.refreshToken = QStringLiteral("refresh-token");
	result.youtubeStreams = {
		{QStringLiteral("first-id"), QStringLiteral("Main stream"),
		 QStringLiteral("rtmps://a.rtmps.youtube.com/live2"), QStringLiteral("secret-first-key"),
		 QStringLiteral("inactive")},
		{QStringLiteral("second-id"), QStringLiteral("Backup stream"),
		 QStringLiteral("rtmp://b.rtmp.youtube.com/live2"), QStringLiteral("secret-second-key"),
		 QStringLiteral("active")},
	};
	check(QMetaObject::invokeMethod(connector, "finished", Qt::DirectConnection,
					Q_ARG(dsk::OAuthConnectionResult, result)),
	      "YouTube OAuth result reaches the target editor");
	auto *connectButton = dialog.findChild<QPushButton *>(QStringLiteral("dskConnectOAuth"));
	check(connectButton && connectButton->text() == "Disconnect",
	      "connected YouTube login turns the single connection button into Disconnect");

	auto *streamSelector = dialog.findChild<QComboBox *>(QStringLiteral("dskYouTubeStream"));
	check(streamSelector != nullptr, "YouTube login exposes a named stream selector");
	check(streamSelector && !streamSelector->isHidden(), "YouTube OAuth shows the stream selector");
	check(streamSelector && streamSelector->count() == 3,
	      "YouTube stream selector contains manual entry and all reusable streams");
	if (!streamSelector)
		return;
	for (int i = 0; i < streamSelector->count(); ++i) {
		check(!streamSelector->itemText(i).contains(QStringLiteral("secret-first-key")) &&
			      !streamSelector->itemText(i).contains(QStringLiteral("secret-second-key")),
		      "YouTube stream selector never displays stream keys");
	}
	check(streamSelector->currentIndex() == 1, "a fresh YouTube login selects the first reusable stream");

	streamSelector->setCurrentIndex(2);
	dsk::OutputTarget selected;
	dialog.fillTarget(selected);
	check(selected.serverUrl == QStringLiteral("rtmp://b.rtmp.youtube.com/live2"),
	      "selecting a YouTube stream applies its ingestion server");
	check(selected.streamKey == QStringLiteral("secret-second-key"),
	      "selecting a YouTube stream applies its stream key");

	input.streamKey = QStringLiteral("existing-manual-key");
	dialog.setTarget(input);
	check(QMetaObject::invokeMethod(connector, "finished", Qt::DirectConnection,
					Q_ARG(dsk::OAuthConnectionResult, result)),
	      "a second YouTube OAuth result reaches the target editor");
	dialog.fillTarget(selected);
	check(streamSelector->currentIndex() == 0,
	      "a non-matching saved YouTube key keeps manual selection after reconnect");
	check(selected.streamKey.isEmpty() && selected.authCredentialRef.isEmpty() && !dialog.validateForSave(),
	      "interactive reconnect requires a new choice when the previous key is absent");
	streamSelector->setCurrentIndex(1);
	check(dialog.acceptedTarget().streamKey == result.youtubeStreams.first().streamKey,
	      "the newly selected account stream replaces the old key");
	input.streamKey.clear();
	input.authCredentialRef = QStringLiteral("fixture-not-a-credential");
	dialog.setTarget(input);
	QMetaObject::invokeMethod(connector, "finished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, result));
	check(dialog.acceptedTarget().authCredentialRef.isEmpty() && !dialog.validateForSave(),
	      "a reference alone never establishes ownership after interactive login");
	input.authCredentialRef.clear();
	input.streamKey = result.youtubeStreams.first().streamKey;
	dialog.setTarget(input);
	QMetaObject::invokeMethod(connector, "finished", Qt::DirectConnection, Q_ARG(dsk::OAuthConnectionResult, result));
	check(streamSelector->currentIndex() == 1 && dialog.acceptedTarget().streamKey == input.streamKey,
	      "an existing key verified by the same login is retained");
}

void testKickPublisherOAuthUiAndMigration()
{
	dsk::PlatformPresetRegistry platforms;
	dsk::TargetEditDialog dialog(platforms);
	dsk::OutputTarget input;
	input.id = QStringLiteral("publisher-kick");
	input.name = QStringLiteral("Kick");
	input.platformId = QStringLiteral("kick");
	input.authMode = dsk::TargetAuthMode::KickOAuth;
	input.authAccountName = QStringLiteral("kick-user");
	input.authCredentialRef = QStringLiteral("DSK Multistream/stream-key/publisher-kick");
	input.oauthClientId = QStringLiteral("legacy-user-client-id");
	input.oauthClientSecret = QStringLiteral("legacy-user-secret");
	input.oauthRefreshToken = QStringLiteral("legacy-refresh-token");
	input.serverUrl = QStringLiteral("rtmps://stream.kick.com/1234567890");
	input.streamKey = QStringLiteral("saved-kick-stream-key");

	dialog.setTarget(input);
	auto *clientId = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientId"));
	auto *clientSecret = dialog.findChild<QLineEdit *>(QStringLiteral("dskOAuthClientSecret"));
	auto *connectButton = dialog.findChild<QPushButton *>(QStringLiteral("dskConnectOAuth"));
	check(clientId && clientId->isHidden(), "Kick publisher login hides the user Client ID field");
	check(clientSecret && clientSecret->isHidden(), "Kick publisher login hides the user Client Secret field");
	check(connectButton && connectButton->isEnabled() && connectButton->text() == "Reconnect",
	      "Kick connected before titles used it asks for one reconnect");
	check(dialog.findChild<QPushButton *>(QStringLiteral("dskDisconnectOAuth")) == nullptr,
	      "Kick login does not add a second connection button");

	dsk::OutputTarget accepted;
	dialog.fillTarget(accepted);
	check(accepted.authMode == dsk::TargetAuthMode::KickOAuth, "Kick publisher login preserves auth mode");
	check(accepted.authAccountName == input.authAccountName, "Kick publisher login preserves the account label");
	check(accepted.oauthClientId.isEmpty() && accepted.oauthClientSecret.isEmpty() &&
		      accepted.oauthRefreshToken.isEmpty(),
	      "Kick publisher login removes obsolete desktop OAuth credentials");
	check(accepted.streamKey == input.streamKey, "Kick publisher login preserves the retrieved stream key");

	auto *connector = dialog.findChild<dsk::OAuthConnector *>();
	check(connector != nullptr, "the destination editor owns the account connector");
	if (!connector)
		return;
	dsk::OAuthConnectionResult login;
	login.authMode = input.authMode;
	login.accountName = "new-account";
	login.streamKey = "new-key";
	login.refreshToken = "new-refresh";
	emit connector->finished(login);
	dialog.fillTarget(accepted);
	check(accepted.oauthRefreshToken == "new-refresh" && accepted.authAccountName == "new-account" &&
	      accepted.oauthClientId.isEmpty() && connectButton->text() == "Disconnect",
	      "reconnecting Kick saves the connection for titles");

	input.oauthClientId.clear();
	input.oauthClientSecret.clear();
	input.oauthClientSecretRef.clear();
	input.oauthRefreshToken.clear();
	input.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/" + input.id;
	dialog.setTarget(input);
	dialog.fillTarget(accepted);
	check(connectButton->text() == "Disconnect" && accepted.oauthRefreshTokenRef == input.oauthRefreshTokenRef,
	      "editing a connected Kick destination keeps its title connection");
	login.refreshToken.clear();
	emit connector->finished(login);
	dialog.fillTarget(accepted);
	check(accepted.oauthRefreshTokenRef.isEmpty() && connectButton->text() == "Reconnect",
	      "a Kick login without a renewable connection never keeps the previous account's");
	dialog.setTarget(input);

	connectButton->click();
	dialog.fillTarget(accepted);
	check(accepted.authAccountName.isEmpty(), "Kick Disconnect clears the saved account label");
	check(accepted.authCredentialRef.isEmpty(), "Kick Disconnect clears the stream key reference");
	check(accepted.oauthRefreshTokenRef.isEmpty(), "Kick Disconnect clears the title connection");
	check(accepted.streamKey.isEmpty(), "Kick Disconnect clears the stream key");
	check(connectButton->text() == "Connect", "Kick Disconnect returns the same button to Connect");
}

void testOfficialKickBadgeAsset()
{
	const QImage image(QStringLiteral("data/ui/kick-icon-green.png"));
	check(!image.isNull(), "official Kick badge asset is readable");
	check(image.hasAlphaChannel(), "official Kick badge preserves its transparent background");

	int greenPixelCount = 0;
	int opaqueNonGreenPixelCount = 0;
	for (int y = 0; y < image.height(); ++y) {
		for (int x = 0; x < image.width(); ++x) {
			const QColor pixel = image.pixelColor(x, y);
			if (pixel.alpha() < 200)
				continue;
			if (pixel.green() >= 230 && pixel.red() <= 100 && pixel.blue() <= 100)
				++greenPixelCount;
			else
				++opaqueNonGreenPixelCount;
		}
	}
	check(greenPixelCount > 1000, "official Kick badge contains the expected green mark");
	check(opaqueNonGreenPixelCount == 0,
	      "official Kick badge remains unmodified and contains no recolored opaque pixels");

	const QByteArray previewPath = qgetenv("DSK_UI_PREVIEW_PATH");
	if (!previewPath.isEmpty())
		check(image.save(QString::fromLocal8Bit(previewPath)), "official Kick preview can be saved");
}

} // namespace

int main(int argc, char **argv)
{
	QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
	QApplication app(argc, argv);
	dsk::TitleSession::setRetryStepForTest(0);
	qputenv("DSK_UI_TEST_LOCALE", QByteArrayLiteral("en-US"));

	const auto run = [](const char *name, auto test) {
		std::cerr << "RUN: " << name << '\n';
		test();
		std::cerr << "DONE: " << name << '\n';
	};
	run("title token recovery", testTitleAccess);
	run("standalone titles", testStandaloneTitles);
	run("Kick account retry", testKickTitleRecovery);
	run("title write outcomes", testTitleWriteOutcomes);
	run("title dialog height", testTitleDialogHeight);
	run("linked categories", testLinkedGenres);
	run("stream title changes", testStreamTitleDialog);
	run("target add defaults", testTargetEditDialogAddDefaults);
	run("row buttons under an OBS theme", testRowButtonsIgnoreThemeHeight);
	run("canvas toolbar actual geometry", testCanvasToolbarActualWidgetGeometry);
	run("independent canvas output selection", testIndependentCanvasOutputSelection);
	run("target localization and advanced settings", testTargetEditDialogLocalizationAndAdvancedSettings);
	run("clear vertical preview selection", testListSelectionCanBeClearedForPreviewBackgroundClick);
	run("scene routing hidden by default", testSceneRoutingControlsAreHiddenByDefault);
	run("custom server preservation", testTargetEditDialogPreservesCustomServerAcrossPlatformChange);
	run("target round trips", testTargetEditDialogRoundTrips);
	run("clear unused OAuth secrets", testTargetEditDialogClearsUnusedOAuthSecrets);
	run("repeated dialog use", testTargetEditDialogRepeatedUse);
	run("accept caches result", testTargetEditDialogAcceptCachesResult);
	run("save validation", testTargetEditDialogValidatesBeforeSave);
	run("OAuth JSON extraction", testTargetEditDialogOAuthJsonExtraction);
	run("client change invalidates login", testTargetEditDialogClientChangeInvalidatesOldLogin);
	run("saved stream key reference", testTargetEditDialogKeepsSavedStreamKeyReference);
	run("scrollable form", testTargetEditDialogUsesScrollableForm);
	run("refresh rows hide before deferred delete", testRefreshRowsHideBeforeDeferredDelete);
	run("unsupported OAuth mode", testOAuthConnectorRejectsUnsupportedMode);
	run("OAuth interactive timeout", testOAuthConnectorAllowsInteractiveVerificationTime);
	run("Twitch publisher OAuth UI", testTwitchPublisherOAuthUiAndMigration);
	run("Kick publisher OAuth UI", testKickPublisherOAuthUiAndMigration);
	run("official Kick badge asset", testOfficialKickBadgeAsset);
	run("YouTube bundled OAuth UI", testYouTubeBundledOAuthUi);
	run("YouTube OAuth data-use disclosure", testYouTubeOAuthExplainsDataUseWithoutExtraConsentGate);
	run("YouTube stream selection", testYouTubeStreamSelectionAfterLogin);
	run("login start policy", testLoginStartPolicy);
	run("YouTube dual output selection", testYouTubeDualOutput);
	run("Saved YouTube stream refresh", testSavedYouTubeStreamRefresh);
	run("YouTube template confirmation", testYouTubeTemplateConfirmation);
	const YouTubeReservationFixture reservations;
	run("YouTube reservation editor lock", [&] { reservations.testEditorLock(); });
	run("YouTube template request flow", [&] { reservations.testRequestFlow(); });
	run("YouTube start safety", [&] {
		reservations.testStartChecks();
		reservations.testRecoveryOwnership();
	});
	run("YouTube manual start and recovery", [&] { reservations.testManualStart(); });

	if (failures > 0) {
		std::cerr << failures << " UI smoke test checks failed.\n";
		return 1;
	}

	std::cout << "All UI smoke tests passed.\n";
	return 0;
}
