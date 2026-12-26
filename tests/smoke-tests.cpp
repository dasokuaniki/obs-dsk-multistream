#include "core/encoder-profile-manager.hpp"
#include "core/experimental-features.hpp"
#include "core/comment-viewer-contract.hpp"
#include "core/comment-viewer-integration-policy.hpp"
#include "core/layout-manager.hpp"
#include "core/log-redaction.hpp"
#include "core/oauth-provider.hpp"
#include "core/output-signal-policy.hpp"
#include "core/output-runtime-status.hpp"
#include "core/output-target.hpp"
#include "core/platform-preset-registry.hpp"
#include "core/secret-store.hpp"
#include "core/settings-codec.hpp"
#include "core/vertical-layout-geometry.hpp"
#include "core/youtube-api-warning.hpp"
#include "core/youtube-broadcast-selector.hpp"
#include "core/youtube-archive-rotation.hpp"
#include "core/youtube-stream-options.hpp"
#include "core/youtube-start-reservation.hpp"
#include "ui/stream-controls-state.hpp"
#include "core/stable-id-order.hpp"
#include "ui/vertical-source-icon.hpp"
#include "ui/visible-refresh-gate.hpp"
#include "ui/vertical-layout-metrics.hpp"
#include "ui/vertical-toolbar-layout.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtGlobal>
#include <QUuid>

#include <iostream>
#include <limits>

namespace {

int failures = 0;

static_assert(dsk::VerticalPreviewMinimumWidth == 110);
static_assert(dsk::VerticalPreviewMinimumHeight == 195);
static_assert(dsk::VerticalPreviewMinimumHeight * 9 == dsk::VerticalPreviewMinimumWidth * 16 - 5,
	      "vertical preview minimum should remain approximately 9:16");
static_assert(dsk::VerticalToolbarCompactWidth == 280);

void check(bool condition, const char *message)
{
	if (!condition) {
		std::cerr << "FAIL: " << message << '\n';
		++failures;
	}
}

QSet<QString> localeKeys(const QString &path)
{
	QFile file(path);
	check(file.open(QIODevice::ReadOnly), qPrintable(QString("open locale %1").arg(path)));

	QSet<QString> keys;
	while (!file.atEnd()) {
		const QString line = QString::fromUtf8(file.readLine()).trimmed();
		if (line.isEmpty() || line.startsWith('#'))
			continue;

		const int equals = line.indexOf('=');
		check(equals > 0, qPrintable(QString("valid locale line in %1").arg(path)));
		if (equals <= 0)
			continue;

		const QString key = line.left(equals);
		check(!keys.contains(key), qPrintable(QString("duplicate locale key %1").arg(key)));
		keys.insert(key);
	}
	return keys;
}

void testObsProgramSharing()
{
	using namespace dsk;
	OutputTarget target;
	EncoderProfile profile;
	ObsStreamVideo native{QStringLiteral("h264"), QStringLiteral("obs_nvenc_h264_tex"),
			      QStringLiteral("CBR"), 1920, 1080, 6000, 2};
	auto matches = [&] { return compatibleObsStreamVideo(target, profile, native); };
	check(matches(), "OBS Main follows the live H.264 encoder in automatic mode");
	target.youtubeDualOutput = true;
	target.audioBitrateKbps = 192;
	check(matches(), "paired horizontal can share OBS video independently of audio");
	target.encoderGroup = EncoderGroup::DskVertical;
	check(!matches(), "never send OBS Main to a vertical destination");
	target.encoderGroup = EncoderGroup::DskHorizontalCanvas;
	check(!matches(), "never replace the separate horizontal composition");
	target.encoderGroup = EncoderGroup::DskHorizontal;
	target.youtubeDualOutput = false;
	for (auto mode : {TargetSceneMode::FixedScene, TargetSceneMode::LinkedScene}) {
		target.sceneMode = mode;
		check(!matches(), "separate OBS scene cannot fall through to program");
	}
	target.sceneMode = TargetSceneMode::FollowObs;
	target.useSharedEncoder = false;
	check(!matches(), "unshared output never borrows OBS video");
	target.useSharedEncoder = true;
	target.videoEncoderId = QStringLiteral("obs_x264");
	check(!matches(), "explicit encoder selection is honored");
	target.videoEncoderId = native.encoderId;
	check(matches(), "matching explicit encoder can share");
	const auto compatible = native;
	native.codec = QStringLiteral("hevc");
	check(!matches(), "HEVC is not an H.264 fallback");
	native = compatible;
	native.width = 1280;
	check(!matches(), "scaled output mismatch");
	native = compatible;
	native.height = 720;
	check(!matches(), "height mismatch");
	native = compatible;
	native.bitrate = 4500;
	check(!matches(), "bitrate mismatch");
	native = compatible;
	native.rateControl = QStringLiteral("VBR");
	check(!matches(), "VBR is not interchangeable with CBR");
	native = compatible;
	native.keyframeSeconds = 0;
	check(!matches(), "unknown keyframe interval cannot satisfy an explicit interval");
}

void testOutputTargetHelpers()
{
	using namespace dsk;

	check(encoderGroupToString(EncoderGroup::DskHorizontal) == "dsk-horizontal", "horizontal encoder group string");
	check(encoderGroupToString(EncoderGroup::DskVertical) == "dsk-vertical", "vertical encoder group string");
	check(encoderGroupFromString("obs-main") == EncoderGroup::DskHorizontal,
	      "legacy OBS Main encoder group migrates to horizontal");
	check(encoderGroupFromString("dsk-vertical") == EncoderGroup::DskVertical, "vertical encoder group parse");
	check(encoderGroupFromString("unknown") == EncoderGroup::DskHorizontal, "unknown encoder group defaults horizontal");
	check(targetAuthModeToString(TargetAuthMode::ManualRtmp) == "manual-rtmp", "manual auth mode string");
	check(targetAuthModeToString(TargetAuthMode::TwitchOAuth) == "twitch-oauth", "Twitch auth mode string");
	check(targetAuthModeToString(TargetAuthMode::YouTubeOAuth) == "youtube-oauth", "YouTube auth mode string");
	check(targetAuthModeToString(TargetAuthMode::KickOAuth) == "kick-oauth", "Kick auth mode string");
	check(targetAuthModeFromString("twitch-oauth") == TargetAuthMode::TwitchOAuth, "Twitch auth mode parse");
	check(targetAuthModeFromString("youtube-oauth") == TargetAuthMode::YouTubeOAuth, "YouTube auth mode parse");
	check(targetAuthModeFromString("kick-oauth") == TargetAuthMode::KickOAuth, "Kick auth mode parse");
	check(targetAuthModeFromString("bad") == TargetAuthMode::ManualRtmp, "unknown auth mode defaults manual");
	check(platformSupportsAuthMode("twitch", TargetAuthMode::TwitchOAuth), "Twitch supports Twitch OAuth");
	check(platformSupportsAuthMode("youtube", TargetAuthMode::YouTubeOAuth), "YouTube supports YouTube OAuth");
	check(platformSupportsAuthMode("kick", TargetAuthMode::KickOAuth), "Kick supports Kick OAuth");
	check(!platformSupportsAuthMode("kick", TargetAuthMode::TwitchOAuth), "Kick does not support Twitch OAuth");
	check(youtubeBroadcastModeToString(YouTubeBroadcastMode::Normal) == "normal",
	      "normal YouTube broadcast mode string");
	check(youtubeBroadcastModeToString(YouTubeBroadcastMode::ArchiveRotation) == "archive-rotation",
	      "archive rotation YouTube broadcast mode string");
	check(youtubeBroadcastModeFromString("archive-rotation") == YouTubeBroadcastMode::ArchiveRotation,
	      "archive rotation YouTube broadcast mode parse");
	check(youtubeBroadcastModeDisplayName(YouTubeBroadcastMode::ArchiveRotation) == "Archive rotation",
	      "archive rotation display name stays compact for narrow OBS docks");
	check(youtubeBroadcastModeFromString("unknown") == YouTubeBroadcastMode::Normal,
	      "unknown YouTube broadcast mode defaults normal");

	OutputTarget legacyTwitch;
	legacyTwitch.authMode = TargetAuthMode::TwitchOAuth;
	legacyTwitch.authAccountName = QStringLiteral("saved-channel");
	legacyTwitch.authCredentialRef = QStringLiteral("DSK Multistream/stream-key/saved");
	legacyTwitch.oauthClientId = QStringLiteral("legacy-client-id");
	legacyTwitch.oauthClientSecret = QStringLiteral("legacy-client-secret");
	legacyTwitch.oauthClientSecretRef = QStringLiteral("DSK Multistream/oauth-client-secret/saved");
	legacyTwitch.oauthRefreshToken = QStringLiteral("legacy-refresh-token");
	legacyTwitch.oauthRefreshTokenRef = QStringLiteral("DSK Multistream/oauth-refresh-token/saved");
	check(migratePublisherManagedOAuthCredentials(legacyTwitch),
	      "publisher-managed Twitch login reports legacy credential migration");
	check(legacyTwitch.oauthClientId.isEmpty() && legacyTwitch.oauthClientSecret.isEmpty() &&
		      legacyTwitch.oauthClientSecretRef.isEmpty() && legacyTwitch.oauthRefreshToken.isEmpty() &&
		      legacyTwitch.oauthRefreshTokenRef.isEmpty(),
	      "publisher-managed Twitch login clears obsolete OAuth client credentials");
	check(legacyTwitch.authAccountName == "saved-channel" &&
		      legacyTwitch.authCredentialRef == "DSK Multistream/stream-key/saved",
	      "publisher-managed Twitch migration preserves account and stream key reference");
	check(!migratePublisherManagedOAuthCredentials(legacyTwitch),
	      "publisher-managed Twitch credential migration is idempotent");

	OutputTarget legacyKick;
	legacyKick.authMode = TargetAuthMode::KickOAuth;
	legacyKick.authAccountName = QStringLiteral("kick-channel");
	legacyKick.authCredentialRef = QStringLiteral("DSK Multistream/stream-key/kick");
	legacyKick.oauthClientId = QStringLiteral("legacy-kick-client");
	legacyKick.oauthClientSecret = QStringLiteral("legacy-kick-secret");
	legacyKick.oauthRefreshToken = QStringLiteral("legacy-kick-refresh");
	check(migratePublisherManagedOAuthCredentials(legacyKick),
	      "publisher-managed Kick login reports legacy credential migration");
	check(legacyKick.oauthClientId.isEmpty() && legacyKick.oauthClientSecret.isEmpty() &&
		      legacyKick.oauthRefreshToken.isEmpty(),
	      "publisher-managed Kick login clears obsolete OAuth credentials");
	check(legacyKick.authAccountName == "kick-channel" &&
		      legacyKick.authCredentialRef == "DSK Multistream/stream-key/kick",
	      "publisher-managed Kick migration preserves account and stream key reference");

	OutputTarget currentKick = legacyKick;
	currentKick.oauthRefreshTokenRef = QStringLiteral("DSK Multistream/oauth-refresh-token/kick");
	check(!migratePublisherManagedOAuthCredentials(currentKick) &&
		      currentKick.oauthRefreshTokenRef == "DSK Multistream/oauth-refresh-token/kick",
	      "a connection made through the relay is kept for titles");

	OutputTarget youtubeCredentials;
	youtubeCredentials.authMode = TargetAuthMode::YouTubeOAuth;
	youtubeCredentials.oauthClientId = QStringLiteral("youtube-client");
	check(!migratePublisherManagedOAuthCredentials(youtubeCredentials) &&
		      youtubeCredentials.oauthClientId == "youtube-client",
	      "publisher-managed Twitch migration leaves YouTube credentials unchanged");

	check(maskedKey("").isEmpty(), "empty stream key stays empty");
	check(maskedKey("abcdefgh") == "********", "short stream key is fully masked");
	check(maskedKey("abcd1234wxyz") == "********", "long stream key is fully masked");
	check(!newTargetId().isEmpty(), "new target id is populated");

	OutputTarget valid;
	valid.id = "valid";
	valid.serverUrl = "rtmps://example.test/live";
	valid.streamKey = "secret-key";
	QString error;
	check(validateOutputTargetConfig(valid, &error), "valid RTMPS target passes validation");
	check(error.isEmpty(), "valid target has no validation error");
	QByteArray line("[rtmp stream: 'x'] Connecting to RTMP URL RTMPS://a.test/live?key=s3cret&b=2...\nConnection to rtmp://b.test/live?key=other (1.2.3.4) successful");
	check(hideRtmpUrlParams(line) &&
		      line == "[rtmp stream: 'x'] Connecting to RTMP URL RTMPS://a.test/live?<hidden>\nConnection to rtmp://b.test/live?<hidden> (1.2.3.4) successful",
	      "secret RTMP URL parts are hidden from the log");
	line = "Connecting to RTMP URL rtmp://a.test/live... ready? https://a.test/?page=1";
	const QByteArray plain = line;
	check(!hideRtmpUrlParams(line) && line == plain, "other log lines stay unchanged");

	OutputTarget http = valid;
	http.serverUrl = "https://example.test/live";
	check(!validateOutputTargetConfig(http, &error), "HTTP target fails validation");
	check(error.contains("rtmp://"), "HTTP validation error names RTMP requirement");

	OutputTarget missingHost = valid;
	missingHost.serverUrl = "rtmp:///live";
	check(!validateOutputTargetConfig(missingHost, &error), "RTMP target without a host fails validation");
	check(error.contains("host"), "missing host validation error names host requirement");

	OutputTarget legacyTikTok = valid;
	legacyTikTok.platformId = "tiktok";
	legacyTikTok.serverUrl = "rtmp://push.tiktokcdn.com/live";
	check(!validateOutputTargetConfig(legacyTikTok, &error), "legacy generic TikTok URL fails validation");
	check(error == "The legacy generic RTMP URL cannot be used. Paste the server URL issued for this stream.",
	      "legacy generic TikTok URL explains how to get the correct server");
	legacyTikTok.serverUrl = "rtmps://live.tiktok.example/live";
	check(validateOutputTargetConfig(legacyTikTok, &error), "TikTok accepts a server supplied by LIVE setup");
	check(error.isEmpty(), "valid TikTok server has no validation error");

	OutputTarget emptyKey = valid;
	emptyKey.streamKey = " ";
	check(!validateOutputTargetConfig(emptyKey, &error), "empty stream key fails validation");
	check(error == "Stream key is empty.", "empty stream key error");

	OutputTarget youtubeOAuthWithoutSavedKey = emptyKey;
	youtubeOAuthWithoutSavedKey.platformId = QStringLiteral("youtube");
	youtubeOAuthWithoutSavedKey.authMode = TargetAuthMode::YouTubeOAuth;
	check(!validateOutputTargetConfig(youtubeOAuthWithoutSavedKey, &error), "YouTube OAuth rejects unrelated servers");
	youtubeOAuthWithoutSavedKey.serverUrl = "rtmps://a.rtmps.youtube.com/live2";
	check(validateOutputTargetConfig(youtubeOAuthWithoutSavedKey, &error),
	      "YouTube OAuth target can resolve its selected broadcast key at start time");
	check(error.isEmpty(), "YouTube OAuth target without a saved key has no validation error");

	OutputTarget savedKey = emptyKey;
	savedKey.authCredentialRef = "DSK Multistream/stream-key/saved";
	check(validateOutputTargetConfig(savedKey, &error), "saved stream key reference passes validation");
	check(error.isEmpty(), "saved stream key reference has no validation error");

	OutputTarget dual = youtubeOAuthWithoutSavedKey;
	dual.encoderGroup = EncoderGroup::DskHorizontalCanvas;
	dual.youtubeDualOutput = true;
	dual.oauthRefreshToken = QStringLiteral("test-refresh");
	dual.serverUrl = QStringLiteral("rtmps://a.rtmps.youtube.com:443/live2");
	dual.youtubeVerticalServer = dual.serverUrl;
	dual.streamKey = QStringLiteral("horizontal-fixture");
	dual.youtubeVerticalKey = QStringLiteral("vertical-fixture");
	check(validateOutputTargetConfig(dual, &error), "dual YouTube accepts distinct keys from one login");
	dual.encoderGroup = EncoderGroup::DskHorizontal;
	check(validateOutputTargetConfig(dual, &error), "dual YouTube also accepts the shared OBS Main route");
	auto mainOnly = dual;
	mainOnly.youtubeDualOutput = false;
	mainOnly.youtubeVerticalKey.clear();
	mainOnly.youtubeVerticalKeyRef = QStringLiteral("saved-vertical-ref");
	mainOnly.streamKey.clear();
	mainOnly.authCredentialRef = QStringLiteral("saved-horizontal-ref");
	check(usesSavedYouTubeHorizontalOutput(mainOnly) && !usesSavedYouTubeVerticalOutput(mainOnly) &&
	      validateOutputTargetConfig(mainOnly, &error) && wantsObsProgramEncoder(mainOnly),
	      "paired horizontal-only OBS Main keeps the selected key and Studio start while sharing video");
	mainOnly.authCredentialRef.clear();
	check(!validateOutputTargetConfig(mainOnly, &error), "paired OBS Main never falls back to a different key");
	mainOnly.youtubeBroadcastMode = YouTubeBroadcastMode::ArchiveRotation;
	check(!usesSavedYouTubeHorizontalOutput(mainOnly), "archive rotation keeps its API flow");
	mainOnly.youtubeBroadcastMode = YouTubeBroadcastMode::Normal;
	mainOnly.youtubeVerticalKeyRef.clear();
	check(!usesSavedYouTubeHorizontalOutput(mainOnly), "unpaired OBS Main keeps its API flow");
	const auto savedShared = outputTargetFromJson(outputTargetToJson(dual));
	check(savedShared.youtubeDualOutput && savedShared.encoderGroup == EncoderGroup::DskHorizontal &&
	      savedShared.useSharedEncoder, "saving a dual destination retains its shared horizontal route");
	dual.encoderGroup = EncoderGroup::DskHorizontalCanvas;
	const auto savedCanvas = outputTargetFromJson(outputTargetToJson(dual));
	check(savedCanvas.youtubeDualOutput && savedCanvas.encoderGroup == EncoderGroup::DskHorizontalCanvas,
	      "saved dual destinations retain the original dedicated horizontal canvas");
	dual.encoderGroup = EncoderGroup::DskVertical;
	check(!validateOutputTargetConfig(dual, &error), "dual YouTube rejects a vertical source for its horizontal leg");
	dual.encoderGroup = EncoderGroup::DskHorizontal;
	dual.youtubeVerticalKey = dual.streamKey;
	check(!validateOutputTargetConfig(dual, &error), "dual YouTube rejects matching keys");
	dual.youtubeVerticalKey = QStringLiteral("vertical-fixture");
	dual.youtubeVerticalServer = QStringLiteral("rtmps://example.com/live2");
	check(!validateOutputTargetConfig(dual, &error), "dual YouTube rejects a non-YouTube ingest");
	dual.youtubeVerticalServer = dual.serverUrl;
	dual.youtubeBroadcastMode = YouTubeBroadcastMode::ArchiveRotation;
	check(!validateOutputTargetConfig(dual, &error), "dual YouTube rejects archive rotation");

	TargetRuntimeStatus horizontalStatus;
	horizontalStatus.transport = TransportState::Active;
	horizontalStatus.totalFrames = 50;
	TargetRuntimeStatus verticalStatus;
	verticalStatus.transport = TransportState::Active;
	verticalStatus.totalFrames = 60;
	check(youtubeFeedSending(TransportState::Active) && youtubeFeedSending(TransportState::Connected) &&
	      !youtubeFeedSending(TransportState::Starting) && !youtubeFeedSending(TransportState::Reconnecting) &&
	      !youtubeFeedSending(TransportState::Failed) && !youtubeFeedSending(TransportState::Stopping) &&
	      !youtubeFeedSending(TransportState::Idle), "only connected feeds can accept a Studio refresh");
	const auto both = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(both.transport == TransportState::Active && both.totalFrames == 110 &&
	      both.platform == PlatformLiveState::RtmpSignalOnly, "dual YouTube reports both feeds without assuming manual start");
	horizontalStatus.platform = PlatformLiveState::RtmpSignalOnly;
	horizontalStatus.platformMessage = youtubeAutoStartEnabledText();
	const auto automaticDual = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(hasStudioBroadcastStatus(automaticDual) && runtimeStatusDetail(dual, automaticDual) == youtubeAutoStartEnabledText(),
	      "a late transport notification must preserve the dual auto-start guidance");
	horizontalStatus.platformMessage = youtubeStudioCheckText();
	const auto unverifiedDual = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(runtimePlatformIsWarning(unverifiedDual.platform) && runtimeTransportIsRunning(unverifiedDual) &&
	      runtimeStatusDetail(dual, unverifiedDual) == youtubeStudioCheckText(),
	      "an unavailable Studio status remains visible while both feeds keep sending");
	horizontalStatus.platform = PlatformLiveState::AuthExpired;
	horizontalStatus.platformMessage = QStringLiteral("YouTube preparing - reconnect login");
	const auto expiredDual = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(expiredDual.platform == PlatformLiveState::AuthExpired && runtimePlatformIsWarning(expiredDual.platform) &&
	      runtimeStatusDetail(dual, expiredDual) == horizontalStatus.platformMessage &&
	      expiredDual.transportMessage.contains(QStringLiteral("9:16:")),
	      "both sending feeds retain the login warning alongside their transport details");
	horizontalStatus.platform = PlatformLiveState::Live;
	horizontalStatus.platformMessage = QStringLiteral("YouTube broadcast is live");
	const auto confirmedLive = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(confirmedLive.platform == PlatformLiveState::Live &&
	      runtimeStatusDetail(dual, confirmedLive) == horizontalStatus.platformMessage,
	      "two healthy feeds preserve a confirmed YouTube live status");
	verticalStatus.transport = TransportState::Failed;
	verticalStatus.lastUserMessage = QStringLiteral("Failed to create video encoder.");
	const auto partial = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(runtimeTransportIsRunning(partial) && partial.platform == PlatformLiveState::Unknown &&
	      partial.dualOutputHasFailure &&
	      partial.transportMessage.contains(QStringLiteral("9:16: Failed: Failed to create video encoder.")),
	      "dual YouTube keeps the remaining route stoppable and reports why the vertical output failed");
	horizontalStatus = {};
	const auto rolledBack = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(rolledBack.transport == TransportState::Failed && rolledBack.dualOutputHasFailure &&
	      runtimeStatusDetail(dual, rolledBack).contains(verticalStatus.lastUserMessage),
	      "vertical startup error remains available after horizontal rollback");
	verticalStatus = {};
	horizontalStatus.transport = TransportState::Failed;
	horizontalStatus.lastUserMessage = QStringLiteral("Connection failed.");
	const auto horizontalFailure = combinedYouTubeTransport(horizontalStatus, verticalStatus);
	check(horizontalFailure.transportMessage.startsWith(QStringLiteral("16:9: Failed: Connection failed.")),
	      "dual YouTube reports a horizontal failure under the horizontal output");
	dual.youtubeBroadcastMode = YouTubeBroadcastMode::Normal;
	dual.sceneMode = TargetSceneMode::FixedScene;
	dual.sceneName.clear();
	check(!targetSupportsSeparateObsScene(dual) && validateOutputTargetConfig(dual, &error),
	      "dual OBS main ignores an unused fixed scene setting");
	auto standalone = valid;
	standalone.encoderGroup = EncoderGroup::DskHorizontal;
	standalone.sceneMode = TargetSceneMode::FixedScene;
	standalone.sceneName.clear();
	check(targetSupportsSeparateObsScene(standalone) && !validateOutputTargetConfig(standalone, &error),
	      "a standalone fixed OBS scene still requires its scene to be selected");

	OutputTarget disabledTarget = valid;
	disabledTarget.enabled = false;
	check(!disabledTarget.enabled, "disabled target flag can be set");
	check(!validateOutputTargetConfig(disabledTarget, &error), "disabled target fails validation");
	check(error == "Target is disabled.", "disabled target error");
	check(validateOutputTargetConfig(disabledTarget, &error, false),
	      "disabled target can be validated for an explicit individual start");

	OutputTarget mismatchedLogin = valid;
	mismatchedLogin.platformId = "youtube";
	mismatchedLogin.authMode = TargetAuthMode::TwitchOAuth;
	check(!validateOutputTargetConfig(mismatchedLogin, &error), "mismatched login mode fails validation");
	check(error == "Login mode does not match the selected platform.", "mismatched login error");

	OutputTarget invalidArchiveRotation = valid;
	invalidArchiveRotation.youtubeBroadcastMode = YouTubeBroadcastMode::ArchiveRotation;
	check(!validateOutputTargetConfig(invalidArchiveRotation, &error),
	      "archive rotation rejects a non-YouTube target");
	invalidArchiveRotation.platformId = "youtube";
	check(!validateOutputTargetConfig(invalidArchiveRotation, &error),
	      "archive rotation rejects manual YouTube RTMP");
	invalidArchiveRotation.authMode = TargetAuthMode::YouTubeOAuth;
	check(!validateOutputTargetConfig(invalidArchiveRotation, &error), "YouTube OAuth rejects unrelated servers");
	invalidArchiveRotation.serverUrl = "rtmps://a.rtmps.youtube.com/live2";
	check(validateOutputTargetConfig(invalidArchiveRotation, &error),
	      "archive rotation accepts YouTube OAuth");

	OutputTarget noStart = valid;
	noStart.id = "no-start";
	noStart.startWithAll = false;
	OutputTarget disabledStart = valid;
	disabledStart.id = "disabled-start";
	disabledStart.enabled = false;
	const QVector<QString> startIds = startAllTargetIds({valid, noStart, disabledStart});
	check(startIds.size() == 1, "start all selects one eligible target");
	check(startIds[0] == "valid", "start all selects enabled include target");

	check(valid.useSharedEncoder, "targets default to shared encoder");
	check(!valid.autoStartWithObs, "targets default to manual start instead of OBS stream auto-start");
	check(valid.autoStopWithObs, "targets default to OBS stream auto-stop");
	check(valid.reconnectEnabled, "targets default to reconnect enabled");
	check(valid.reconnectMaxRetries == 20, "targets default reconnect retries");
	check(valid.reconnectDelaySeconds == 2, "targets default reconnect delay");
	check(valid.keyframeSeconds == 2, "targets default keyframe interval");

	OutputTarget invalidReconnect = valid;
	invalidReconnect.reconnectDelaySeconds = 0;
	check(!validateOutputTargetConfig(invalidReconnect, &error), "zero reconnect delay fails validation");
	check(error == "Reconnect settings are invalid.", "zero reconnect delay error");

	invalidReconnect = valid;
	invalidReconnect.reconnectMaxRetries = -1;
	check(!validateOutputTargetConfig(invalidReconnect, &error), "negative reconnect retries fail validation");

	invalidReconnect.reconnectEnabled = false;
	check(validateOutputTargetConfig(invalidReconnect, &error), "disabled reconnect ignores retry limits");

	OutputTarget invalidEncoder = valid;
	invalidEncoder.videoBitrateKbps = 250000;
	check(!validateOutputTargetConfig(invalidEncoder, &error), "excessive video bitrate fails validation");

	QString secretError;
	QString secretValue;
	SecretStore secretStore;
	check(secretStore.readSecretResult(QString(), &secretValue, &secretError) == SecretReadResult::Error,
	      "empty credential reference reports a read error");
	check(SecretStore::isOwnedCredentialRef(SecretStore::streamKeyCredentialRef("target-1")),
	      "generated stream key credential belongs to DSK");
	check(SecretStore::isOwnedCredentialRef(SecretStore::oauthClientSecretCredentialRef("target-1")),
	      "generated OAuth client credential belongs to DSK");
	check(!SecretStore::isOwnedCredentialRef(QStringLiteral("DSK Multistream/stream-key/")),
	      "empty DSK credential suffix is rejected");
	check(!SecretStore::isOwnedCredentialRef(QStringLiteral("Unrelated App/credential")),
	      "foreign generic credential does not belong to DSK");
}

void testLayoutsAndProfiles()
{
	using namespace dsk;

	check(fitModeToString(FitMode::Fit) == "fit", "fit mode string");
	check(fitModeToString(FitMode::Fill) == "fill", "fill mode string");
	check(fitModeToString(FitMode::Stretch) == "stretch", "stretch mode string");
	check(fitModeFromString("fit") == FitMode::Fit, "fit mode parse");
	check(fitModeFromString("stretch") == FitMode::Stretch, "stretch mode parse");
	check(fitModeFromString("bad") == FitMode::Fill, "bad fit mode defaults fill");

	LayoutManager layouts;
	check(layouts.verticalLayout().items.isEmpty(), "new vertical layout starts empty");
	layouts.applyTemplate("full-screen");
	check(layouts.verticalLayout().items.isEmpty(), "template does not create placeholder items");

	VerticalLayout customLayout;
	customLayout.items.push_back({
		"main-source",
		"Game Capture",
		QRectF(100, 200, 300, 400),
		QRectF(),
		FitMode::Fill,
		true,
	});
	customLayout.items.push_back({
		"camera-source",
		"Camera",
		QRectF(10, 20, 100, 100),
		QRectF(),
		FitMode::Fill,
		true,
	});
	layouts.setVerticalLayout(customLayout);
	layouts.applyTemplate("full-screen");
	check(layouts.verticalLayout().items.size() == 2, "full-screen preserves existing items");
	check(layouts.verticalLayout().items[0].rect.width() == 1080, "full-screen width");
	check(layouts.verticalLayout().items[0].rect.height() == 1920, "full-screen height");
	check(layouts.verticalLayout().items[0].fitMode == FitMode::Fit, "full-screen uses fit");
	check(layouts.verticalLayout().items[0].sourceName == "Game Capture", "template preserves source name");

	layouts.applyTemplate("game-camera");
	check(layouts.verticalLayout().items.size() == 2, "game-camera preserves two items");
	check(layouts.verticalLayout().items[1].rect.x() == 670, "game-camera camera x");
	check(layouts.verticalLayout().items[1].rect.y() == 1240, "game-camera camera y");

	layouts.applyTemplate("camera-first");
	check(layouts.verticalLayout().items.size() == 2, "camera-first has two items");
	check(layouts.verticalLayout().items[0].rect.height() == 1420, "camera-first main item height");

	VerticalLayoutScene sanitizedScene;
	sanitizedScene.id = "sanitize-scene";
	sanitizedScene.name = "Sanitize";
	sanitizedScene.layout.items = customLayout.items;
	sanitizedScene.layout.items.push_back({"internal-program", "DSK Vertical Program", QRectF(0, 0, 1080, 1920)});
	sanitizedScene.layout.items.push_back({"internal-preview", "DSK Vertical Preview", QRectF(0, 0, 1080, 1920)});
	layouts.initializeVerticalScenes({sanitizedScene}, sanitizedScene.id, {});
	check(layouts.verticalLayout().items.size() == customLayout.items.size(),
	      "internal vertical render scenes cannot become recursive layout sources");
	const QString secondSceneId = layouts.createVerticalScene("Gameplay");
	const QString thirdSceneId = layouts.createVerticalScene("Gameplay");
	check(layouts.verticalSceneName(secondSceneId) == "Gameplay", "vertical scene keeps requested unique name");
	check(layouts.verticalSceneName(thirdSceneId) == "Gameplay 2", "vertical scene duplicate name is disambiguated");
	check(layouts.renameVerticalScene(thirdSceneId, "Camera"), "vertical scene can be renamed");
	check(layouts.verticalSceneName(thirdSceneId) == "Camera", "vertical scene rename is applied");
	check(layouts.moveVerticalScene(thirdSceneId, -1), "vertical scene can move up");
	check(layouts.verticalScenes()[1].id == thirdSceneId, "vertical scene move updates display order");
	check(layouts.removeVerticalScene(thirdSceneId), "vertical scene can be removed");
	check(layouts.activeVerticalSceneId() == secondSceneId, "removing active scene selects a neighboring scene");
	check(layouts.removeVerticalScene(secondSceneId), "second vertical scene can be removed");
	check(!layouts.removeVerticalScene(sanitizedScene.id), "last vertical scene cannot be removed");

	LayoutManager reorderedLayouts;
	VerticalLayoutScene sceneA{"scene-a", "A", {}};
	VerticalLayoutScene sceneB{"scene-b", "B", {}};
	VerticalLayoutScene sceneC{"scene-c", "C", {}};
	reorderedLayouts.initializeVerticalScenes({sceneA, sceneB, sceneC}, sceneB.id, {});
	check(reorderedLayouts.reorderVerticalScenes({sceneC.id, sceneA.id, sceneB.id}),
	      "vertical scenes can be reordered by drag result IDs");
	check(reorderedLayouts.verticalScenes()[0].id == sceneC.id &&
		      reorderedLayouts.verticalScenes()[1].id == sceneA.id &&
		      reorderedLayouts.verticalScenes()[2].id == sceneB.id,
	      "vertical scene drag order is preserved exactly");
	check(reorderedLayouts.activeVerticalSceneId() == sceneB.id,
	      "vertical scene drag order preserves the active scene");
	check(!reorderedLayouts.reorderVerticalScenes({sceneA.id, sceneA.id, sceneC.id}),
	      "duplicate scene IDs cannot corrupt drag order");
	check(reorderedLayouts.verticalScenes()[0].id == sceneC.id,
	      "an invalid scene drag order leaves the previous order intact");

	QVector<VerticalLayoutItem> sourceItems{
		{"source-a", "A"},
		{"source-b", "B"},
		{"source-c", "C"},
	};
	QVector<VerticalLayoutItem> reorderedSourceItems;
	check(reorderValuesByStableIds(sourceItems,
				       {QStringLiteral("source-b"), QStringLiteral("source-c"), QStringLiteral("source-a")},
				       &reorderedSourceItems),
	      "vertical sources can be reordered from the list drag result");
	check(reorderedSourceItems[0].id == "source-b" && reorderedSourceItems[2].id == "source-a",
	      "vertical source drag order is preserved exactly");
	check(!reorderValuesByStableIds(sourceItems,
					{QStringLiteral("source-b"), QStringLiteral("missing"), QStringLiteral("source-a")},
					&reorderedSourceItems),
	      "unknown source IDs cannot corrupt drag order");

	check(obsSourceIconPropertyName(QStringLiteral("scene"), 0) == "sceneIcon",
	      "OBS scene sources use the OBS scene icon");
	check(obsSourceIconPropertyName(QStringLiteral("group"), 0) == "groupIcon",
	      "OBS group sources use the OBS group icon");
	const QVector<QPair<int, QString>> sourceIconProperties = {
		{1, QStringLiteral("imageIcon")},
		{2, QStringLiteral("colorIcon")},
		{3, QStringLiteral("slideshowIcon")},
		{4, QStringLiteral("audioInputIcon")},
		{5, QStringLiteral("audioOutputIcon")},
		{6, QStringLiteral("desktopCapIcon")},
		{7, QStringLiteral("windowCapIcon")},
		{8, QStringLiteral("gameCapIcon")},
		{9, QStringLiteral("cameraIcon")},
		{10, QStringLiteral("textIcon")},
		{11, QStringLiteral("mediaIcon")},
		{12, QStringLiteral("browserIcon")},
		{13, QStringLiteral("defaultIcon")},
		{14, QStringLiteral("audioProcessOutputIcon")},
	};
	for (const auto &[iconType, propertyName] : sourceIconProperties) {
		check(obsSourceIconPropertyName(QStringLiteral("test_source"), iconType) == propertyName,
		      qPrintable(QStringLiteral("OBS source icon type %1 uses %2").arg(iconType).arg(propertyName)));
	}
	check(obsSourceIconPropertyName(QStringLiteral("unknown"), 0) == "defaultIcon",
	      "unknown OBS sources use the OBS default icon");

	VerticalLayoutItem fitItem;
	fitItem.rect = QRectF(0, 0, 1080, 1920);
	fitItem.fitMode = FitMode::Fit;
	const QRectF fittedContent = displayedContentRect(fitItem, QSizeF(1920, 1080));
	check(qAbs(fittedContent.width() - 1080.0) < 0.001, "fit geometry preserves full visible width");
	check(qAbs(fittedContent.height() - 607.5) < 0.001, "fit geometry preserves source aspect ratio");
	check(qAbs(fittedContent.y() - 656.25) < 0.001, "fit geometry centers visible content");
	const QRectF centeredWideSource = centeredAspectFitRect(QSizeF(1920, 1080), QSizeF(1080, 1920));
	check(qAbs(centeredWideSource.x()) < 0.001 && qAbs(centeredWideSource.y() - 656.25) < 0.001,
	      "16:9 source is centered in a 9:16 canvas");
	check(qAbs(centeredWideSource.width() - 1080.0) < 0.001 &&
		      qAbs(centeredWideSource.height() - 607.5) < 0.001,
	      "16:9 source keeps its aspect ratio when fitted to a 9:16 canvas");
	check(centeredAspectFitRect(QSizeF(), QSizeF(1080, 1920)) == QRectF(0, 0, 1080, 1920),
	      "unknown source size safely falls back to the full canvas");
	fitItem.fitMode = FitMode::Fill;
	check(displayedContentRect(fitItem, QSizeF(1920, 1080)) == fitItem.rect,
	      "fill geometry uses the complete visible bounds");

	const QRectF reference(0, 0, 160, 90);
	const QRectF rightResize = aspectConstrainedResize(QRectF(0, 0, 320, 90), reference, ResizeRight);
	check(qAbs(rightResize.width() - 320.0) < 0.001 && qAbs(rightResize.height() - 180.0) < 0.001,
	      "fit side resize keeps the visible source aspect ratio");
	check(qAbs(rightResize.center().y() - reference.center().y()) < 0.001,
	      "fit side resize stays centered on the untouched axis");
	const QRectF cornerResize =
		aspectConstrainedResize(QRectF(0, 0, 320, 100), reference, ResizeRight | ResizeBottom);
	check(qAbs(cornerResize.width() / cornerResize.height() - 16.0 / 9.0) < 0.001,
	      "fit corner resize keeps the visible source aspect ratio");
	check(cornerResize.topLeft() == reference.topLeft(), "fit corner resize keeps the opposite corner anchored");

	VerticalLayout overlappingLayout;
	overlappingLayout.items.push_back({"front", "Front", QRectF(0, 0, 400, 400)});
	overlappingLayout.items.push_back({"back", "Back", QRectF(0, 0, 200, 200)});
	const QVector<QRectF> overlappingDisplayRects{QRectF(0, 0, 400, 400), QRectF(0, 0, 200, 200)};
	check(verticalPreviewHitItem(overlappingLayout, overlappingDisplayRects, QPointF(100, 100)) == 0,
	      "vertical preview selects the front-most source when no source is selected");
	check(verticalPreviewHitItem(overlappingLayout, overlappingDisplayRects, QPointF(100, 100), 1) == 1,
	      "vertical preview keeps an overlapping selected source interactive");
	check(verticalPreviewHitItem(overlappingLayout, overlappingDisplayRects, QPointF(300, 300), 1) == -1,
	      "clicking outside the selected vertical source clears selection instead of selecting a background source");
	overlappingLayout.items[1].visible = false;
	check(verticalPreviewHitItem(overlappingLayout, overlappingDisplayRects, QPointF(100, 100), 1) == 0,
	      "vertical preview does not prioritize a hidden selected source");
	check(verticalPreviewHitItem(overlappingLayout, overlappingDisplayRects, QPointF(500, 500), 0) == -1,
	      "vertical preview background is not treated as the selected source");

	VerticalLayout oversizedPreviewLayout;
	oversizedPreviewLayout.width = 1080;
	oversizedPreviewLayout.height = 1920;
	oversizedPreviewLayout.items.push_back(
		{"oversized", "Oversized", QRectF(-540, -960, 2160, 3840)});
	const QVector<QRectF> oversizedDisplayRects{oversizedPreviewLayout.items[0].rect};
	const QRectF previewCanvas(187.5, 0.0, 225.0, 400.0);
	check(verticalPreviewHitItemAtWidgetPoint(oversizedPreviewLayout, oversizedDisplayRects, previewCanvas,
					      QPointF(100.0, 200.0), 0) == -1,
	      "space outside the rendered vertical canvas never hits an oversized selected source");
	check(verticalPreviewHitItemAtWidgetPoint(oversizedPreviewLayout, oversizedDisplayRects, previewCanvas,
					      QPointF(300.0, 200.0), 0) == 0,
	      "a point inside the rendered vertical canvas still hits the selected source");

	VerticalLayout unsafeLayout;
	unsafeLayout.width = 0;
	unsafeLayout.height = std::numeric_limits<int>::max();
	unsafeLayout.items.push_back({"unsafe",
				      "Camera",
				      QRectF(std::numeric_limits<double>::infinity(),
					     std::numeric_limits<double>::quiet_NaN(),
					     -1.0,
					     std::numeric_limits<double>::infinity()),
				      QRectF(-1.0,
					     std::numeric_limits<double>::infinity(),
					     -2.0,
					     std::numeric_limits<double>::quiet_NaN()),
				      FitMode::Fit,
				      true});
	normalizeVerticalLayoutGeometry(unsafeLayout);
	check(unsafeLayout.width == 1080 && unsafeLayout.height == 1920,
	      "unsafe canvas dimensions normalize to portrait defaults");
	check(std::isfinite(unsafeLayout.items[0].rect.x()) && std::isfinite(unsafeLayout.items[0].rect.y()) &&
		      unsafeLayout.items[0].rect.width() > 0.0 && unsafeLayout.items[0].rect.height() > 0.0,
	      "unsafe layout rectangle normalizes to finite positive geometry");
	check(unsafeLayout.items[0].crop.x() >= 0.0 && unsafeLayout.items[0].crop.y() >= 0.0 &&
		      unsafeLayout.items[0].crop.width() >= 0.0 && unsafeLayout.items[0].crop.height() >= 0.0,
	      "unsafe crop geometry normalizes to non-negative values");

	EncoderProfileManager profiles;
	check(profiles.profileFor(EncoderGroup::DskHorizontal).width == 1920, "horizontal profile width");
	check(profiles.profileFor(EncoderGroup::DskHorizontal).height == 1080, "horizontal profile height");
	check(profiles.profileFor(EncoderGroup::DskVertical).width == 1080, "vertical profile width");
	check(profiles.profileFor(EncoderGroup::DskVertical).height == 1920, "vertical profile height");
}

void testVerticalLayoutChangeClassification()
{
	using namespace dsk;

	VerticalLayout original;
	original.items = {
		{QStringLiteral("camera"), QStringLiteral("Camera"), QRectF(0, 0, 1080, 1920), QRectF(), FitMode::Fill, true},
		{QStringLiteral("game"), QStringLiteral("Game"), QRectF(90, 160, 900, 1600), QRectF(), FitMode::Fit, true},
	};

	check(verticalLayoutChange(original, original) == VerticalLayoutChange::None,
	      "identical vertical layouts need no preview scene update");

	VerticalLayout transformed = original;
	transformed.items[1].rect.translate(10, 20);
	check(verticalLayoutChange(original, transformed) == VerticalLayoutChange::TransformOnly,
	      "a rect-only vertical layout change uses incremental scene transforms");
	transformed.items[1].crop = QRectF(1, 2, 3, 4);
	transformed.items[1].fitMode = FitMode::Stretch;
	check(verticalLayoutChange(original, transformed) == VerticalLayoutChange::TransformOnly,
	      "crop and fit changes use incremental scene transforms");

	VerticalLayout structural = original;
	structural.items[1].sourceName = QStringLiteral("Replacement");
	check(verticalLayoutChange(original, structural) == VerticalLayoutChange::Rebuild,
	      "source replacement rebuilds the preview scene");
	structural = original;
	structural.items[1].visible = false;
	check(verticalLayoutChange(original, structural) == VerticalLayoutChange::Rebuild,
	      "visibility changes rebuild the preview scene");
	structural = original;
	structural.items.move(1, 0);
	check(verticalLayoutChange(original, structural) == VerticalLayoutChange::Rebuild,
	      "layer order changes rebuild the preview scene");
	structural = original;
	structural.width = 720;
	check(verticalLayoutChange(original, structural) == VerticalLayoutChange::Rebuild,
	      "canvas size changes rebuild the preview scene");
}

void testSettingsCodec()
{
	using namespace dsk;

	OutputTarget target;
	target.id = "target-1";
	target.name = "YouTube vertical";
	target.platformId = "youtube";
	target.authMode = TargetAuthMode::YouTubeOAuth;
	target.youtubeBroadcastMode = YouTubeBroadcastMode::ArchiveRotation;
	target.authAccountName = "channel@example.test";
	target.authCredentialRef = "dsk/youtube/target-1";
	target.oauthClientId = "oauth-client-id";
	target.oauthClientSecret = "oauth-client-secret";
	target.oauthClientSecretRef = "DSK Multistream/oauth-client-secret/target-1";
	target.oauthRefreshToken = "oauth-refresh-token";
	target.oauthRefreshTokenRef = "DSK Multistream/oauth-refresh-token/target-1";
	target.serverUrl = "rtmps://example.test/live";
	target.streamKey = "stream-secret";
	target.encoderGroup = EncoderGroup::DskVertical;
	target.useSharedEncoder = false;
	target.autoStartWithObs = false;
	target.autoStopWithObs = true;
	target.reconnectEnabled = true;
	target.reconnectMaxRetries = 42;
	target.reconnectDelaySeconds = 7;
	target.videoBitrateKbps = 9000;
	target.audioBitrateKbps = 192;
	target.keyframeSeconds = 4;
	target.videoEncoderId = "obs_x264";
	target.audioEncoderId = "ffmpeg_aac";
	target.enabled = false;
	target.startWithAll = false;

	const OutputTarget decodedTarget = outputTargetFromJson(outputTargetToJson(target));
	check(decodedTarget.id == target.id, "target codec preserves id");
	check(decodedTarget.name == target.name, "target codec preserves name");
	check(decodedTarget.platformId == target.platformId, "target codec preserves platform");
	check(decodedTarget.authMode == target.authMode, "target codec preserves auth mode");
	check(decodedTarget.youtubeBroadcastMode == target.youtubeBroadcastMode,
	      "target codec preserves YouTube broadcast mode");
	check(decodedTarget.authAccountName == target.authAccountName, "target codec preserves auth account");
	check(decodedTarget.authCredentialRef == target.authCredentialRef, "target codec preserves auth credential ref");
	check(decodedTarget.oauthClientId == target.oauthClientId, "target codec preserves OAuth client id");
	check(decodedTarget.oauthClientSecret == target.oauthClientSecret, "target codec preserves OAuth client secret");
	check(decodedTarget.oauthClientSecretRef == target.oauthClientSecretRef, "target codec preserves OAuth client secret ref");
	check(decodedTarget.oauthRefreshToken == target.oauthRefreshToken, "target codec preserves OAuth refresh token");
	check(decodedTarget.oauthRefreshTokenRef == target.oauthRefreshTokenRef, "target codec preserves OAuth refresh token ref");
	check(decodedTarget.serverUrl == target.serverUrl, "target codec preserves server");
	check(decodedTarget.streamKey == target.streamKey, "target codec preserves stream key");
	check(decodedTarget.encoderGroup == target.encoderGroup, "target codec preserves encoder group");
	check(decodedTarget.useSharedEncoder == target.useSharedEncoder, "target codec preserves shared encoder flag");
	check(decodedTarget.autoStartWithObs == target.autoStartWithObs, "target codec preserves OBS auto-start flag");
	check(decodedTarget.autoStopWithObs == target.autoStopWithObs, "target codec preserves OBS auto-stop flag");
	check(decodedTarget.reconnectEnabled == target.reconnectEnabled, "target codec preserves reconnect enabled");
	check(decodedTarget.reconnectMaxRetries == target.reconnectMaxRetries, "target codec preserves reconnect retries");
	check(decodedTarget.reconnectDelaySeconds == target.reconnectDelaySeconds, "target codec preserves reconnect delay");
	check(decodedTarget.videoBitrateKbps == target.videoBitrateKbps, "target codec preserves video bitrate");
	check(decodedTarget.audioBitrateKbps == target.audioBitrateKbps, "target codec preserves audio bitrate");
	check(decodedTarget.keyframeSeconds == target.keyframeSeconds, "target codec preserves keyframe interval");
	check(decodedTarget.videoEncoderId == target.videoEncoderId, "target codec preserves video encoder id");
	check(decodedTarget.audioEncoderId == target.audioEncoderId, "target codec preserves audio encoder id");
	check(decodedTarget.enabled == target.enabled, "target codec preserves enabled flag");
	check(decodedTarget.startWithAll == target.startWithAll, "target codec preserves start-all flag");

	QJsonObject minimalTargetJson;
	minimalTargetJson.insert("encoderGroup", "unknown");
	const OutputTarget minimalTarget = outputTargetFromJson(minimalTargetJson);
	check(!minimalTarget.id.isEmpty(), "target codec generates id for missing id");
	check(minimalTarget.name == "Untitled", "target codec defaults missing name");
	check(minimalTarget.platformId == "custom", "target codec defaults missing platform");
	check(minimalTarget.authMode == TargetAuthMode::ManualRtmp, "target codec defaults manual auth");
	check(minimalTarget.youtubeBroadcastMode == YouTubeBroadcastMode::Normal,
	      "target codec defaults YouTube broadcast mode to normal");
	check(minimalTarget.encoderGroup == EncoderGroup::DskHorizontal, "target codec defaults unknown encoder group");
	check(minimalTarget.useSharedEncoder, "target codec defaults shared encoder");
	check(!minimalTarget.autoStartWithObs, "target codec defaults OBS auto-start off");
	check(minimalTarget.autoStopWithObs, "target codec defaults OBS auto-stop");
	check(minimalTarget.reconnectEnabled, "target codec defaults reconnect enabled");
	check(minimalTarget.reconnectMaxRetries == 20, "target codec defaults reconnect retries");
	check(minimalTarget.reconnectDelaySeconds == 2, "target codec defaults reconnect delay");
	check(minimalTarget.keyframeSeconds == 2, "target codec defaults keyframe interval");
	check(minimalTarget.enabled, "target codec defaults enabled");
	check(minimalTarget.startWithAll, "target codec defaults start-all enabled");

	QJsonObject legacyObsMainTargetJson;
	legacyObsMainTargetJson.insert("encoderGroup", "obs-main");
	const OutputTarget legacyObsMainTarget = outputTargetFromJson(legacyObsMainTargetJson);
	check(legacyObsMainTarget.encoderGroup == EncoderGroup::DskHorizontal,
	      "target codec migrates legacy OBS Main targets to DSK horizontal");

	VerticalLayout layout;
	layout.width = 1080;
	layout.height = 1920;
	layout.templateId = "camera-first";
	layout.items.push_back({
		"item-1",
		"Game Capture",
		QRectF(10, 20, 900, 1200),
		QRectF(1, 2, 3, 4),
		FitMode::Fit,
		true,
	});
	layout.items.push_back({
		"item-2",
		"Camera",
		QRectF(100, 1300, 400, 500),
		QRectF(0, 0, 0, 0),
		FitMode::Stretch,
		false,
	});

	const VerticalLayout decodedLayout = verticalLayoutFromJson(verticalLayoutToJson(layout));
	check(decodedLayout.width == layout.width, "layout codec preserves width");
	check(decodedLayout.height == layout.height, "layout codec preserves height");
	check(decodedLayout.templateId == layout.templateId, "layout codec preserves template");
	check(decodedLayout.items.size() == 2, "layout codec preserves item count");
	check(decodedLayout.items[0].id == "item-1", "layout codec preserves item id");
	check(decodedLayout.items[0].sourceName == "Game Capture", "layout codec preserves source name");
	check(decodedLayout.items[0].rect == QRectF(10, 20, 900, 1200), "layout codec preserves rect");
	check(decodedLayout.items[0].crop == QRectF(1, 2, 3, 4), "layout codec preserves crop");
	check(decodedLayout.items[0].fitMode == FitMode::Fit, "layout codec preserves fit mode");
	check(decodedLayout.items[1].fitMode == FitMode::Stretch, "layout codec preserves stretch mode");
	check(!decodedLayout.items[1].visible, "layout codec preserves visibility");

	VerticalLayout legacyEmptyDefault;
	legacyEmptyDefault.items.push_back({
		"legacy-placeholder",
		QString(),
		QRectF(0, 0, 1080, 1920),
		QRectF(0, 0, 0, 0),
		FitMode::Fit,
		true,
	});
	normalizeLoadedVerticalLayout(legacyEmptyDefault);
	check(legacyEmptyDefault.items.isEmpty(), "layout normalize removes legacy empty default layer");

	VerticalLayout emptyNamedSource;
	emptyNamedSource.items.push_back({
		"blank-source",
		QString(),
		QRectF(123, 456, 789, 111),
		QRectF(0, 0, 0, 0),
		FitMode::Fill,
		true,
	});
	normalizeLoadedVerticalLayout(emptyNamedSource);
	check(emptyNamedSource.items.isEmpty(), "layout normalize removes any blank source item");

	VerticalLayout realFullScreenLayer;
	realFullScreenLayer.items.push_back({
		"real-layer",
		"STREAM PC",
		QRectF(0, 0, 1080, 1920),
		QRectF(0, 0, 0, 0),
		FitMode::Fit,
		true,
	});
	normalizeLoadedVerticalLayout(realFullScreenLayer);
	check(realFullScreenLayer.items.size() == 1, "layout normalize keeps real full-screen source layer");

	QJsonArray mixedItems;
	mixedItems.push_back(QStringLiteral("not-an-object"));
	QJsonObject sparseItem;
	sparseItem.insert("fitMode", "invalid");
	mixedItems.push_back(sparseItem);
	QJsonObject sparseLayoutJson;
	sparseLayoutJson.insert("items", mixedItems);
	const VerticalLayout sparseLayout = verticalLayoutFromJson(sparseLayoutJson);
	check(sparseLayout.width == 1080, "layout codec defaults missing width");
	check(sparseLayout.height == 1920, "layout codec defaults missing height");
	check(sparseLayout.templateId == "full-screen", "layout codec defaults template");
	check(sparseLayout.items.size() == 1, "layout codec ignores non-object items");
	check(!sparseLayout.items[0].id.isEmpty(), "layout codec generates missing item id");
	check(sparseLayout.items[0].rect == QRectF(0, 0, 1080, 1920), "layout codec defaults sparse rect");
	check(sparseLayout.items[0].fitMode == FitMode::Fill, "layout codec defaults invalid fit mode");
	check(sparseLayout.items[0].visible, "layout codec defaults item visibility");

	const SceneLayoutLink link{"OBS Scene", "obs-scene-uuid", "vertical-scene-1", {}};
	const SceneLayoutLink decodedLink = sceneLayoutLinkFromJson(sceneLayoutLinkToJson(link));
	check(decodedLink.sceneName == link.sceneName, "scene link codec preserves scene name");
	check(decodedLink.sceneUuid == link.sceneUuid, "scene link codec preserves OBS scene UUID");
	check(decodedLink.verticalSceneId == link.verticalSceneId, "scene link codec preserves DSK vertical scene id");
	check(decodedLink.legacyTemplateId.isEmpty(), "scene link codec omits legacy template when unused");

	const SceneLayoutLink defaultLink = sceneLayoutLinkFromJson(QJsonObject{});
	check(defaultLink.sceneName.isEmpty(), "scene link codec defaults missing scene name");
	check(defaultLink.verticalSceneId.isEmpty(), "scene link codec defaults missing DSK vertical scene");
	QJsonObject legacyLinkJson;
	legacyLinkJson.insert("templateId", "full-screen");
	const SceneLayoutLink legacyLink = sceneLayoutLinkFromJson(legacyLinkJson);
	check(legacyLink.legacyTemplateId == "full-screen", "scene link codec reads legacy template id");

	OutputTarget sceneTarget;
	sceneTarget.id = "scene-target";
	sceneTarget.name = "Scene Target";
	sceneTarget.platformId = "youtube";
	sceneTarget.serverUrl = "rtmp://a.rtmp.youtube.com/live2";
	sceneTarget.streamKey = "secret";
	sceneTarget.sceneMode = TargetSceneMode::LinkedScene;
	sceneTarget.sceneName = "Fallback YouTube";
	sceneTarget.sceneUuid = "fallback-youtube-uuid";
	sceneTarget.sceneRoutes.push_back({"Game", "game-uuid", "Game YouTube", "game-youtube-uuid"});
	sceneTarget.sceneRoutes.push_back({"Talk", "talk-uuid", "Talk YouTube", "talk-youtube-uuid"});
	const OutputTarget decodedSceneTarget = outputTargetFromJson(outputTargetToJson(sceneTarget));
	check(decodedSceneTarget.sceneMode == TargetSceneMode::LinkedScene, "target codec preserves linked scene mode");
	check(decodedSceneTarget.sceneName == sceneTarget.sceneName, "target codec preserves fallback scene name");
	check(decodedSceneTarget.sceneUuid == sceneTarget.sceneUuid, "target codec preserves fallback scene UUID");
	check(decodedSceneTarget.sceneRoutes.size() == 2, "target codec preserves scene routes");
	check(decodedSceneTarget.sceneRoutes[0].obsSceneName == "Game", "target codec preserves route obs scene");
	check(decodedSceneTarget.sceneRoutes[0].obsSceneUuid == "game-uuid", "target codec preserves route OBS UUID");
	check(decodedSceneTarget.sceneRoutes[0].outputSceneName == "Game YouTube", "target codec preserves route output scene");
	check(decodedSceneTarget.sceneRoutes[0].outputSceneUuid == "game-youtube-uuid", "target codec preserves route output UUID");
}

void testPlatformRegistry()
{
	dsk::PlatformPresetRegistry registry;
	check(registry.presets().size() == 4, "registry has four public presets");
	check(registry.presetById("twitch").defaultServer == "rtmp://live.twitch.tv/app", "Twitch default server");
	check(registry.presetById("youtube").defaultServer == "rtmp://a.rtmp.youtube.com/live2", "YouTube default server");
	check(registry.presetById("kick").defaultServer.startsWith("rtmps://"), "Kick uses RTMPS");
	check(registry.presetById("youtube").horizontalBitrateKbps >= 6000, "YouTube horizontal bitrate present");
	check(registry.presetById("tiktok").id == "custom", "removed legacy platform falls back to Manual RTMP");
	check(registry.presetById("missing").id == "custom", "missing preset falls back to custom");
}

void testOAuthProviders()
{
	using namespace dsk;

	const OAuthProvider twitch = oauthProviderForAuthMode(TargetAuthMode::TwitchOAuth);
	check(twitch.id == "twitch", "Twitch OAuth provider id");
	check(twitch.authorizeUrl.host() == "id.twitch.tv", "Twitch OAuth authorize host");
	check(twitch.scopes.contains("channel:read:stream_key"), "Twitch OAuth stream key scope");
	check(oauthUsesPublisherRelay(TargetAuthMode::TwitchOAuth), "Twitch OAuth uses the publisher relay");
	check(oauthPublisherRelayProfile(TargetAuthMode::TwitchOAuth) == "multistream-account",
	      "Twitch OAuth uses the account relay profile");
	const QUrl twitchRelayUrl = oauthPublisherRelayAuthorizeUrl(
		twitch, QUrl("http://localhost:17371/callback"), "state-value", "challenge-value");
	const QUrlQuery twitchRelayQuery(twitchRelayUrl);
	check(twitchRelayUrl.scheme() == "https", "Twitch publisher relay uses HTTPS");
	check(twitchRelayUrl.host() == "auth.dasoku.org", "Twitch publisher relay uses the permanent OAuth domain");
	check(twitchRelayUrl.path() == "/v1/twitch/authorize", "Twitch publisher relay authorize path");
	check(twitchRelayQuery.queryItemValue("profile") == "multistream-account", "Twitch relay URL pins the account profile");
	check(twitchRelayQuery.queryItemValue("redirect_uri") == "http://localhost:17371/callback",
	      "Twitch relay URL pins the OBS callback");
	check(!twitchRelayQuery.hasQueryItem("client_id"), "Twitch relay URL does not require a user Client ID");
	check(oauthPublisherRelayTokenUrl(twitch).path() == "/v1/twitch/token", "Twitch publisher relay token path");
	QJsonObject relayResponse{
		{QStringLiteral("profile"), QStringLiteral("multistream-account")},
		{QStringLiteral("client_id"), QStringLiteral("public-client-id")},
		{QStringLiteral("scope"), QJsonArray{QStringLiteral("channel:read:stream_key"), QStringLiteral("channel:manage:broadcast")}},
	};
	QString publicClientId;
	check(oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse, &publicClientId).isEmpty(),
	      "Twitch relay metadata accepts the expected profile and scope");
	check(publicClientId == "public-client-id", "Twitch relay metadata returns the public Client ID");
	relayResponse.insert(QStringLiteral("scope"), QStringLiteral("chat:read channel:read:stream_key channel:manage:broadcast"));
	check(oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse).isEmpty(),
	      "Twitch relay metadata accepts required permissions with additional granted scopes");
	relayResponse.insert(QStringLiteral("scope"), QStringLiteral("channel:read:stream_key channel:manage:broadcast"));
	check(oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse).isEmpty(),
	      "Twitch relay metadata accepts an exact space-delimited scope response");
	relayResponse.insert(QStringLiteral("scope"), QStringLiteral("channel:read:stream_key"));
	check(!oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse, nullptr, true).isEmpty(),
	      "a grant without title permission is refused even on renewal");
	relayResponse.remove(QStringLiteral("scope"));
	check(!oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse).isEmpty() &&
		      oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse, nullptr, true).isEmpty(),
	      "only a renewal may omit the granted scopes");
	relayResponse.insert(QStringLiteral("scope"), QJsonArray{QStringLiteral("chat:read")});
	check(oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse).contains("required permission"),
	      "Twitch relay metadata rejects a missing stream-key scope");
	relayResponse.insert(QStringLiteral("scope"), QJsonArray{QStringLiteral("channel:read:stream_key"), QStringLiteral("channel:manage:broadcast")});
	relayResponse.insert(QStringLiteral("profile"), QStringLiteral("comment-viewer"));
	check(oauthValidatePublisherRelayTokenMetadata(twitch, relayResponse).contains("wrong application profile"),
	      "Twitch relay metadata rejects a cross-profile response");

	const OAuthProvider kick = oauthProviderForAuthMode(TargetAuthMode::KickOAuth);
	check(kick.id == "kick", "Kick OAuth provider id");
	check(kick.authorizeUrl.host() == "id.kick.com", "Kick OAuth authorize host");
	check(kick.scopes.contains("streamkey:read"), "Kick OAuth stream-key scope");
	check(oauthUsesPublisherRelay(TargetAuthMode::KickOAuth), "Kick OAuth uses the publisher relay");
	check(oauthPublisherRelayProfile(TargetAuthMode::KickOAuth) == "multistream-account",
	      "Kick OAuth uses the account relay profile");
	const QUrl kickRelayUrl = oauthPublisherRelayAuthorizeUrl(
		kick, QUrl("http://localhost:17371/callback"), "state-value", "challenge-value");
	const QUrlQuery kickRelayQuery(kickRelayUrl);
	check(kickRelayUrl.path() == "/v1/kick/authorize", "Kick publisher relay authorize path");
	check(kickRelayQuery.queryItemValue("profile") == "multistream-account", "Kick relay URL pins the account profile");
	QJsonObject kickRelayResponse{
		{QStringLiteral("profile"), QStringLiteral("multistream-account")},
		{QStringLiteral("client_id"), QStringLiteral("kick-public-client-id")},
		{QStringLiteral("scope"),
		 QJsonArray{QStringLiteral("user:read"), QStringLiteral("channel:read"),
			    QStringLiteral("streamkey:read"), QStringLiteral("channel:write")}},
	};
	check(oauthValidatePublisherRelayTokenMetadata(kick, kickRelayResponse).isEmpty(),
	      "Kick relay metadata accepts the exact multistream permissions");
	kickRelayResponse.insert(QStringLiteral("scope"),
				 QJsonArray{QStringLiteral("user:read"), QStringLiteral("channel:read"),
					    QStringLiteral("streamkey:read"), QStringLiteral("channel:write"), QStringLiteral("chat:write"),
					    QStringLiteral("events:subscribe")});
	check(oauthValidatePublisherRelayTokenMetadata(kick, kickRelayResponse).isEmpty(),
	      "Kick relay metadata accepts required permissions with additional granted scopes");
	kickRelayResponse.insert(QStringLiteral("scope"),
				 QJsonArray{QStringLiteral("user:read"), QStringLiteral("channel:read")});
	check(oauthValidatePublisherRelayTokenMetadata(kick, kickRelayResponse).contains("required permission"),
	      "Kick relay metadata rejects a missing stream-key permission");

	const QJsonObject kickChannelResponse{
		{QStringLiteral("data"),
		 QJsonArray{QJsonObject{
			 {QStringLiteral("slug"), QStringLiteral("kick-user")},
			 {QStringLiteral("stream"),
			  QJsonObject{{QStringLiteral("url"), QStringLiteral("rtmps://stream.kick.com/1234567890")},
				      {QStringLiteral("key"), QStringLiteral("kick-secret-key")}}},
		 }}},
	};
	const KickChannelConnection kickConnection = oauthParseKickChannelResponse(kickChannelResponse);
	check(kickConnection.isComplete(), "Kick channel response yields a complete stream connection");
	check(kickConnection.accountName == "kick-user", "Kick channel response yields the account slug");
	check(kickConnection.serverUrl == "rtmps://stream.kick.com/1234567890",
	      "Kick channel response yields the official stream URL");
	check(kickConnection.streamKey == "kick-secret-key", "Kick channel response yields the stream key");
	QJsonObject kickMissingKey = kickChannelResponse;
	QJsonObject missingKeyChannel = kickMissingKey.value(QStringLiteral("data")).toArray().first().toObject();
	QJsonObject missingKeyStream = missingKeyChannel.value(QStringLiteral("stream")).toObject();
	missingKeyStream.remove(QStringLiteral("key"));
	missingKeyChannel.insert(QStringLiteral("stream"), missingKeyStream);
	kickMissingKey.insert(QStringLiteral("data"), QJsonArray{missingKeyChannel});
	check(oauthParseKickChannelResponse(kickMissingKey).errorMessage.contains("stream key"),
	      "Kick channel response without a key returns an actionable error");

	const auto quotedError = oauthSafeErrorDetail(
		QByteArrayLiteral(R"({"error":{"message":"invalid_client: client_secret=\"SAMPLE VALUE\""}})"));
	check(quotedError.contains("invalid_client") && !quotedError.contains("SAMPLE") && !quotedError.contains("VALUE"),
	      "OAuth quoted secrets are fully redacted while preserving the error category");
	check(!oauthSafeErrorDetail(QByteArrayLiteral("Authorization: bEaReR SAMPLE_MARKER")).contains("SAMPLE_MARKER") &&
	      !oauthSafeErrorDetail(QByteArrayLiteral("refresh_token='SAMPLE_MARKER'")).contains("SAMPLE_MARKER"),
	      "OAuth bearer headers and single-quoted refresh tokens are redacted");
	const QString sanitizedJsonError = oauthSafeErrorDetail(
		QByteArrayLiteral("{\"error\":\"invalid_client\",\"error_description\":\"client_secret=TOPSECRET access_token=TOKEN\"}"));
	check(!sanitizedJsonError.contains("TOPSECRET") && !sanitizedJsonError.contains("TOKEN"),
	      "OAuth JSON errors redact credentials and access tokens");
	const QString sanitizedTextError = oauthSafeErrorDetail(
		QByteArrayLiteral("provider failed refresh_token=REFRESHSECRET code=CODESECRET"));
	check(!sanitizedTextError.contains("REFRESHSECRET") && !sanitizedTextError.contains("CODESECRET"),
	      "OAuth text errors redact refresh tokens and authorization codes");

	const OAuthProvider youtube = oauthProviderForAuthMode(TargetAuthMode::YouTubeOAuth);
	check(youtube.id == "youtube", "YouTube OAuth provider id");
	check(youtube.authorizeUrl.host() == "accounts.google.com", "YouTube OAuth authorize host");
	check(youtube.tokenUrl.host() == "oauth2.googleapis.com", "YouTube OAuth token host");
	check(youtube.scopes.contains("https://www.googleapis.com/auth/youtube.force-ssl"), "YouTube OAuth live scope");
	check(!oauthUsesPublisherRelay(TargetAuthMode::YouTubeOAuth), "YouTube keeps its current direct OAuth path");
	const OAuthClientCredentials bundledYouTube = oauthBundledClientCredentials(TargetAuthMode::YouTubeOAuth);
	check(oauthHasBundledClientCredentials(TargetAuthMode::YouTubeOAuth) == bundledYouTube.isComplete(),
	      "YouTube bundled OAuth availability matches credential completeness");
	check(!oauthBundledClientCredentials(TargetAuthMode::TwitchOAuth).hasAny(),
	      "Twitch never reads desktop bundled credentials");
	const OAuthClientCredentials defaultYouTube = oauthEffectiveClientCredentials(
		TargetAuthMode::YouTubeOAuth, QString(), QString());
	check(defaultYouTube.clientId == bundledYouTube.clientId &&
	      defaultYouTube.clientSecret == bundledYouTube.clientSecret,
	      "empty target credentials use the bundled YouTube OAuth application");
	const OAuthClientCredentials partialCustom = oauthEffectiveClientCredentials(
		TargetAuthMode::YouTubeOAuth, QStringLiteral("custom-client"), QString());
	check(partialCustom.clientId == "custom-client" && partialCustom.clientSecret.isEmpty() &&
	      !partialCustom.isComplete(),
	      "partial custom credentials never mix with bundled publisher credentials");
	const OAuthClientCredentials fullCustom = oauthEffectiveClientCredentials(
		TargetAuthMode::YouTubeOAuth, QStringLiteral("custom-client"), QStringLiteral("custom-secret"));
	check(fullCustom.clientId == "custom-client" && fullCustom.clientSecret == "custom-secret" &&
	      fullCustom.isComplete(),
	      "complete custom credentials override bundled publisher credentials");
	check(oauthHasUsableClientCredentials(TargetAuthMode::YouTubeOAuth, QStringLiteral("custom-client"),
					       QString(), QStringLiteral("DSK Multistream/oauth-client-secret/target")),
	      "a custom Client ID plus a saved DSK Client Secret reference is usable in dock state");
	check(!oauthHasUsableClientCredentials(TargetAuthMode::YouTubeOAuth, QStringLiteral("custom-client"),
						QString(), QString()),
	      "a partial custom OAuth application never falls back to bundled credentials");
	check(!oauthHasUsableClientCredentials(TargetAuthMode::YouTubeOAuth, QString(), QString(),
						QStringLiteral("DSK Multistream/oauth-client-secret/target")),
	      "a Client Secret reference without its custom Client ID is unusable");

	const QUrl url = oauthAuthorizeUrl(youtube, "client-id", QUrl("http://localhost:17371/callback"), "state-value", "challenge-value");
	const QString query = url.query(QUrl::FullyDecoded);
	check(query.contains("client_id=client-id"), "OAuth URL includes client id");
	check(query.contains("scope=https://www.googleapis.com/auth/youtube.force-ssl"), "OAuth URL includes scope");
	check(query.contains("code_challenge=challenge-value"), "OAuth URL includes PKCE challenge");
	check(query.contains("access_type=offline"), "YouTube OAuth URL requests offline access");
}

void testYouTubeApiWarningHelpers()
{
	using namespace dsk;

	OutputTarget youtube;
	youtube.platformId = "youtube";
	youtube.state = TargetState::Live;
	youtube.lastError = "YouTube token refresh failed: invalid_grant";
	check(isYouTubeApiWarningText(youtube.lastError), "YouTube invalid_grant is API warning text");
	check(targetHasLiveYouTubeApiWarning(youtube), "live YouTube invalid_grant is live warning");
	check(targetHasExpiredYouTubeLoginWarning(youtube), "invalid_grant is expired login warning");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("Reconnect YouTube login"),
	      "invalid_grant user text asks for reconnect");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("remains in preparation"),
	      "invalid_grant user text explains YouTube preparation state");
	check(liveYouTubeApiWarningRowText(youtube.lastError) == "RTMP only - login expired",
	      "invalid_grant row text distinguishes RTMP from YouTube Live");

	check(userFacingYouTubePreflightWarningText("YouTube broadcast start blocked: OBS already uses the selected input.") ==
		      QStringLiteral("The OBS native stream is already using this YouTube key."),
	      "a native key conflict keeps the specific reason after preflight ends");
	youtube.lastError = "YouTube broadcast start blocked: confirm the broadcast before sending.";
	check(platformStateForYouTubeApiWarningText(youtube.lastError) == PlatformLiveState::MultipleBroadcasts &&
	      userFacingYouTubePreflightWarningText(youtube.lastError).contains("before video is sent"),
	      "the dock must keep a required confirmation open even when there is only one choice");
	youtube.lastError = "YouTube broadcast lookup found no broadcasts ready for selection.";
	check(platformStateForYouTubeApiWarningText(youtube.lastError) != PlatformLiveState::MultipleBroadcasts &&
	      userFacingYouTubePreflightWarningText(youtube.lastError).contains("Video was not sent"),
	      "an empty list cannot ask the user to select a nonexistent broadcast");
	youtube.lastError = "YouTube broadcast start blocked: this key is in use by another live or starting broadcast.";
	check(platformStateForYouTubeApiWarningText(youtube.lastError) == PlatformLiveState::Failed &&
	      userFacingYouTubePreflightWarningText(youtube.lastError).contains("live or starting"),
	      "preflight reports the specific reason video was not sent");
	youtube.lastError = "YouTube broadcast start blocked: could not verify another broadcast on this key.";
	check(platformStateForYouTubeApiWarningText(youtube.lastError) == PlatformLiveState::Failed &&
	      userFacingYouTubePreflightWarningText(youtube.lastError).contains("Could not verify"),
	      "preflight reports the specific reason video was not sent");
	{
		auto blocked = youtube;
		blocked.state = TargetState::Error;
		blocked.lastError = userFacingYouTubePreflightWarningText(youtube.lastError);
		TargetRuntimeStatus failed;
		failed.transport = TransportState::Failed;
		failed.platform = PlatformLiveState::Failed;
		check(!targetHasYouTubeApiWarning(blocked) && runtimeStatusDetail(blocked, failed) == blocked.lastError,
		      "a stopped preflight must retain its cause and never report a connected RTMP session");
	}
	youtube.lastError = "YouTube broadcast start blocked: selected broadcast settings changed.";
	check(userFacingYouTubePreflightWarningText(youtube.lastError).contains("Auto-start") &&
	      platformStateForYouTubeApiWarningText(youtube.lastError) != PlatformLiveState::MultipleBroadcasts,
	      "changed settings terminate the previous selection before sending");
	youtube.lastError = "YouTube broadcast start blocked: multiple active broadcasts";
	check(targetHasYouTubeApiWarning(youtube), "multiple broadcasts is API warning");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("Multiple YouTube broadcasts"),
	      "multiple broadcasts user text");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("DSK Streaming"),
	      "multiple broadcasts are selected in DSK Streaming");
	check(!userFacingYouTubeApiWarningText(youtube.lastError).contains("YouTube Studio"),
	      "multiple broadcasts do not send users to YouTube Studio for selection");
	check(userFacingYouTubePreflightWarningText(youtube.lastError).contains("before video is sent"),
	      "preflight multiple-broadcast text does not claim RTMP is already connected");

	youtube.lastError = "YouTube previous broadcast reuse failed while binding the reusable stream";
	check(targetHasYouTubeApiWarning(youtube), "previous broadcast reuse failure is an API warning");
	check(userFacingYouTubePreflightWarningText(youtube.lastError).contains("previous settings"),
	      "previous broadcast reuse failure has a specific preflight explanation");
	check(liveYouTubeApiWarningRowText(youtube.lastError).contains("reuse failed"),
	      "previous broadcast reuse failure has a specific row status");

	youtube.lastError =
		"YouTube broadcast start blocked: another broadcast using this stream key has Auto-start enabled";
	check(userFacingYouTubePreflightWarningText(youtube.lastError).contains("Video was not sent"),
	      "preflight Auto-start conflict text confirms that no video left OBS");

	youtube.lastError = "YouTube broadcast start blocked: selected broadcast is no longer available";
	check(targetHasYouTubeApiWarning(youtube), "unavailable selected broadcast is API warning");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("selected broadcast is no longer available"),
	      "unavailable selected broadcast is explained");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("DSK Streaming"),
	      "unavailable selected broadcast asks for another DSK Streaming choice");
	check(liveYouTubeApiWarningRowText(youtube.lastError) == "Live signal - selected broadcast unavailable",
	      "unavailable selected broadcast has a focused live row label");

	youtube.lastError = "YouTube broadcast lookup blocked: the upcoming broadcast list exceeded 10 pages";
	check(targetHasYouTubeApiWarning(youtube), "truncated broadcast lookup is API warning");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("Too many scheduled broadcasts"),
	      "truncated broadcast lookup fails closed with corrective guidance");
	check(liveYouTubeApiWarningRowText(youtube.lastError) == "Live signal - broadcast list too large",
	      "truncated broadcast lookup has a focused live row label");

	youtube.lastError = "YouTube archive rotation failed: next broadcast creation failed";
	check(targetHasLiveYouTubeApiWarning(youtube), "archive rotation failure is a live YouTube warning");
	check(userFacingYouTubeApiWarningText(youtube.lastError).contains("remains live"),
	      "archive rotation warning confirms that the current frame is safe");
	check(liveYouTubeApiWarningRowText(youtube.lastError) == "YouTube Live - retrying",
	      "archive rotation warning keeps the live state visible");

	OutputTarget twitch = youtube;
	twitch.platformId = "twitch";
	check(!targetHasYouTubeApiWarning(twitch), "non-YouTube target ignores YouTube warning text");
}

void testRuntimeStatusHelpers()
{
	using namespace dsk;

	OutputTarget youtube;
	youtube.id = "yt-runtime";
	youtube.platformId = "youtube";
	youtube.authMode = TargetAuthMode::YouTubeOAuth;
	youtube.state = TargetState::Live;
	youtube.enabled = true;

	TargetRuntimeStatus runtime;
	runtime.targetId = youtube.id;
	runtime.sessionSerial = 7;
	runtime.transport = TransportState::Active;
	runtime.platform = PlatformLiveState::RtmpSignalOnly;
	check(runtimeTransportIsRunning(runtime), "active runtime is running");
	check(runtimeStatusLabel(youtube, runtime) == "RTMP only", "YouTube RTMP-only runtime is not labeled YouTube Live");
	check(runtimeStatusDetail(youtube, runtime).contains("checking YouTube"), "YouTube RTMP-only detail explains platform check");

	runtime.platform = PlatformLiveState::Live;
	check(runtimeStatusLabel(youtube, runtime) == "YouTube Live", "YouTube platform live is labeled explicitly");
	check(runtimeStatusDetail(youtube, runtime) == "YouTube broadcast is live", "YouTube platform live detail");

	runtime.platform = PlatformLiveState::AuthExpired;
	runtime.transportMessage = "RTMP sending";
	runtime.platformMessage = "RTMP connected - reconnect YouTube login";
	check(runtimeStatusLabel(youtube, runtime) == "RTMP only", "YouTube auth warning distinguishes platform state");
	check(runtimeStatusDetail(youtube, runtime).contains("reconnect YouTube login"), "YouTube auth warning detail");

	youtube.lastError = "YouTube token refresh failed: invalid_grant";
	check(runtimeStatusLabel(youtube, runtime) == "RTMP only", "live YouTube auth error keeps RTMP-only label");
	check(runtimeStatusDetail(youtube, runtime).contains("reconnect YouTube login"),
	      "live YouTube auth error keeps runtime platform detail");
	youtube.lastError.clear();

	OutputTarget twitch = youtube;
	twitch.platformId = "twitch";
	runtime.platform = PlatformLiveState::NotApplicable;
	runtime.platformMessage.clear();
	runtime.lastUserMessage.clear();
	check(runtimeStatusLabel(twitch, runtime) == "RTMP sending", "Twitch active runtime uses transport label");
}

void testOutputSignalPolicy()
{
	for (const QString &signal : {QStringLiteral("starting"), QStringLiteral("start"),
				      QStringLiteral("activate"), QStringLiteral("reconnect"),
				      QStringLiteral("reconnect_success")}) {
		check(dsk::shouldIgnoreOutputSignalDuringPendingRelease(signal),
		      qPrintable(QStringLiteral("pending output release ignores stale %1 signals").arg(signal)));
	}

	for (const QString &signal : {QStringLiteral("stopping"), QStringLiteral("deactivate"),
				      QStringLiteral("stop")}) {
		check(!dsk::shouldIgnoreOutputSignalDuringPendingRelease(signal),
		      qPrintable(QStringLiteral("pending output release preserves %1 cleanup signals").arg(signal)));
	}

	check(dsk::shouldRetryYouTubePreferredBroadcastAfterRtmp(false, true, 0),
	      "a newly connected RTMP signal retries a transient missing preferred YouTube broadcast");
	check(dsk::shouldRetryYouTubePreferredBroadcastAfterRtmp(false, true, 4),
	      "the preferred YouTube broadcast remains retryable through the propagation window");
	check(!dsk::shouldRetryYouTubePreferredBroadcastAfterRtmp(false, true, 5),
	      "the preferred YouTube broadcast retry window is bounded");
	check(!dsk::shouldRetryYouTubePreferredBroadcastAfterRtmp(true, true, 0),
	      "preflight never retries an unavailable explicit YouTube broadcast");
	check(!dsk::shouldRetryYouTubePreferredBroadcastAfterRtmp(false, false, 0),
	      "a missing RTMP signal never hides an unavailable YouTube broadcast");
}

void testStreamControlsState()
{
	dsk::OutputTarget target;
	target.enabled = true;
	target.startWithAll = true;
	target.state = dsk::TargetState::Stopped;
	dsk::TargetRuntimeStatus runtime;
	check(dsk::targetCanStartWithAll(target, runtime), "stopped included target enables Start All");

	target.state = dsk::TargetState::Stopping;
	check(!dsk::targetCanStartWithAll(target, runtime), "stopping target does not enable Start All");
	check(dsk::targetBlocksStartAll(target, runtime), "stopping included target blocks Start All");
	target.state = dsk::TargetState::Starting;
	check(!dsk::targetCanStartWithAll(target, runtime), "starting target does not enable Start All");
	check(dsk::targetBlocksStartAll(target, runtime), "starting included target blocks Start All");
	target.state = dsk::TargetState::Live;
	check(!dsk::targetCanStartWithAll(target, runtime), "live target does not enable Start All");
	check(!dsk::targetBlocksStartAll(target, runtime), "stable live target does not block other Start All targets");

	target.state = dsk::TargetState::Stopped;
	runtime.transport = dsk::TransportState::Stopping;
	check(!dsk::targetCanStartWithAll(target, runtime), "stopping runtime does not enable Start All");
	check(dsk::targetBlocksStartAll(target, runtime), "stopping included runtime blocks Start All");
	runtime.transport = dsk::TransportState::Connected;
	check(!dsk::targetCanStartWithAll(target, runtime), "connected runtime does not enable Start All");
	runtime.transport = dsk::TransportState::Idle;
	target.enabled = false;
	check(!dsk::targetCanStartWithAll(target, runtime), "disabled target does not enable Start All");
	target.enabled = true;
	target.startWithAll = false;
	check(!dsk::targetCanStartWithAll(target, runtime), "excluded target does not enable Start All");

	dsk::OutputTarget twitch;
	twitch.platformId = QStringLiteral("twitch");
	twitch.enabled = true;
	twitch.startWithAll = true;
	check(dsk::targetCanStartWithAll(twitch, runtime, false),
	      "an independent Twitch target remains eligible outside Dual Format");
	check(!dsk::targetCanStartWithAll(twitch, runtime, true),
	      "Dual Format excludes the independent Twitch target from Start All");
	check(!dsk::targetBlocksStartAll(twitch, runtime, true),
	      "a suppressed Twitch target cannot block other Start All destinations");
	check(dsk::shouldSuppressIndependentTwitchTarget(twitch, true),
	      "Dual Format suppresses independent Twitch transport");
	check(dsk::shouldBlockIndependentTwitchStart(twitch, true, false),
	      "Dual Format blocks a new independent Twitch start");
	check(!dsk::shouldBlockIndependentTwitchStart(twitch, true, true),
	      "Dual Format keeps an already-running independent Twitch target stoppable");
	twitch.platformId = QStringLiteral("youtube");
	check(!dsk::shouldSuppressIndependentTwitchTarget(twitch, true),
	      "Dual Format does not suppress non-Twitch targets");

	check(dsk::twitchDualFormatState(QStringLiteral("youtube"), true, QStringLiteral("canvas-1"),
					 QStringLiteral("canvas-1")) == dsk::TwitchDualFormatState::NotTwitch,
	      "a non-Twitch OBS service cannot enter Twitch Dual Format");
	check(dsk::twitchDualFormatState(QStringLiteral("twitch"), true, QStringLiteral("canvas-1"), {}) ==
		      dsk::TwitchDualFormatState::VerticalCanvasUnavailable,
	      "Twitch Dual Format requires a prepared DSK Vertical canvas");
	check(dsk::twitchDualFormatState(QStringLiteral("twitch"), false, QStringLiteral("canvas-1"),
					 QStringLiteral("canvas-1")) ==
		      dsk::TwitchDualFormatState::EnhancedBroadcastingDisabled,
	      "Twitch Dual Format requires Enhanced Broadcasting");
	check(dsk::twitchDualFormatState(QStringLiteral("twitch"), true, QStringLiteral("other-canvas"),
					 QStringLiteral("canvas-1")) ==
		      dsk::TwitchDualFormatState::VerticalCanvasNotSelected,
	      "Twitch Dual Format requires DSK Vertical as Additional Canvas");
	check(dsk::twitchDualFormatState(QStringLiteral("twitch"), true, QStringLiteral("canvas-1"),
					 QStringLiteral("canvas-1")) == dsk::TwitchDualFormatState::Ready,
	      "matching Twitch Enhanced Broadcasting settings enable Dual Format");
	check(dsk::isObsNativeTwitchService(QStringLiteral("Twitch"), QStringLiteral("rtmp_common"),
					    QStringLiteral("rtmp_common")),
	      "the OBS built-in Twitch service is recognized as native Twitch");
	check(!dsk::isObsNativeTwitchService(QStringLiteral("Twitch"), QStringLiteral("rtmp_custom"),
					     QStringLiteral("rtmp_custom")),
	      "a custom RTMP service is not treated as OBS native Twitch");
	check(!dsk::isObsNativeTwitchService(QStringLiteral("My Twitch Backup"), QStringLiteral("rtmp_common"),
					     QStringLiteral("rtmp_common")),
	      "a Twitch substring does not impersonate the OBS native Twitch service");

	twitch.platformId = QStringLiteral("custom");
	twitch.authMode = dsk::TargetAuthMode::ManualRtmp;
	twitch.serverUrl = QStringLiteral("rtmp://live.twitch.tv/app");
	check(dsk::isTwitchOutputTarget(twitch),
	      "a custom manual target using Twitch's canonical ingest host is recognized as Twitch");
	twitch.serverUrl = QStringLiteral("rtmps://iad05.contribute.live-video.net/app");
	check(dsk::isTwitchOutputTarget(twitch),
	      "a custom manual target using a regional Twitch ingest host is recognized as Twitch");
	twitch.platformId = QStringLiteral("kick");
	twitch.authMode = dsk::TargetAuthMode::KickOAuth;
	twitch.serverUrl = QStringLiteral("rtmps://example.global-contribute.live-video.net/app");
	check(!dsk::isTwitchOutputTarget(twitch),
	      "an explicit Kick OAuth target is not reclassified as Twitch by its shared ingest host");
	twitch.platformId = QStringLiteral("custom");
	twitch.authMode = dsk::TargetAuthMode::ManualRtmp;
	twitch.serverUrl = QStringLiteral("rtmps://live.twitch.tv.example.invalid/app");
	check(!dsk::isTwitchOutputTarget(twitch),
	      "a lookalike Twitch hostname is not classified as Twitch");
	check(dsk::shouldDeferVerticalCanvasRelease(true, false),
	      "an active native Dual Format stream defers vertical canvas release");
	check(!dsk::shouldDeferVerticalCanvasRelease(true, true),
	      "OBS shutdown may release the vertical canvas after outputs are stopping");
	check(!dsk::shouldDeferVerticalCanvasRelease(false, false),
	      "an idle native stream does not defer vertical canvas release");

	check(dsk::obsNativeCanStartWithAll(true, false, false, true), "idle OBS native stream enables Start All");
	check(!dsk::obsNativeCanStartWithAll(true, false, true, true),
	      "transitioning OBS native stream does not enable Start All");
	check(!dsk::obsNativeCanStartWithAll(true, true, false, true), "active OBS native stream does not enable Start All");
	check(!dsk::obsNativeCanStartWithAll(false, false, false, true),
	      "unavailable OBS native stream does not enable Start All");
	check(!dsk::obsNativeCanStartWithAll(true, false, false, false),
	      "OBS native stream excluded from Start All stays stopped");
	check(!dsk::allControlState(0, false, dsk::obsNativeCanStartWithAll(true, false, false, false), false, false,
				    false, false, false)
		       .enabled,
	      "Start All is unavailable when excluded OBS is the only destination");
	check(dsk::allControlState(1, false, dsk::obsNativeCanStartWithAll(true, false, false, false), false, false,
				   false, false, false)
		      .enabled,
	      "Start All still starts DSK destinations when OBS is excluded");

	check(!dsk::obsNativeServiceConfigured(false, false, false, false),
	      "an empty OBS service object is not a configured native stream");
	check(dsk::obsNativeServiceConfigured(true, false, false, false),
	      "an OBS service name configures native streaming");
	check(dsk::obsNativeServiceConfigured(false, false, true, false),
	      "an OBS server configures native streaming");
	check(!dsk::obsNativeRowAvailable(true, true, false, false, false),
	      "hidden idle OBS stream has no control row");
	check(dsk::obsNativeRowAvailable(true, true, true, false, false) &&
		      dsk::obsNativeRowAvailable(true, true, false, true, false),
	      "hidden OBS stream stays visible while running or changing state");
	check(dsk::obsNativeRowAvailable(true, true, false, false, true),
	      "a probed OBS service displays the native stream row");
	check(dsk::obsNativeRowAvailable(false, false, true, false, true),
	      "an active OBS stream remains controllable when its service probe fails");
	check(dsk::obsNativeRowAvailable(false, false, false, true, true),
	      "an OBS transition remains visible while its service probe is unavailable");
	check(!dsk::obsNativeRowAvailable(true, false, false, false, true),
	      "an empty inactive OBS service does not display a native stream row");

	const dsk::AllControlState ready =
		dsk::allControlState(2, false, false, false, false, false, false, false);
	check(!ready.stopMode && ready.enabled, "idle included targets show an enabled Start All control");

	const dsk::AllControlState obsLive =
		dsk::allControlState(0, false, false, true, false, true, false, false);
	check(obsLive.stopMode && obsLive.enabled, "an active OBS stream changes the all control to Stop All");

	const dsk::AllControlState targetLive =
		dsk::allControlState(0, false, false, false, false, false, true, false);
	check(targetLive.stopMode && targetLive.enabled, "a running DSK target changes the all control to Stop All");

	const dsk::AllControlState targetStopping =
		dsk::allControlState(0, true, false, false, false, false, false, true);
	check(targetStopping.stopMode && !targetStopping.enabled,
	      "a stopping-only target keeps Stop All visible but prevents a duplicate stop");

	const dsk::AllControlState obsStarting =
		dsk::allControlState(0, true, false, false, true, true, false, false);
	check(obsStarting.stopMode && obsStarting.enabled,
	      "an OBS start transition can be cancelled using Stop All");
	const auto obsStopping = dsk::allControlState(2, false, true, false, true, false, false, false);
	check(obsStopping.stopMode && !obsStopping.enabled,
	      "a pending OBS stop prevents starting or stopping again");
}

void testVisibleRefreshGate()
{
	dsk::VisibleRefreshGate gate;
	check(gate.isDirty(), "a newly constructed page needs its first refresh");
	check(!gate.takeIfVisible(false), "a hidden page defers its pending refresh");
	check(gate.isDirty(), "a hidden page keeps the pending refresh dirty");
	check(gate.takeIfVisible(true), "showing a dirty page consumes exactly one refresh");
	check(!gate.isDirty(), "a visible refresh clears the dirty state");
	check(!gate.takeIfVisible(true), "an unchanged visible page does not refresh again");
	gate.markDirty();
	gate.markDirty();
	check(gate.takeIfVisible(true), "a burst of changes coalesces into one visible refresh");
	check(!gate.takeIfVisible(true), "a coalesced refresh is consumed only once");
}

void testSecretStoreHelpers()
{
	using namespace dsk;

	check(SecretStore::streamKeyCredentialRef("target-1") == "DSK Multistream/stream-key/target-1", "stream key credential ref");
	check(SecretStore::oauthClientSecretCredentialRef("target-1") == "DSK Multistream/oauth-client-secret/target-1", "OAuth client secret credential ref");
#ifdef _WIN32
	check(SecretStore::isAvailable(), "Windows secret store is available");

	SecretStore secrets;
	QString error;
	QString loaded;
	const QString oversized = QString(4096, QLatin1Char('x'));
	check(!secrets.writeSecret(QStringLiteral("DSK Multistream/test/oversized"), oversized, &error),
	      "Windows secret store rejects oversized secrets before CredWrite");
	check(error.contains("too large"), "oversized secret returns a readable error");

	if (!qEnvironmentVariableIsSet("DSK_TEST_LIVE_SECRET_STORE"))
		return;

	const QString ref = QStringLiteral("DSK Multistream/test/%1")
				    .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
	const QString value = QStringLiteral("test-stream-key-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
	check(secrets.writeSecret(ref, value, &error), "Windows secret store writes a test secret");
	check(error.isEmpty(), "secret write has no error");
	check(secrets.readSecret(ref, &loaded, &error), "Windows secret store reads a test secret");
	check(loaded == value, "Windows secret store preserves secret value");
	check(secrets.deleteSecret(ref, &error), "Windows secret store deletes a test secret");
	loaded.clear();
	check(!secrets.readSecret(ref, &loaded, &error), "deleted test secret is not readable");
#else
	check(!SecretStore::isAvailable(), "non-Windows secret store is unavailable");
#endif
}

void testDataFiles()
{
	QFile presetsFile("data/presets/platforms.json");
	check(presetsFile.open(QIODevice::ReadOnly), "open platform preset json");
	const QJsonDocument document = QJsonDocument::fromJson(presetsFile.readAll());
	check(document.isObject(), "platform preset json object");

	const QJsonObject root = document.object();
	check(root.value("schemaVersion").toInt() == 1, "platform preset schema version");
	const QJsonArray platforms = root.value("platforms").toArray();
	check(platforms.size() == 4, "platform preset json has four public platforms");
	dsk::PlatformPresetRegistry registry;
	check(registry.presets().size() == platforms.size(), "runtime registry and preset json have the same size");

	QSet<QString> ids;
	for (const QJsonValue &value : platforms) {
		check(value.isObject(), "platform item is object");
		const QJsonObject object = value.toObject();
		const QString id = object.value("id").toString();
		check(!id.isEmpty(), "platform id exists");
		check(!ids.contains(id), "platform id unique");
		ids.insert(id);
		check(!object.value("name").toString().isEmpty(), "platform name exists");
		check(object.contains("defaultServer"), "platform defaultServer exists");
		check(object.contains("helpUrl"), "platform helpUrl exists");
		check(object.contains("recommendedOutput"), "platform recommendedOutput exists");
		check(object.contains("horizontalBitrateKbps"), "platform horizontalBitrateKbps exists");
		check(object.contains("verticalBitrateKbps"), "platform verticalBitrateKbps exists");
		check(object.contains("note"), "platform note exists");
		check(object.contains("verticalCommon"), "platform verticalCommon exists");

		const dsk::PlatformPreset preset = registry.presetById(id);
		check(preset.id == id, qPrintable(QString("runtime preset id matches json for %1").arg(id)));
		check(preset.displayName == object.value("name").toString(),
		      qPrintable(QString("runtime preset name matches json for %1").arg(id)));
		check(preset.defaultServer == object.value("defaultServer").toString(),
		      qPrintable(QString("runtime preset server matches json for %1").arg(id)));
		check(preset.helpUrl == object.value("helpUrl").toString(),
		      qPrintable(QString("runtime preset help URL matches json for %1").arg(id)));
		check(preset.recommendedOutput == object.value("recommendedOutput").toString(),
		      qPrintable(QString("runtime preset output matches json for %1").arg(id)));
		check(preset.horizontalBitrateKbps == object.value("horizontalBitrateKbps").toInt(),
		      qPrintable(QString("runtime horizontal bitrate matches json for %1").arg(id)));
		check(preset.verticalBitrateKbps == object.value("verticalBitrateKbps").toInt(),
		      qPrintable(QString("runtime vertical bitrate matches json for %1").arg(id)));
		check(preset.note == object.value("note").toString(),
		      qPrintable(QString("runtime preset note matches json for %1").arg(id)));
		check(preset.verticalCommon == object.value("verticalCommon").toBool(),
		      qPrintable(QString("runtime vertical flag matches json for %1").arg(id)));
	}

	for (const QString &required : {"twitch", "youtube", "kick", "custom"})
		check(ids.contains(required), qPrintable(QString("required platform %1 exists").arg(required)));
	check(!ids.contains("tiktok"), "public presets do not advertise a dedicated TikTok target");

	const QSet<QString> en = localeKeys("data/locale/en-US.ini");
	const QSet<QString> ja = localeKeys("data/locale/ja-JP.ini");
	check(!en.isEmpty(), "en-US locale has keys");
	check(en == ja, "locale key sets match");
}

QJsonObject youtubeTestBroadcast(const QString &id, const QString &streamId,
				 const QString &lifeCycleStatus = QStringLiteral("ready"))
{
	return QJsonObject{
		{QStringLiteral("id"), id},
		{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("boundStreamId"), streamId}}},
		{QStringLiteral("status"), QJsonObject{{QStringLiteral("lifeCycleStatus"), lifeCycleStatus}}},
	};
}

QJsonObject youtubeTestStream(const QString &id, const QString &streamName,
			      const QString &streamStatus = QStringLiteral("active"))
{
	return QJsonObject{
		{QStringLiteral("id"), id},
		{QStringLiteral("status"), QJsonObject{{QStringLiteral("streamStatus"), streamStatus}}},
		{QStringLiteral("cdn"),
		 QJsonObject{{QStringLiteral("ingestionInfo"),
			      QJsonObject{{QStringLiteral("streamName"), streamName}}}}},
	};
}

void testYouTubeBroadcastSelection()
{
	using namespace dsk;

	QHash<QString, QJsonObject> streams;
	streams.insert(QStringLiteral("stream-a"), youtubeTestStream(QStringLiteral("stream-a"), QStringLiteral("key-a")));
	streams.insert(QStringLiteral("stream-b"), youtubeTestStream(QStringLiteral("stream-b"), QStringLiteral("key-b")));

	{
		const auto firstStream = streams.value("stream-a");
		const auto secondStream = streams.value("stream-b");
		const auto replacement = youtubeTestStream("stream-a", "replacement-key");
		check(youtubeBroadcastStreamsById({firstStream, secondStream, firstStream}) == streams &&
		      youtubeBroadcastStreamsById({firstStream, replacement}).isEmpty() &&
		      youtubeBroadcastStreamsById({replacement, firstStream}).isEmpty() &&
		      youtubeBroadcastStreamsById({firstStream, QJsonObject{}}).isEmpty(),
		      "contradictory or missing stream IDs cannot choose a key based on response order");
		const auto id = QStringLiteral("review-broadcast");
		auto selected = youtubeTestBroadcast(id, QStringLiteral("stream-a"));
		selected["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", "private"}};
		selected["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", false}};
		for (const auto &state : {"active", "inactive", "ready", "error", ""}) {
			const QHash<QString, QJsonObject> input{{"stream-a", youtubeTestStream("stream-a", "key-a", state)}};
			check(youtubeAutoStartInputIdle(selected, input) ==
				      (QString::fromLatin1(state) == "inactive" || QString::fromLatin1(state) == "ready"),
			      "Auto-start edits require a known idle input");
		}
		check(!youtubeAutoStartInputIdle(selected, {}), "an unknown input cannot authorize changing Auto-start");
		// Regression: a previous Multistream reservation used to prevent even
		// looking up the event created by Comment Viewer.
		auto other = selected;
		other["id"] = "other";
		other["contentDetails"] = QJsonObject{{"boundStreamId", "stream-b"}, {"enableAutoStart", false}};
		const auto initial = [&](const QJsonArray &events, const QString &pin, const QString &viewer,
					 bool force = false) {
			return selectYouTubeStartCandidate(events, streams, "key-a", pin, viewer, force);
		};
		const auto replacementChoice = initial({selected}, "previous", id);
		check(replacementChoice.state == YouTubeBroadcastSelectionState::Selected &&
		      replacementChoice.broadcast.value("id") == id && replacementChoice.streamKey == "key-a",
		      "a stale pin cannot hide a single usable private Viewer event on the saved key");
		check(initial({selected}, id, {}).state == YouTubeBroadcastSelectionState::Selected &&
		      initial({selected}, {}, {}).state == YouTubeBroadcastSelectionState::Selected,
		      "a single matching reservation can start without the Viewer");
		for (const auto &events : {QJsonArray{selected, other}, QJsonArray{other, selected}}) {
			const auto choices = initial(events, "other", id);
			check(choices.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts &&
			      choices.candidates.size() == 2 && choices.streamKey.isEmpty(),
			      "neither a prepared nor a Viewer ID overrides multiple usable broadcasts");
			YouTubeBroadcastReview dialog;
			check(dialog.offer(choices.candidates, streams, "key-a").size() == 2 && dialog.approve(id) &&
			      dialog.matches(selectYouTubeBroadcast(events, streams, "key-a", id,
								     YouTubeBroadcastSelectionMode::Preflight)) &&
			      !dialog.matches(selectYouTubeBroadcast(events, streams, "key-a", "other",
								      YouTubeBroadcastSelectionMode::Preflight)),
			      "a reviewed alternative is bound to its exact ID on recheck");
		}
		YouTubeBroadcastReview edited;
		edited.offer({selected}, streams, "key-a");
		check(edited.approve(id), "the displayed broadcast can be approved for editing");
		auto beforeEdit = selectYouTubeBroadcast({selected}, streams, "key-a", id,
							 YouTubeBroadcastSelectionMode::Preflight);
		auto afterEdit = beforeEdit;
		afterEdit.broadcast["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", "unlisted"}};
		afterEdit.broadcast["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", true}};
		edited.rememberUpdatedSelection(afterEdit);
		check(!edited.matches(beforeEdit) && edited.matches(afterEdit),
		      "RTMP requires the requested visibility and Auto-start to be confirmed by a fresh lookup");
		auto wrongBinding = afterEdit;
		wrongBinding.broadcast["contentDetails"] = QJsonObject{{"boundStreamId", "stream-b"}, {"enableAutoStart", true}};
		check(!edited.matches(wrongBinding), "an updated broadcast must still have its original binding");
		auto foreign = selected;
		foreign["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", "public"}};
		for (const auto &choice : {initial({foreign}, {}, {}), initial({other}, id, "other"),
					   initial({selected}, {}, "not-listed"), initial({selected}, {}, id, true),
					   initial({selected}, "previous", {})}) {
			check(choice.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
			      choice.candidates.size() == 1 && choice.streamKey.isEmpty(),
			      "unknown public, switched-key, missing or explicitly retired preferences require review");
		}
		for (const auto *privacy : {"public", "unlisted", "private"}) {
			auto viewerEvent = selected;
			viewerEvent["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", privacy}};
			const auto choice = initial({viewerEvent}, "previous", id);
			YouTubeBroadcastReview automatic;
			const bool privateEvent = QString::fromLatin1(privacy) == QStringLiteral("private");
			check(canSkipYouTubeViewerBroadcastSelection(choice, id) == privateEvent &&
			      automatic.rememberAutomaticSelection(choice) == privateEvent &&
			      automatic.matches(choice) == privateEvent,
			      "only a sole private Viewer event on the saved key can bypass review");
			const auto samePin = initial({viewerEvent}, id, id);
			check(canSkipYouTubeViewerBroadcastSelection(samePin, id) == privateEvent,
			      "a matching prepared pin cannot bypass Viewer visibility review");
			if (privateEvent) {
				auto changed = choice;
				changed.broadcast["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", true}};
				check(!automatic.matches(changed), "a Viewer event with changed Auto-start must be reviewed");
				changed = choice;
				changed.broadcast["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", "public"}};
				check(!automatic.matches(changed), "a Viewer event that becomes public fails revalidation");
			} else {
				check(choice.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
				      choice.candidates.size() == 1 && choice.streamKey.isEmpty(),
				      "public and unlisted Viewer events are offered for review");
			}
			check(!canSkipYouTubeViewerBroadcastSelection(initial({viewerEvent, other}, {}, id), id) &&
			      !canSkipYouTubeViewerBroadcastSelection(choice, "different"),
			      "the Viewer shortcut never bypasses other candidates or an ID mismatch");
		}
		check(initial({foreign}, id, {}).state == YouTubeBroadcastSelectionState::Selected,
		      "an exact prepared reservation proceeds to the saved visibility and binding check");
		auto unready = other;
		unready["contentDetails"] = QJsonObject{};
		const auto incomplete = initial({selected, unready, selected}, {}, id);
		YouTubeBroadcastReview reviewIncomplete;
		check(incomplete.candidates.size() == 2 && incomplete.streamKey.isEmpty() &&
		      reviewIncomplete.offer(incomplete.candidates, streams, "key-a").size() == 2 &&
		      !reviewIncomplete.approve("other") && reviewIncomplete.approve(id) &&
		      initial({selected, foreign}, {}, id).candidates.isEmpty(),
		      "unbound events are visible but disabled, duplicate pages collapse and contradictions block");
		auto blocked = other;
		blocked["id"] = "blocked";
		blocked["status"] = QJsonObject{{"lifeCycleStatus", "live"}, {"privacyStatus", "private"}};
		auto secondLive = blocked;
		secondLive["id"] = "also-live";
		const auto liveChoices = initial({selected, blocked, secondLive}, {}, id);
		YouTubeBroadcastReview reviewLive;
		check(liveChoices.streamKey.isEmpty() && reviewLive.offer(liveChoices.candidates, streams, "key-a").size() == 3 &&
		      !reviewLive.approve("blocked") && !reviewLive.approve("also-live") && reviewLive.approve(id),
		      "conflicting live bindings stay visible and cannot be approved");
		for (bool shared : {false, true}) {
			for (bool firstAuto : {false, true}) {
				for (bool secondAuto : {false, true}) {
					auto first = selected;
					auto second = other;
					first["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", firstAuto}};
					second["contentDetails"] = QJsonObject{{"boundStreamId", shared ? "stream-a" : "stream-b"},
									       {"enableAutoStart", secondAuto}};
					for (const auto &events : {QJsonArray{first, second}, QJsonArray{second, first}}) {
						const auto choice = initial(events, id, id);
						check(choice.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts &&
						      choice.streamKey.isEmpty(), "two events always require an explicit choice");
						for (const auto &row : choice.candidates) {
							YouTubeBroadcastReview dialog;
							const auto options = dialog.offer(choice.candidates, streams, "key-a");
							const auto rowId = row.value("id").toString();
							const bool conflict = shared && (rowId == id ? secondAuto : firstAuto);
							check(options.size() == 2 && dialog.approve(rowId) == !conflict &&
							      row.value("dskBlockReason").toInt() ==
								      int(conflict ? YouTubeStreamConflict::AutoStart : YouTubeStreamConflict::None),
							      "only safe events can be approved, independent of page order");
						}
					}
				}
			}
		}
		YouTubeStartPolicy obsNative;
		obsNative.fixedHorizontal = true;
		const auto nativeChoice = selectYouTubeStartCandidate({selected, other}, streams, "key-a",
								      {}, {}, false, obsNative);
		YouTubeBroadcastReview nativeReview;
		const auto nativeRows = nativeReview.offer(nativeChoice.candidates, streams, "key-a");
		check(nativeRows.size() == 2 && nativeReview.approve(id) && !nativeReview.approve("other"),
		      "OBS native YouTube start offers only broadcasts on its fixed key for approval");

		const YouTubeStartPolicy pair{true, "key-b"};
		const auto pairChoice = selectYouTubeStartCandidate({selected}, streams, "key-a", {}, {}, false, pair);
		check(pairChoice.state == YouTubeBroadcastSelectionState::Selected &&
		      youtubeStartConflict({selected, blocked}, streams, pairChoice, "key-a", pair) == YouTubeStreamConflict::VerticalLive,
		      "a live vertical conflict during recheck prevents either output from starting");
		auto verticalAuto = other;
		verticalAuto["contentDetails"] = QJsonObject{{"boundStreamId", "stream-b"}, {"enableAutoStart", true}};
		const auto pairBlocked = selectYouTubeStartCandidate({selected, verticalAuto}, streams, "key-a", {}, {}, false, pair);
		YouTubeBroadcastReview reviewPair;
		const auto pairRows = reviewPair.offer(pairBlocked.candidates, streams, "key-a");
		check(pairRows.size() == 2 && !reviewPair.approve(id) && !reviewPair.approve("other") &&
		      pairRows.first().toObject().value("dskBlockReason").toInt() == int(YouTubeStreamConflict::VerticalAutoStart) &&
		      pairRows.last().toObject().value("dskBlockReason").toInt() == int(YouTubeStreamConflict::WrongHorizontal),
		      "paired outputs block competing vertical auto-start and never substitute a different horizontal key");
		const YouTubeStartPolicy verticalOnly{true, "key-b", true};
		check(pair.conflictsWithObsKey("key-b", "key-a") && verticalOnly.conflictsWithObsKey("key-b", "key-a") &&
		      pair.conflictsWithObsKey("key-a", "key-a") && !pair.conflictsWithObsKey("key-c", "key-a") &&
		      !pair.conflictsWithObsKey({}, "key-a") && !obsNative.conflictsWithObsKey("key-b", "key-a"),
		      "OBS input conflicts include the vertical route even when Studio reports the horizontal binding");
		for (const QString &horizontal : {QString(), QStringLiteral("key-a"), QStringLiteral("key-b")}) {
			const auto direct = selectYouTubeStartCandidate({other}, streams, horizontal, {}, {}, false, verticalOnly);
			check(direct.state == YouTubeBroadcastSelectionState::Selected && direct.streamKey == "key-b",
			      "a vertical input bound directly works independently of a saved horizontal input");
		}
		const auto pairedVertical = selectYouTubeStartCandidate({selected}, streams, "key-a", {}, {}, false, verticalOnly);
		YouTubeBroadcastReview pairedReview;
		check(pairedReview.offer(pairedVertical.candidates, streams, "key-b").size() == 1 && pairedReview.approve(id),
		      "the paired primary event remains available for explicit vertical-only selection");
		const auto unrelated = selectYouTubeStartCandidate({selected}, streams, {}, {}, {}, false, verticalOnly);
		check(unrelated.candidates.first().value("dskBlockReason").toInt() == int(YouTubeStreamConflict::WrongVertical),
		      "an unrelated event cannot authorize a vertical stream");
		const auto approvedBinding = youtubeBroadcastFingerprint(pairChoice);
		auto liveEvent = selected;
		liveEvent["status"] = QJsonObject{{"lifeCycleStatus", "live"}, {"privacyStatus", "private"}};
		auto competingLive = liveEvent;
		competingLive["id"] = "competing";
		check(youtubeSendingConflict({competingLive}, streams, id, "key-a", pair) == YouTubeStreamConflict::Live &&
		      youtubeSendingConflict({competingLive}, streams, id, "key-a", {}) == YouTubeStreamConflict::Live &&
		      youtubeSendingConflict({verticalAuto}, streams, id, "key-a", pair) == YouTubeStreamConflict::VerticalAutoStart &&
		      youtubeSendingConflict({blocked}, streams, id, {}, verticalOnly) == YouTubeStreamConflict::VerticalLive,
		      "a missing approved event cannot delay stopping on a competing live or automatic input");
		check(youtubeSendingConflict({}, streams, id, "key-a", pair) == YouTubeStreamConflict::None &&
		      youtubeSendingConflict({liveEvent, verticalAuto}, streams, id, "key-a", {}) == YouTubeStreamConflict::None &&
		      youtubeSendingConflict({competingLive}, streams, id, "key-a", verticalOnly) == YouTubeStreamConflict::None,
		      "propagation retries ignore the approved event and inputs that are not sending");
		check(youtubeStudioPollIntervalMs(true, YouTubeStudioInitialChecks, true) == 60000 &&
		      youtubeStudioPollIntervalMs(false, 0, true) == 60000,
		      "a prolonged token outage backs off for both automatic and manual Studio checks");
		check(youtubeStudioPollIntervalMs(true, YouTubeStudioInitialChecks - 4) == 5000 &&
		      youtubeStudioPollIntervalMs(true, YouTubeStudioInitialChecks - 5) == 30000 &&
		      youtubeStudioPollIntervalMs(true, 0) == 30000 && youtubeStudioPollIntervalMs(false, 1) == 5000 &&
		      youtubeStudioPollIntervalMs(false, 0) == 30000,
		      "Studio checks slow down after five automatic or 24 manual checks");
		for (bool dualOutput : {false, true}) {
			auto automaticEvent = verticalAuto;
			check(youtubeStudioStatus(automaticEvent, dualOutput).message == youtubeAutoStartEnabledText() &&
			      youtubeStudioStatus(selected, dualOutput).state ==
				      (dualOutput ? PlatformLiveState::RtmpSignalOnly : PlatformLiveState::NeedsManualStart),
			      "only a manual single feed asks for a Studio start");
			automaticEvent["status"] = QJsonObject{{"lifeCycleStatus", "liveStarting"}};
			check(youtubeStudioStatus(automaticEvent, dualOutput).state == PlatformLiveState::LiveStarting,
			      "an ongoing transition takes precedence over auto-start");
			automaticEvent["status"] = liveEvent.value("status");
			check(youtubeStudioStatus(automaticEvent, dualOutput).state == PlatformLiveState::Live &&
			      youtubeStudioStatus(liveEvent, dualOutput).state == PlatformLiveState::Live,
			      "a live event never requests a manual start");
		}
		const auto approvedSettings = youtubeApprovedSettingsFor(selected);
		const auto approval = [&](const QJsonArray &events) { return checkYouTubeApproval(events, approvedSettings); };
		check(approvedSettings.id == id && approval({selected, liveEvent}) == YouTubeApprovalCheck::Verified &&
		      approval({other}) == YouTubeApprovalCheck::Incomplete && approval({}) == YouTubeApprovalCheck::Incomplete,
		      "a lifecycle change or a missing event alone permits a bounded retry");
		auto partial = liveEvent;
		partial.remove("contentDetails");
		check(approval({partial}) == YouTubeApprovalCheck::Incomplete &&
		      approval({partial, selected}) == YouTubeApprovalCheck::Incomplete,
		      "an incomplete status is neither proof of a change nor confirmation of live");
		auto malformed = liveEvent;
		malformed["status"] = QJsonObject{{"lifeCycleStatus", "live"}, {"privacyStatus", "unknown"}};
		check(approval({malformed}) == YouTubeApprovalCheck::Incomplete,
		      "a malformed privacy field cannot confirm a live broadcast or prove a change");
		for (const auto &lifecycle : {"complete", "revoked"}) {
			auto ended = partial;
			ended["status"] = QJsonObject{{"lifeCycleStatus", lifecycle}};
			check(approval({ended, selected}) == YouTubeApprovalCheck::Ended &&
			      approval({selected, ended}) == YouTubeApprovalCheck::Ended,
			      "a terminal lifecycle takes precedence over missing settings and stale copies");
			ended["id"] = "other";
			check(approval({selected, ended}) == YouTubeApprovalCheck::Verified,
			      "an unrelated terminal event cannot stop the approved feed");
		}
		auto exposed = liveEvent;
		exposed["status"] = QJsonObject{{"lifeCycleStatus", "live"}, {"privacyStatus", "public"}};
		auto rebound = other;
		rebound["id"] = id;
		auto autoChanged = selected;
		autoChanged["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", true}};
		for (const auto &changed : {exposed, rebound, autoChanged})
			check(approval({selected, changed}) == YouTubeApprovalCheck::Changed &&
			      approval({changed, selected}) == YouTubeApprovalCheck::Changed,
			      "either page with a conflicting copy must block propagation retries");
		exposed.remove("contentDetails");
		check(approval({exposed}) == YouTubeApprovalCheck::Changed,
		      "missing details cannot conceal a known privacy change");
		auto surviving = pair;
		surviving.verticalKey.clear();
		check(youtubeStartConflict({selected, blocked}, streams, pairChoice, "key-a", surviving) == YouTubeStreamConflict::None &&
		      youtubeSendingConflict({verticalAuto}, streams, id, "key-a", surviving) == YouTubeStreamConflict::None &&
		      youtubeSendingConflict({competingLive}, streams, id, "key-a", surviving) == YouTubeStreamConflict::Live,
		      "after a terminal vertical stop only the surviving horizontal key is protected");
		const auto recheck = [&](const QJsonObject &event) {
			return selectYouTubeBroadcast({event}, streams, "key-a", id, YouTubeBroadcastSelectionMode::Preflight);
		};
		check(!approvedBinding.isEmpty() && approvedBinding == youtubeBroadcastFingerprint(recheck(liveEvent)) &&
		      approvedBinding != youtubeBroadcastFingerprint(recheck(foreign)) &&
		      approvedBinding != youtubeBroadcastFingerprint(recheck(other)),
		      "Studio rechecks tolerate going live but reject changed visibility or a missing approved ID");
		auto changedBinding = selected;
		changedBinding["contentDetails"] = QJsonObject{{"boundStreamId", "stream-b"}, {"enableAutoStart", false}};
		check(approvedBinding != youtubeBroadcastFingerprint(recheck(changedBinding)),
		      "reconnecting cannot follow a new binding");
		changedBinding["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", true}};
		check(approvedBinding != youtubeBroadcastFingerprint(recheck(changedBinding)),
		      "reconnecting cannot silently switch auto-start");
		const auto reconnected = recheck(liveEvent);
		check(youtubeStartConflict({liveEvent, verticalAuto}, streams, reconnected, "key-a", pair) ==
			      YouTubeStreamConflict::VerticalAutoStart &&
		      youtubeStartConflict({liveEvent, verticalAuto}, streams, reconnected, "key-a", verticalOnly) ==
			      YouTubeStreamConflict::VerticalAutoStart,
		      "a new automatic event on the vertical input is detected on both routes");
		for (const auto conflict : {YouTubeStreamConflict::VerticalLive, YouTubeStreamConflict::VerticalAutoStart,
					    YouTubeStreamConflict::VerticalUnverified}) {
			const auto message = QStringLiteral("YouTube broadcast start blocked: input conflict. ") +
					     youtubeConflictText(conflict);
			check(userFacingYouTubePreflightWarningText(message).contains("vertical"),
			      "the cause remains direction-specific after choosing a broadcast");
		}
		YouTubeBroadcastReview automatic;
		const auto chosen = selectYouTubeBroadcast({selected}, streams, "key-a", {}, YouTubeBroadcastSelectionMode::Preflight);
		check(automatic.rememberAutomaticSelection(chosen) && automatic.matches(chosen) && !automatic.confirmed(),
		      "remembering a private event does not grant explicit consent");
		YouTubeBroadcastReview review;
		auto waiting = selected;
		waiting["id"] = "waiting";
		waiting["contentDetails"] = QJsonObject{{"enableAutoStart", false}};
		const auto pending = selectYouTubeBroadcast({waiting, selected}, streams, "key-a", "waiting",
							   YouTubeBroadcastSelectionMode::Preflight);
		const auto alternatives = review.offer(pending.candidates, streams, "key-a");
		check(pending.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
		      pending.streamKey.isEmpty() && alternatives.size() == 2 && alternatives.first().toObject().contains("dskBlockReason") &&
		      alternatives.last().toObject().value("id") == id &&
		      !review.approve("waiting") && review.approve(id),
		      "an unbound Viewer reservation keeps usable alternatives for explicit selection only");
		auto decision = selectYouTubeBroadcast({selected}, streams, QStringLiteral("key-a"), {},
						      YouTubeBroadcastSelectionMode::Preflight, true);
		check(decision.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable && decision.streamKey.isEmpty(),
		      "reviewing a different reservation cannot silently select even a lone private event");
		const auto alternate = review.offer(decision.candidates, streams, QStringLiteral("key-b"));
		const auto choices = review.offer(decision.candidates, streams, QStringLiteral("key-a"));
		check(alternate.size() == 1 && !alternate.first().toObject().value("dskUsesTargetStream").toBool(true) &&
		      choices.size() == 1 && choices.first().toObject().value("dskUsesTargetStream").toBool() &&
		      !QJsonDocument(alternate).toJson().contains("key-a") && !QJsonDocument(alternate).toJson().contains("key-b"),
		      "the dialog can warn about a different stream without getting either ingest key");
		check(!review.approve(QStringLiteral("other")) &&
		      review.approve(id) && !review.approve(id), "approval is limited to a single displayed choice");
		const auto accepted = [&](QJsonObject event) {
			return review.matches(selectYouTubeBroadcast({event}, streams, QStringLiteral("key-a"), id,
								   YouTubeBroadcastSelectionMode::Preflight));
		};
		check(accepted(selected), "an unchanged manual selection is still usable");
		auto updated = selected;
		updated["status"] = QJsonObject{{"lifeCycleStatus", "ready"}, {"privacyStatus", "public"}};
		check(!automatic.matches(selectYouTubeBroadcast({updated}, streams, "key-a", id, YouTubeBroadcastSelectionMode::Preflight)),
		      "automatic selection cannot survive a privacy change");
		check(!accepted(updated), "a switch to public invalidates manual consent for the same ID");
		updated = selected;
		updated["contentDetails"] = QJsonObject{{"boundStreamId", "stream-b"}};
		check(!accepted(updated), "a different binding invalidates approval");
		updated["contentDetails"] = QJsonObject{{"boundStreamId", "stream-a"}, {"enableAutoStart", true}};
		check(!accepted(updated), "changed Auto-start invalidates approval");
		streams["stream-a"] = youtubeTestStream("stream-a", "rotated");
		check(!accepted(selected), "a replacement key on the original stream cannot inherit approval");
		streams["stream-a"] = youtubeTestStream("stream-a", "key-a");
		check(review.offer({}, streams, QStringLiteral("key-a")).isEmpty() && !review.confirmed(), "refreshing the options retires the old consent");
	}
	QJsonArray one{youtubeTestBroadcast(QStringLiteral("broadcast-a"), QStringLiteral("stream-a"))};
	YouTubeBroadcastSelection selection = selectYouTubeBroadcast(one, streams, QString());
	check(selection.state == YouTubeBroadcastSelectionState::Selected,
	      "one active YouTube broadcast is selected without a stream key");
	check(selection.broadcast.value(QStringLiteral("id")).toString() == QStringLiteral("broadcast-a"),
	      "YouTube selection returns the matching broadcast object");
	selection = selectYouTubeBroadcast(one,
				   streams,
				   QStringLiteral("stale-saved-key"),
				   {},
				   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
		      selection.streamKey.isEmpty() && selection.candidates.size() == 1,
	      "a stale saved key requires an explicit choice before exposing the lone candidate's key");
	auto publicBroadcast = one.first().toObject();
	publicBroadcast.insert(QStringLiteral("status"), QJsonObject{
		{QStringLiteral("lifeCycleStatus"), QStringLiteral("ready")},
		{QStringLiteral("privacyStatus"), QStringLiteral("public")}});
	const auto unbound = youtubeTestBroadcast(QStringLiteral("unbound"), {}, QStringLiteral("created"));
	for (const auto &key : {QStringLiteral("key-a"), QStringLiteral("stale"), QString()}) {
		selection = selectYouTubeBroadcast({unbound, publicBroadcast}, streams, key, {}, YouTubeBroadcastSelectionMode::Preflight);
		check(selection.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts &&
			      selection.streamKey.isEmpty() && selection.candidates.size() == 2,
		      "a created event remains visible alongside a ready event and neither is automatically selected");
	}
	check(!youtubeBroadcastIsPrivate(publicBroadcast) && !youtubeBroadcastIsPrivate(unbound),
	      "an omitted or public visibility cannot be used for automatic completed-broadcast reuse");
	auto privateBroadcast = publicBroadcast;
	privateBroadcast.insert(QStringLiteral("status"), QJsonObject{
		{QStringLiteral("lifeCycleStatus"), QStringLiteral("ready")},
		{QStringLiteral("privacyStatus"), QStringLiteral("private")}});
	selection = selectYouTubeBroadcast({privateBroadcast}, streams, QStringLiteral("key-a"), {},
					   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::Selected && selection.streamKey == QStringLiteral("key-a"),
	      "the only private broadcast on the saved key can still be selected automatically");
	selection = selectYouTubeBroadcast({privateBroadcast}, streams, QStringLiteral("key-b"), {},
					   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable && selection.streamKey.isEmpty(),
	      "a different private key also requires confirmation");
	auto changedCopy = privateBroadcast;
	changedCopy.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("lifeCycleStatus"), QStringLiteral("ready")},
							       {QStringLiteral("privacyStatus"), QStringLiteral("public")}});
	selection = selectYouTubeBroadcast({privateBroadcast, changedCopy}, streams, QStringLiteral("key-a"),
					   privateBroadcast.value(QStringLiteral("id")).toString(),
					   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
	      selection.streamKey.isEmpty() && selection.candidates.isEmpty(),
	      "inconsistent copies of one event cannot authorize a start or offer a substitute");
	selection = selectYouTubeBroadcast({privateBroadcast, privateBroadcast}, streams, QStringLiteral("key-a"), {},
					   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::Selected && selection.candidates.size() == 1,
	      "identical copies across pages do not create an extra choice");

	QJsonArray two = one;
	two.push_back(youtubeTestBroadcast(QStringLiteral("broadcast-b"), QStringLiteral("stream-b")));
	selection = selectYouTubeBroadcast(two, streams, QString());
	check(selection.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts,
	      "multiple active YouTube broadcasts require an explicit stream key");
	selection = selectYouTubeBroadcast(two, streams, QStringLiteral("key-b"));
	check(selection.state == YouTubeBroadcastSelectionState::Selected &&
		      selection.broadcast.value(QStringLiteral("id")).toString() == QStringLiteral("broadcast-b"),
	      "stream key selects exactly one active YouTube broadcast");
	check(selection.candidates.size() == 1,
	      "YouTube selection exposes the matching broadcast candidate");
	selection = selectYouTubeBroadcast(two,
				   streams,
				   QStringLiteral("key-b"),
				   {},
				   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts &&
		      selection.candidates.size() == 2,
	      "YouTube preflight always asks for a choice when more than one broadcast is eligible");
	selection = selectYouTubeBroadcast(two, streams, QStringLiteral("missing-key"));
	check(selection.state == YouTubeBroadcastSelectionState::NoStreamKeyMatch,
	      "active YouTube broadcasts with a different key are rejected");
	selection = selectYouTubeBroadcast(two,
				   streams,
				   QStringLiteral("missing-key"),
				   {},
				   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::MultipleActiveBroadcasts &&
		      selection.candidates.size() == 2,
	      "YouTube preflight asks for a broadcast choice when no saved key matches multiple broadcasts");
	selection = selectYouTubeBroadcast(two,
				   streams,
				   QStringLiteral("stale-saved-key"),
				   QStringLiteral("broadcast-b"),
				   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::Selected &&
		      selection.broadcast.value(QStringLiteral("id")).toString() == QStringLiteral("broadcast-b"),
	      "YouTube preflight honors an explicit broadcast choice independently of the saved key");
	check(selection.streamKey == QStringLiteral("key-b"),
	      "YouTube preflight returns the explicitly selected broadcast's stream key");

	QHash<QString, QJsonObject> duplicateKeyStreams = streams;
	duplicateKeyStreams[QStringLiteral("stream-b")] =
		youtubeTestStream(QStringLiteral("stream-b"), QStringLiteral("key-a"));
	selection = selectYouTubeBroadcast(two, duplicateKeyStreams, QStringLiteral("key-a"));
	check(selection.state == YouTubeBroadcastSelectionState::MultipleStreamKeyMatches,
	      "duplicate YouTube stream-key bindings are never auto-transitioned");
	check(selection.candidates.size() == 2,
	      "duplicate YouTube stream-key bindings expose both choices");
	selection = selectYouTubeBroadcast(two, duplicateKeyStreams, QStringLiteral("key-a"),
				   QStringLiteral("broadcast-b"));
	check(selection.state == YouTubeBroadcastSelectionState::Selected &&
		      selection.broadcast.value(QStringLiteral("id")).toString() == QStringLiteral("broadcast-b"),
	      "an explicit YouTube broadcast choice resolves duplicate stream-key bindings");
	selection = selectYouTubeBroadcast(two, duplicateKeyStreams, QStringLiteral("key-a"),
				   QStringLiteral("missing-broadcast"));
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
		      selection.broadcast.isEmpty() && selection.candidates.size() == 2,
	      "a missing explicit YouTube broadcast choice never falls back to another broadcast");

	QHash<QString, QJsonObject> inactiveDuplicateKeyStreams;
	inactiveDuplicateKeyStreams.insert(
		QStringLiteral("stream-a"),
		youtubeTestStream(QStringLiteral("stream-a"), QStringLiteral("key-a"), QStringLiteral("inactive")));
	inactiveDuplicateKeyStreams.insert(
		QStringLiteral("stream-b"),
		youtubeTestStream(QStringLiteral("stream-b"), QStringLiteral("key-a"), QStringLiteral("inactive")));
	selection = selectYouTubeBroadcast(two,
					   inactiveDuplicateKeyStreams,
					   QStringLiteral("key-a"),
					   QStringLiteral("broadcast-b"));
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable,
	      "normal YouTube selection still waits until RTMP makes the selected stream active");
	selection = selectYouTubeBroadcast(two,
					   inactiveDuplicateKeyStreams,
					   QStringLiteral("key-a"),
					   QStringLiteral("broadcast-b"),
					   YouTubeBroadcastSelectionMode::Preflight);
	check(selection.state == YouTubeBroadcastSelectionState::Selected &&
		      selection.broadcast.value(QStringLiteral("id")).toString() == QStringLiteral("broadcast-b") &&
		      selection.candidates.size() == 2,
	      "YouTube preflight resolves the selected broadcast before RTMP makes the reusable stream active");

	QJsonArray conflictingAutoStart = two;
	QJsonObject firstConflict = conflictingAutoStart.at(0).toObject();
	QJsonObject firstConflictDetails = firstConflict.value(QStringLiteral("contentDetails")).toObject();
	firstConflictDetails.insert(QStringLiteral("enableAutoStart"), true);
	firstConflict.insert(QStringLiteral("contentDetails"), firstConflictDetails);
	conflictingAutoStart.replace(0, firstConflict);
	selection = selectYouTubeBroadcast(conflictingAutoStart,
					   inactiveDuplicateKeyStreams,
					   QStringLiteral("key-a"),
					   QStringLiteral("broadcast-b"),
					   YouTubeBroadcastSelectionMode::Preflight);
	using Conflict = YouTubeStreamConflict;
	const auto checkOther = [&](QString lifecycle, QJsonValue automatic, Conflict expected) {
		auto other = firstConflict;
		auto details = firstConflictDetails;
		details.insert("enableAutoStart", automatic);
		other.insert("contentDetails", details);
		QJsonObject status{{"privacyStatus", "public"}};
		if (!lifecycle.isEmpty())
			status.insert("lifeCycleStatus", lifecycle);
		other.insert("status", status);
		const QJsonArray all{other, selection.broadcast};
		check(youtubeStreamConflict(all, inactiveDuplicateKeyStreams, selection) == expected,
		      "the original listing must rule out a second live, starting, automatic or unverifiable broadcast");
	};
	checkOther("ready", true, Conflict::AutoStart);
	checkOther("ready", false, Conflict::None);
	checkOther("live", false, Conflict::Live);
	checkOther("liveStarting", false, Conflict::Live);
	checkOther("live", true, Conflict::Live);
	checkOther("ready", QStringLiteral("false"), Conflict::Unverified);
	checkOther("ready", QJsonValue::Undefined, Conflict::Unverified);
	checkOther({}, true, Conflict::Unverified);
	checkOther("unknown", false, Conflict::Unverified);
	checkOther("complete", QJsonValue::Undefined, Conflict::None);
	auto unresolved = firstConflict;
	unresolved["status"] = QJsonObject{{"lifeCycleStatus", "live"}};
	unresolved["contentDetails"] = QJsonObject{{"boundStreamId", "unknown-stream"}};
	check(youtubeStreamConflict({selection.broadcast, unresolved}, inactiveDuplicateKeyStreams, selection) == Conflict::Unverified,
	      "an unknown live binding cannot be assumed to use a different key");
	unresolved["status"] = QJsonObject{{"lifeCycleStatus", "ready"}};
	unresolved["contentDetails"] = QJsonObject{{"boundStreamId", "unknown-stream"}, {"enableAutoStart", true}};
	check(youtubeStreamConflict({selection.broadcast, unresolved}, inactiveDuplicateKeyStreams, selection) == Conflict::Unverified,
	      "missing stream data for an automatic event must block both inputs");
	auto own = selection.broadcast;
	own.insert("status", QJsonObject{{"lifeCycleStatus", "live"}});
	auto ownDetails = own.value("contentDetails").toObject();
	ownDetails.insert("enableAutoStart", true);
	own.insert("contentDetails", ownDetails);
	auto differentStreams = inactiveDuplicateKeyStreams;
	differentStreams.insert("stream-a", youtubeTestStream("stream-a", "different"));
	check(youtubeStreamConflict({own, firstConflict}, differentStreams, selection) == Conflict::None,
	      "the selected broadcast's own Auto-start, its reconnect and another key are not conflicts");

	QJsonArray completedChoice{
		youtubeTestBroadcast(QStringLiteral("broadcast-a"), QStringLiteral("stream-a")),
		youtubeTestBroadcast(QStringLiteral("broadcast-b"), QStringLiteral("stream-b"),
				     QStringLiteral("complete")),
	};
	selection = selectYouTubeBroadcast(completedChoice, duplicateKeyStreams, QStringLiteral("key-a"),
				   QStringLiteral("broadcast-b"));
	check(selection.state == YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable &&
		      selection.broadcast.isEmpty() && selection.candidates.size() == 1,
	      "a completed explicit YouTube broadcast choice never falls back to a ready broadcast");

	QJsonArray completed{youtubeTestBroadcast(QStringLiteral("done"), QStringLiteral("stream-a"),
					   QStringLiteral("complete"))};
	selection = selectYouTubeBroadcast(completed, streams, QStringLiteral("key-a"));
	check(selection.state == YouTubeBroadcastSelectionState::NoActiveBroadcast,
	      "completed YouTube broadcasts are ignored");

	QJsonArray created{youtubeTestBroadcast(QStringLiteral("created"), QStringLiteral("stream-a"),
					 QStringLiteral("created"))};
	selection = selectYouTubeBroadcast(created, streams, QStringLiteral("key-a"));
	check(selection.state == YouTubeBroadcastSelectionState::NoActiveBroadcast,
	      "incomplete created YouTube broadcasts are not selected for transition");

	for (const QString &lifecycle : {QStringLiteral("testing"), QStringLiteral("testStarting"),
					 QStringLiteral("liveStarting"), QStringLiteral("live")}) {
		QJsonArray actionable{youtubeTestBroadcast(QStringLiteral("actionable"), QStringLiteral("stream-a"),
						       lifecycle)};
		selection = selectYouTubeBroadcast(actionable, streams, QStringLiteral("key-a"));
		check(selection.state == YouTubeBroadcastSelectionState::Selected,
		      qPrintable(QStringLiteral("YouTube lifecycle %1 remains actionable").arg(lifecycle)));
	}
}

void testYouTubeArchiveRotationHelpers()
{
	using namespace dsk;

	QTemporaryDir claims;
	check(claims.isValid() && !claimYouTubeArchiveSplit(claims.path(), "event-a").isEmpty(), "first split claim");
	check(claimYouTubeArchiveSplit(claims.path(), "event-a").isEmpty(), "split claim survives restart");
	check(!claimYouTubeArchiveSplit(claims.path(), "event-b").isEmpty(), "new live event can split");
	check(claimYouTubeArchiveSplit({}, "event-a").isEmpty(), "missing journal blocks insert");
	QJsonObject frame{{"id", "next"}, {"status", QJsonObject{{"privacyStatus", "private"}, {"lifeCycleStatus", "ready"}}},
			  {"contentDetails", QJsonObject{{"boundStreamId", "stream"}, {"enableAutoStart", false},
					{"monitorStream", QJsonObject{{"enableMonitorStream", false}}}}}};
	check(youtubeArchiveFrameMatches(frame, "next", "stream", "private"), "verified next archive");
	check(!youtubeArchiveFrameMatches(frame, "other", "stream", "private"), "wrong archive ID");
	check(!youtubeArchiveFrameMatches(frame, "next", "other", "private"), "wrong archive stream");
	check(!youtubeArchiveFrameMatches(frame, "next", "stream", "public"), "archive privacy changed");
	check(!youtubeArchiveFrameMatches(frame, "next", "stream"), "current frame must be live");
	auto changedDetails = frame.value("contentDetails").toObject();
	changedDetails.insert("enableAutoStart", true);
	frame.insert("contentDetails", changedDetails);
	check(!youtubeArchiveFrameMatches(frame, "next", "stream", "private"), "unexpected archive auto-start");
	changedDetails.remove("enableAutoStart");
	frame.insert("contentDetails", changedDetails);
	check(!youtubeArchiveFrameMatches(frame, "next", "stream", "private"), "missing archive auto-start");

	const qint64 startMs = 1'700'000'000'000LL;
	const bool hadRotationOverride = qEnvironmentVariableIsSet("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES");
	const QByteArray originalRotationOverride = qgetenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES");
	qunsetenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES");
	check(youtubeArchiveRotationIntervalMs() == YouTubeArchiveRotationIntervalMs,
	      "YouTube archive rotation defaults to 11 hours 30 minutes");
	check(youtubeArchiveRotationDeadlineMs(startMs) == startMs + YouTubeArchiveRotationIntervalMs,
	      "YouTube archive rotation uses an 11 hour 30 minute deadline");
	check(youtubeArchiveRotationDelayMs(startMs, startMs + 60'000) ==
		      YouTubeArchiveRotationIntervalMs - 60'000,
	      "YouTube archive rotation delay accounts for elapsed broadcast time");
	check(youtubeArchiveRotationDelayMs(startMs, startMs + YouTubeArchiveRotationIntervalMs - 1) == 1,
	      "YouTube archive rotation does not start one millisecond before the boundary");
	check(youtubeArchiveRotationDelayMs(startMs, startMs + YouTubeArchiveRotationIntervalMs) == 0,
	      "YouTube archive rotation starts exactly at the 11 hour 30 minute boundary");
	check(youtubeArchiveRotationDelayMs(startMs, startMs + YouTubeArchiveRotationIntervalMs + 1) == 0,
	      "overdue YouTube archive rotation runs immediately");
	qputenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES", QByteArrayLiteral("60"));
	check(youtubeArchiveRotationIntervalMs() == 60 * 60 * 1000LL,
	      "YouTube archive rotation accepts a one-hour development override");
	check(youtubeArchiveRotationDeadlineMs(startMs) == startMs + 60 * 60 * 1000LL,
	      "YouTube archive rotation applies the development override to its deadline");
	qputenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES", QByteArrayLiteral("0"));
	check(youtubeArchiveRotationIntervalMs() == YouTubeArchiveRotationIntervalMs,
	      "YouTube archive rotation rejects an unsafe zero-minute override");
	if (hadRotationOverride)
		qputenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES", originalRotationOverride);
	else
		qunsetenv("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES");
	QJsonObject startedBroadcast{{QStringLiteral("snippet"),
				      QJsonObject{{QStringLiteral("actualStartTime"),
						   QStringLiteral("2026-07-22T12:00:00Z")}}}};
	check(youtubeBroadcastActualStartMs(startedBroadcast, 1) ==
		      QDateTime::fromString(QStringLiteral("2026-07-22T12:00:00Z"), Qt::ISODate).toMSecsSinceEpoch(),
	      "YouTube archive rotation restores the actual platform start time");
	check(youtubeBroadcastActualStartMs(QJsonObject(), startMs) == startMs,
	      "missing YouTube actual start time uses the session fallback");
	check(youtubeArchiveRotationFallbackStartMs(false, startMs, startMs + 1234) == startMs,
	      "the first archive uses the RTMP session start when YouTube omits actualStartTime");
	check(youtubeArchiveRotationFallbackStartMs(true, startMs, startMs + YouTubeArchiveRotationIntervalMs) ==
		      startMs + YouTubeArchiveRotationIntervalMs,
	      "a newly rotated archive uses the current time when YouTube omits actualStartTime");

	qint64 virtualArchiveStartMs = startMs;
	QString virtualTitle = QStringLiteral("Virtual stream");
	for (int nextPart = 2; nextPart <= 5; ++nextPart) {
		const qint64 virtualDeadlineMs = youtubeArchiveRotationDeadlineMs(virtualArchiveStartMs);
		check(virtualDeadlineMs - virtualArchiveStartMs == YouTubeArchiveRotationIntervalMs,
		      "each virtual YouTube archive remains live for exactly 11 hours 30 minutes");
		virtualTitle = youtubeNextArchiveTitle(virtualTitle, nextPart);
		check(youtubeNextArchivePart(virtualTitle) == nextPart + 1,
		      "virtual consecutive YouTube archive parts retain their sequence");
		virtualArchiveStartMs = youtubeArchiveRotationFallbackStartMs(
			true, startMs, virtualDeadlineMs);
	}

	check(youtubeArchiveFailureAction(false, false, 0, 30) ==
		      YouTubeArchiveFailureAction::RetryLaterCurrentLive,
	      "a pre-completion failure keeps the current archive live and retries later");
	check(youtubeArchiveFailureAction(true, false, 29, 30) ==
		      YouTubeArchiveFailureAction::ConfirmCurrentState,
	      "an ambiguous completion is confirmed before starting the next archive");
	check(youtubeArchiveFailureAction(true, false, 30, 30) ==
		      YouTubeArchiveFailureAction::NeedsAttention,
	      "archive confirmation stops after the bounded poll limit");
	check(youtubeArchiveFailureAction(true, true, 0, 30) ==
		      YouTubeArchiveFailureAction::NeedsAttention,
	      "a non-retryable next-archive start failure terminates after the current archive is confirmed complete");

	check(youtubeNextArchiveTitle(QStringLiteral("Late night stream"), 2) ==
		      QStringLiteral("Late night stream (Part 2)"),
	      "next YouTube archive title adds a part suffix");
	check(youtubeNextArchiveTitle(QStringLiteral("Late night stream (Part 2)"), 3) ==
		      QStringLiteral("Late night stream (Part 3)"),
	      "next YouTube archive title replaces an existing part suffix");
	check(youtubeNextArchivePart(QStringLiteral("Late night stream")) == 2 &&
		      youtubeNextArchivePart(QStringLiteral("Late night stream (Part 8)")) == 9,
	      "YouTube archive part numbering survives a restart");

	QJsonObject current;
	current.insert(QStringLiteral("snippet"), QJsonObject{
		{QStringLiteral("title"), QStringLiteral("Late night stream")},
		{QStringLiteral("description"), QStringLiteral("Description")},
	});
	current.insert(QStringLiteral("status"), QJsonObject{
		{QStringLiteral("privacyStatus"), QStringLiteral("unlisted")},
		{QStringLiteral("selfDeclaredMadeForKids"), false},
		{QStringLiteral("madeForKids"), true},
	});
	current.insert(QStringLiteral("contentDetails"), QJsonObject{
		{QStringLiteral("enableDvr"), true},
		{QStringLiteral("recordFromStart"), true},
		{QStringLiteral("latencyPreference"), QStringLiteral("low")},
		{QStringLiteral("enableAutoStart"), true},
		{QStringLiteral("enableAutoStop"), true},
	});
	const QString scheduledStart = QStringLiteral("2026-07-22T12:00:00Z");
	const QJsonObject body = youtubeArchiveBroadcastInsertBody(current, 2, scheduledStart);
	check(body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")).toString() ==
		      QStringLiteral("Late night stream (Part 2)"),
	      "YouTube archive insert body uses the next title");
	check(body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("scheduledStartTime")).toString() ==
		      scheduledStart,
	      "YouTube archive insert body includes a scheduled start");
	check(body.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString() ==
		      QStringLiteral("unlisted"),
	      "YouTube archive insert body preserves privacy");
	check(!body.value(QStringLiteral("status")).toObject().contains(QStringLiteral("madeForKids")),
	      "YouTube archive insert body omits read-only audience state");
	const QJsonObject details = body.value(QStringLiteral("contentDetails")).toObject();
	check(!details.value(QStringLiteral("monitorStream")).toObject()
		       .value(QStringLiteral("enableMonitorStream")).toBool(true),
	      "YouTube archive insert disables monitor mode for direct transition");
	check(!details.value(QStringLiteral("enableAutoStart")).toBool(true) &&
		      details.value(QStringLiteral("enableAutoStop")).toBool(false),
	      "DSK controls archive transitions and lets YouTube end the final archive after RTMP stops");

	QJsonObject olderCompleted = current;
	olderCompleted.insert(QStringLiteral("id"), QStringLiteral("older-broadcast"));
	olderCompleted[QStringLiteral("snippet")] = QJsonObject{
		{QStringLiteral("title"), QStringLiteral("Previous live")},
		{QStringLiteral("description"), QStringLiteral("Keep this description")},
		{QStringLiteral("actualEndTime"), QStringLiteral("2026-08-01T10:00:00Z")},
	};
	olderCompleted[QStringLiteral("status")] = QJsonObject{
		{QStringLiteral("lifeCycleStatus"), QStringLiteral("complete")},
		{QStringLiteral("privacyStatus"), QStringLiteral("unlisted")},
		{QStringLiteral("selfDeclaredMadeForKids"), false},
		{QStringLiteral("madeForKids"), true},
	};
	olderCompleted[QStringLiteral("contentDetails")] = QJsonObject{
		{QStringLiteral("boundStreamId"), QStringLiteral("reusable-stream")},
		{QStringLiteral("enableDvr"), true},
		{QStringLiteral("recordFromStart"), true},
		{QStringLiteral("latencyPreference"), QStringLiteral("low")},
	};
	QJsonObject latestCompleted = olderCompleted;
	latestCompleted.insert(QStringLiteral("id"), QStringLiteral("latest-broadcast"));
	QJsonObject latestSnippet = latestCompleted.value(QStringLiteral("snippet")).toObject();
	latestSnippet.insert(QStringLiteral("actualEndTime"), QStringLiteral("2026-08-02T10:00:00Z"));
	latestCompleted.insert(QStringLiteral("snippet"), latestSnippet);
	QJsonObject otherKeyCompleted = latestCompleted;
	otherKeyCompleted.insert(QStringLiteral("id"), QStringLiteral("other-key-broadcast"));
	QJsonObject otherKeyDetails = otherKeyCompleted.value(QStringLiteral("contentDetails")).toObject();
	otherKeyDetails.insert(QStringLiteral("boundStreamId"), QStringLiteral("other-stream"));
	otherKeyCompleted.insert(QStringLiteral("contentDetails"), otherKeyDetails);
	QJsonObject activeBroadcast = latestCompleted;
	activeBroadcast.insert(QStringLiteral("id"), QStringLiteral("still-active"));
	activeBroadcast[QStringLiteral("status")] = QJsonObject{
		{QStringLiteral("lifeCycleStatus"), QStringLiteral("live")},
	};

	QHash<QString, QJsonObject> reusableStreams;
	reusableStreams.insert(QStringLiteral("reusable-stream"), QJsonObject{
		{QStringLiteral("id"), QStringLiteral("reusable-stream")},
		{QStringLiteral("cdn"), QJsonObject{
			{QStringLiteral("ingestionInfo"), QJsonObject{
				{QStringLiteral("streamName"), QStringLiteral("saved-key")},
			}},
		}},
		{QStringLiteral("contentDetails"), QJsonObject{
			{QStringLiteral("isReusable"), true},
		}},
	});
	reusableStreams.insert(QStringLiteral("other-stream"), QJsonObject{
		{QStringLiteral("id"), QStringLiteral("other-stream")},
		{QStringLiteral("cdn"), QJsonObject{
			{QStringLiteral("ingestionInfo"), QJsonObject{
				{QStringLiteral("streamName"), QStringLiteral("different-key")},
			}},
		}},
		{QStringLiteral("contentDetails"), QJsonObject{
			{QStringLiteral("isReusable"), true},
		}},
	});
	const QJsonArray completedCandidates{
		activeBroadcast, latestCompleted, olderCompleted, otherKeyCompleted,
	};
	const QJsonObject reusableCompleted = youtubeMostRecentReusableCompletedBroadcast(
		completedCandidates, reusableStreams, QStringLiteral("saved-key"));
	check(reusableCompleted.value(QStringLiteral("id")).toString() == QStringLiteral("latest-broadcast"),
	      "YouTube zero-broadcast recovery selects the newest completed broadcast for the saved key");
	check(youtubeMostRecentReusableCompletedBroadcast(
		      completedCandidates, reusableStreams, QStringLiteral("missing-key")).isEmpty(),
	      "YouTube zero-broadcast recovery never reuses a different saved stream key");

	QJsonObject nonReusableStream = reusableStreams.value(QStringLiteral("reusable-stream"));
	nonReusableStream[QStringLiteral("contentDetails")] = QJsonObject{
		{QStringLiteral("isReusable"), false},
	};
	reusableStreams.insert(QStringLiteral("reusable-stream"), nonReusableStream);
	check(youtubeMostRecentReusableCompletedBroadcast(
		      completedCandidates, reusableStreams, QStringLiteral("saved-key")).isEmpty(),
	      "YouTube zero-broadcast recovery rejects a non-reusable stream");

	const QJsonObject reusedBody = youtubeReusedBroadcastInsertBody(
		latestCompleted, QStringLiteral("2026-08-06T12:00:05Z"));
	check(reusedBody.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")).toString() ==
		      QStringLiteral("Previous live"),
	      "YouTube zero-broadcast recovery preserves the previous title without adding a part suffix");
	check(reusedBody.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("description")).toString() ==
		      QStringLiteral("Keep this description"),
	      "YouTube zero-broadcast recovery preserves the previous description");
	check(reusedBody.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString() ==
		      QStringLiteral("private"),
	      "YouTube zero-broadcast recovery cannot inherit an unlisted visibility");
	auto publicSource = latestCompleted;
	publicSource.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("privacyStatus"), QStringLiteral("public")}});
	check(youtubeBroadcastIsPrivate(youtubeReusedBroadcastInsertBody(publicSource, QStringLiteral("2026-08-06T12:00:05Z"))),
	      "YouTube zero-broadcast recovery cannot inherit public visibility");
	check(!reusedBody.value(QStringLiteral("status")).toObject().contains(QStringLiteral("madeForKids")),
	      "YouTube zero-broadcast recovery omits read-only audience state");
	const QJsonObject reusedDetails = reusedBody.value(QStringLiteral("contentDetails")).toObject();
	check(!reusedDetails.value(QStringLiteral("enableAutoStart")).toBool(true) &&
		      reusedDetails.value(QStringLiteral("enableAutoStop")).toBool(false),
	      "YouTube zero-broadcast recovery keeps DSK in control of start and enables stop on RTMP end");
}

void testSharedReservationRecovery()
{
	using dsk::YouTubeStartReservation;
	QTemporaryDir dir;
	YouTubeStartReservation alias;
	if (!dir.isValid() || !alias.open(dir.path(), "alias")) {
		check(false, "open isolated reservation directory");
		return;
	}
	const auto op = QUuid::createUuid().toString(QUuid::WithoutBraces).toLatin1();
	const auto ownerName = YouTubeStartReservation::recordName("owner");
	const QSet<QString> registered{ownerName};
	QFile file(dir.filePath(ownerName));
	for (const auto &bytes : {QByteArray("{"), QByteArray("{}"), QByteArray(R"({"select":false})"),
				  QByteArray(R"({"operation":"invalid","id":"abcdefghijk"})"), QByteArray(1025, 'x')}) {
		check(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write damaged owner record");
		file.close();
		check(alias.anotherTargetPending(op, registered), "unreadable owner state must preserve the shared journal");
	}
	check(file.remove(), "remove isolated damaged fixture");
	YouTubeStartReservation owner;
	check(owner.open(dir.path(), "owner") && owner.requireSelection(), "create selection marker");
	check(!alias.anotherTargetPending(op, registered), "valid selection markers do not own a pending operation");
	check(owner.begin(op, "input", "private"), "create pending reservation");
	check(alias.anotherTargetPending(op, registered), "pending owner keeps the shared journal");
	check(owner.confirm(op, "abcdefghijk") && !alias.anotherTargetPending(op, registered),
	      "confirmed owner no longer needs the shared journal");
}

void testYouTubeStreamOptions()
{
	using namespace dsk;

	const QJsonObject response = QJsonDocument::fromJson(R"json({
		"nextPageToken": "next-page",
		"items": [
			{
				"id": "primary-id",
				"snippet": {"title": "Main stream"},
				"cdn": {
					"ingestionType": "rtmp",
					"ingestionInfo": {
						"streamName": "secret-primary-key",
						"ingestionAddress": "rtmp://a.rtmp.youtube.com/live2",
						"rtmpsIngestionAddress": "rtmps://a.rtmps.youtube.com/live2"
					}
				},
				"status": {"streamStatus": "inactive"},
				"contentDetails": {"isReusable": true}
			},
			{
				"id": "unsupported-hls",
				"snippet": {"title": "HLS stream"},
				"cdn": {
					"ingestionType": "hls",
					"ingestionInfo": {
						"streamName": "secret-hls-key",
						"ingestionAddress": "https://upload.youtube.com/http_upload_hls"
					}
				}
			},
			{
				"id": "untrusted-host",
				"snippet": {"title": "Untrusted host"},
				"cdn": {
					"ingestionType": "rtmp",
					"ingestionInfo": {
						"streamName": "untrusted-host-key",
						"ingestionAddress": "rtmp://127.0.0.1/live"
					}
				},
				"contentDetails": {"isReusable": true}
			}
		]
	})json").object();

	const YouTubeStreamPage page = parseYouTubeStreamPage(response);
	check(page.nextPageToken == QStringLiteral("next-page"), "YouTube stream list preserves pagination token");
	check(page.streams.size() == 1, "YouTube stream list accepts only reusable RTMP streams");
	if (page.streams.size() == 1) {
		const YouTubeStreamOption &stream = page.streams.first();
		check(stream.id == QStringLiteral("primary-id"), "YouTube stream option preserves id");
		check(stream.title == QStringLiteral("Main stream"), "YouTube stream option preserves title");
		check(stream.serverUrl == QStringLiteral("rtmps://a.rtmps.youtube.com/live2"),
		      "YouTube stream option prefers RTMPS ingestion");
		check(stream.streamKey == QStringLiteral("secret-primary-key"),
		      "YouTube stream option preserves the stream key for selection");
		check(stream.status == QStringLiteral("inactive"), "YouTube stream option preserves status");
		check(!youtubeStreamOptionLabel(stream).contains(stream.streamKey),
		      "YouTube stream selector label never exposes the stream key");
	}
	YouTubeStreamOption adversarialLabel;
	adversarialLabel.title = QStringLiteral("secret-label-key");
	adversarialLabel.streamKey = QStringLiteral("secret-label-key");
	check(!youtubeStreamOptionLabel(adversarialLabel).contains(adversarialLabel.streamKey),
	      "YouTube stream selector redacts a key echoed into untrusted metadata");
}

void testCommentViewerObsIntegrationContract()
{
	using namespace dsk;

	check(commentViewerYouTubeLiveStartUrl() ==
		      QUrl(QStringLiteral("http://127.0.0.1:17321/api/integrations/obs/v2/youtube-live-start")),
	      "Comment Viewer YouTube start notification is pinned to the loopback v2 endpoint");
	check(commentViewerYouTubeLiveStartPayload(QStringLiteral("youtube-target:42"),
						     QStringLiteral("abc123DEF45")) ==
		      QByteArrayLiteral("{\"broadcastId\":\"abc123DEF45\",\"sessionId\":\"youtube-target:42\"}"),
	      "Comment Viewer YouTube start notification identifies the selected live broadcast");
	check(commentViewerYouTubeLiveStartPayload(QStringLiteral("../invalid"),
						     QStringLiteral("abc123DEF45")).isEmpty(),
	      "Comment Viewer YouTube start notification rejects invalid session IDs");
	check(commentViewerYouTubeLiveStartPayload(QStringLiteral("youtube-target:42"),
						     QStringLiteral("../invalid")).isEmpty(),
	      "Comment Viewer YouTube start notification rejects invalid broadcast IDs");

	const QByteArray valid = R"json({
		"ok": true,
		"service": "dsk-comment-viewer",
		"schemaVersion": 1,
		"appVersion": "0.2.0-beta.24",
		"integration": "obs-browser-dock",
		"obsDock": {
			"viewerPath": "/viewer?dock=chat&send=1",
			"capabilities": ["comments.read", "comments.send"]
		}
	})json";
	const auto integration = parseCommentViewerObsIntegration(valid);
	check(integration.has_value(), "valid Comment Viewer OBS integration contract is accepted");
	check(integration && integration->appVersion == QStringLiteral("0.2.0-beta.24"),
	      "Comment Viewer integration exposes its app version");
	check(integration && integration->viewerUrl ==
				     QUrl(QStringLiteral("http://127.0.0.1:17321/viewer?dock=chat&send=1")),
	      "Comment Viewer integration is pinned to the loopback viewer URL");
	check(integration && integration->canSendComments,
	      "Comment Viewer integration advertises comment sending support");

	QJsonObject wrongSchema = QJsonDocument::fromJson(valid).object();
	wrongSchema.insert(QStringLiteral("schemaVersion"), 2);
	check(!parseCommentViewerObsIntegration(QJsonDocument(wrongSchema).toJson(QJsonDocument::Compact)),
	      "unsupported Comment Viewer integration schemas are rejected");

	QJsonObject externalViewer = QJsonDocument::fromJson(valid).object();
	QJsonObject externalDock = externalViewer.value(QStringLiteral("obsDock")).toObject();
	externalDock.insert(QStringLiteral("viewerPath"), QStringLiteral("https://example.com/viewer"));
	externalViewer.insert(QStringLiteral("obsDock"), externalDock);
	check(!parseCommentViewerObsIntegration(QJsonDocument(externalViewer).toJson(QJsonDocument::Compact)),
	      "Comment Viewer integration cannot redirect the OBS dock to an external URL");

	check(!parseCommentViewerObsIntegration(QByteArrayLiteral("not-json")),
	      "malformed Comment Viewer integration responses are rejected");
}

void testCommentViewerYouTubeBroadcastSelectionContract()
{
	using namespace dsk;
	check(commentViewerYouTubeBroadcastSelectionUrl() ==
		      QUrl(QStringLiteral("http://127.0.0.1:17321/api/integrations/obs/v2/youtube-broadcast-selection")),
	      "Comment Viewer broadcast selection uses the fixed PC loopback endpoint");

	const QByteArray valid = QByteArrayLiteral(
		R"({"ok":true,"broadcastId":"abc123DEF45","scheduledStartTime":"2026-08-03T10:00:00.000Z"})");
	const auto selection = parseCommentViewerYouTubeBroadcastSelection(valid);
	check(selection && selection->broadcastId == QStringLiteral("abc123DEF45"),
	      "Comment Viewer broadcast selection accepts an exact YouTube video ID");
	check(!parseCommentViewerYouTubeBroadcastSelection(
		       QByteArrayLiteral(R"({"ok":true,"broadcastId":"../invalid"})")),
	      "Comment Viewer broadcast selection rejects unsafe IDs");
	check(!parseCommentViewerYouTubeBroadcastSelection(
		       QByteArrayLiteral(R"({"ok":false,"broadcastId":"abc123DEF45"})")),
	      "Comment Viewer broadcast selection rejects inactive responses");
}

void testVerticalToolbarResponsivePolicy()
{
	using namespace dsk;
	check(verticalToolbarUsesCompactMode(279),
	      "vertical toolbar compacts before it can hold the dock open");
	check(!verticalToolbarUsesCompactMode(280),
	      "vertical toolbar restores labels at the normal-width boundary");
	check(VerticalToolbarControlMinimumWidth * 4 + VerticalToolbarMaximumSpacing * 4 <= 160,
	      "vertical toolbar controls permit an approximately half-width dock");
}

void testCommentViewerInstallDetection()
{
	QTemporaryDir temporary;
	check(temporary.isValid(), "Comment Viewer install detection has a temporary directory");
	check(!dsk::isCommentViewerInstallDirectory(temporary.path()),
	      "an empty directory is not a Comment Viewer installation");

	QFile metadata(temporary.filePath(QStringLiteral("package.json")));
	check(metadata.open(QIODevice::WriteOnly), "create Comment Viewer package metadata fixture");
	metadata.write(R"json({"name":"dsk-comment-viewer","version":"0.2.0-beta.24"})json");
	metadata.close();
	QFile serverLauncher(temporary.filePath(QStringLiteral("start-server-hidden.vbs")));
	check(serverLauncher.open(QIODevice::WriteOnly), "create Comment Viewer server launcher fixture");
	serverLauncher.write("fixture");
	serverLauncher.close();
	check(!dsk::isCommentViewerInstallDirectory(temporary.path()),
	      "a partial Comment Viewer installation is rejected");

	QFile appLauncher(temporary.filePath(QStringLiteral("start-hidden.vbs")));
	check(appLauncher.open(QIODevice::WriteOnly), "create Comment Viewer app launcher fixture");
	appLauncher.write("fixture");
	appLauncher.close();
	check(dsk::isCommentViewerInstallDirectory(temporary.path()),
	      "a complete independent Comment Viewer installation is detected");

	QTemporaryDir installations;
	check(installations.isValid(), "Comment Viewer candidate detection has a temporary root");
	auto createViewer = [](const QString &directory, const QByteArray &runtimeProfile) {
		check(QDir().mkpath(directory), "create Comment Viewer candidate directory");
		for (const auto &[name, contents] : {
			     std::pair{QStringLiteral("package.json"),
				       QByteArrayLiteral(R"({"name":"dsk-comment-viewer","version":"0.2.0-beta.142"})")},
			     std::pair{QStringLiteral("start-server-hidden.vbs"), QByteArrayLiteral("fixture")},
			     std::pair{QStringLiteral("start-hidden.vbs"), QByteArrayLiteral("fixture")},
			     std::pair{QStringLiteral("runtime-profile.json"), runtimeProfile},
		     }) {
			QFile file(QDir(directory).filePath(name));
			check(file.open(QIODevice::WriteOnly), "create Comment Viewer candidate file");
			file.write(contents);
		}
	};

	const QString twitchDirectory =
		QDir(installations.path()).filePath(QStringLiteral("DSKTwitchCommentViewer"));
	createViewer(twitchDirectory,
		     QByteArrayLiteral(R"({"schemaVersion":1,"edition":"public","instance":"twitch-focused","port":17325})"));
	const auto twitchOnly = dsk::detectCommentViewerInstallation({}, installations.path());
	check(twitchOnly.has_value(), "a Twitch-focused Viewer is detected when the standard Viewer is absent");
	check(twitchOnly && twitchOnly->directory == twitchDirectory,
	      "the Twitch-focused Viewer uses its independent install directory");
	check(twitchOnly && twitchOnly->baseUrl == QUrl(QStringLiteral("http://127.0.0.1:17325")),
	      "the Twitch-focused Viewer uses its fixed isolated port");
	check(dsk::commentViewerObsIntegrationUrlForBase(twitchOnly->baseUrl) ==
		      QUrl(QStringLiteral("http://127.0.0.1:17325/api/integrations/obs/v1")),
	      "the OBS probe endpoint is derived from the same detected Viewer base URL");

	const QString standardDirectory =
		QDir(installations.path()).filePath(QStringLiteral("DSKCommentViewer"));
	createViewer(standardDirectory,
		     QByteArrayLiteral(R"({"schemaVersion":1,"edition":"public","instance":"public","port":17321})"));
	const auto standardPreferred = dsk::detectCommentViewerInstallation({}, installations.path());
	check(standardPreferred && standardPreferred->directory == standardDirectory,
	      "the standard Viewer remains preferred when both products are installed");
	check(standardPreferred && standardPreferred->baseUrl == QUrl(QStringLiteral("http://127.0.0.1:17321")),
	      "the standard Viewer keeps the existing loopback contract");

	const QString invalidStandardDirectory =
		QDir(installations.path()).filePath(QStringLiteral("InvalidStandardViewer"));
	createViewer(invalidStandardDirectory,
		     QByteArrayLiteral(R"({"schemaVersion":2,"edition":"public","instance":"public","port":17321})"));
	check(!dsk::commentViewerInstallationAt(invalidStandardDirectory, true),
	      "a standard Viewer with an unsupported runtime-profile schema is rejected");

	const auto twitchIntegration = dsk::parseCommentViewerObsIntegration(
		QByteArrayLiteral(R"({"ok":true,"service":"dsk-comment-viewer","schemaVersion":1,"appVersion":"0.2.0-beta.142","integration":"obs-browser-dock","obsDock":{"viewerPath":"/viewer?dock=chat&send=1","capabilities":["comments.read","comments.send"]}})"),
		QUrl(QStringLiteral("http://127.0.0.1:17325")));
	check(twitchIntegration &&
		      twitchIntegration->viewerUrl ==
			      QUrl(QStringLiteral("http://127.0.0.1:17325/viewer?dock=chat&send=1")),
	      "the OBS integration contract stays pinned to the detected Twitch-focused loopback port");
	check(dsk::commentViewerBrowserDockUrl(twitchIntegration->viewerUrl) ==
		      QUrl(QStringLiteral("http://localhost:17325/viewer?dock=chat&send=1")),
	      "the Twitch-focused Dock keeps the isolated localhost browser pool");
	check(dsk::commentViewerBrowserDockUrl(
		      QUrl(QStringLiteral("https://example.invalid/viewer?dock=chat&send=1"))).isEmpty(),
	      "the Comment Viewer Dock rejects non-loopback origins");
}

void testCommentViewerIntegrationProbePolicy()
{
	using dsk::CommentViewerProbeAction;
	using dsk::CommentViewerMaxProbeAttempts;
	using dsk::commentViewerIntegrationEnabledAtStartup;
	using dsk::commentViewerProbeAction;
	using dsk::shouldReconnectCommentViewerAfterOpen;

	check(commentViewerIntegrationEnabledAtStartup(true),
	      "an installed Comment Viewer enables integration at startup");
	check(!commentViewerIntegrationEnabledAtStartup(false),
	      "a missing Comment Viewer keeps integration off at startup");
	check(commentViewerProbeAction(false, 7, 7, true, false, 0, 10) == CommentViewerProbeAction::Ignore,
	      "a disabled Comment Viewer integration ignores a successful stale probe");
	check(commentViewerProbeAction(true, 8, 7, true, false, 0, 10) == CommentViewerProbeAction::Ignore,
	      "a superseded Comment Viewer probe cannot recreate the dock");
	check(commentViewerProbeAction(true, 7, 7, true, false, 0, 10) == CommentViewerProbeAction::Connect,
	      "a current valid probe connects the Comment Viewer dock");
	check(commentViewerProbeAction(true, 7, 7, false, false, 0, 10) == CommentViewerProbeAction::Launch,
	      "the first failed probe launches an installed but stopped Viewer");
	check(commentViewerProbeAction(true, 7, 7, false, true, 0, 10) == CommentViewerProbeAction::Retry,
	      "a failed post-launch probe retries while attempts remain");
	check(commentViewerProbeAction(true, 7, 7, false, true, CommentViewerMaxProbeAttempts - 1,
				       CommentViewerMaxProbeAttempts) == CommentViewerProbeAction::GiveUp,
	      "the final failed post-launch probe gives up without leaving a dead dock");
	check(shouldReconnectCommentViewerAfterOpen(true, false, true),
	      "opening an installed Comment Viewer restarts a probe after startup retries expire");
	check(!shouldReconnectCommentViewerAfterOpen(false, false, true),
	      "opening the Viewer does not bypass an explicitly disabled integration");
	check(!shouldReconnectCommentViewerAfterOpen(true, true, true),
	      "opening the Viewer cannot restart integration while OBS is shutting down");
	check(!shouldReconnectCommentViewerAfterOpen(true, false, false),
	      "opening a missing Viewer does not start a pointless integration probe");
}

void testExperimentalSceneRoutingPolicy()
{
	check(!dsk::experimentalFeatureEnabled({}), "experimental features default off");
	check(!dsk::experimentalFeatureEnabled(QByteArrayLiteral("0")), "zero keeps an experimental feature off");
	check(!dsk::experimentalFeatureEnabled(QByteArrayLiteral("false")), "false keeps an experimental feature off");
	check(dsk::experimentalFeatureEnabled(QByteArrayLiteral("1")), "one enables an experimental feature");
	check(dsk::experimentalFeatureEnabled(QByteArrayLiteral(" TRUE ")), "true enables an experimental feature");
}

} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);

	testObsProgramSharing();
	testOutputTargetHelpers();
	testLayoutsAndProfiles();
	testVerticalLayoutChangeClassification();
	testSettingsCodec();
	testPlatformRegistry();
	testOAuthProviders();
	testYouTubeApiWarningHelpers();
	testRuntimeStatusHelpers();
	testOutputSignalPolicy();
	testStreamControlsState();
	testVisibleRefreshGate();
	testSecretStoreHelpers();
	testYouTubeBroadcastSelection();
	testYouTubeArchiveRotationHelpers();
	testSharedReservationRecovery();
	testYouTubeStreamOptions();
	testCommentViewerObsIntegrationContract();
	testCommentViewerYouTubeBroadcastSelectionContract();
	testCommentViewerInstallDetection();
	testCommentViewerIntegrationProbePolicy();
	testVerticalToolbarResponsivePolicy();
	testExperimentalSceneRoutingPolicy();
	testDataFiles();

	if (failures > 0) {
		std::cerr << failures << " smoke test checks failed.\n";
		return 1;
	}

	std::cout << "All smoke tests passed.\n";
	return 0;
}
