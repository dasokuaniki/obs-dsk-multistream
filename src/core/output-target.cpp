#include "core/output-target.hpp"

#include <QDateTime>
#include <QUrl>
#include <QUuid>

namespace dsk {

QString encoderGroupToString(EncoderGroup group)
{
	switch (group) {
	case EncoderGroup::DskHorizontal:
		return "dsk-horizontal";
	case EncoderGroup::DskVertical:
		return "dsk-vertical";
	case EncoderGroup::DskHorizontalCanvas:
		return "dsk-horizontal-canvas";
	}
	return "dsk-horizontal";
}

EncoderGroup encoderGroupFromString(const QString &value)
{
	if (value == "dsk-vertical")
		return EncoderGroup::DskVertical;
	if (value == "dsk-horizontal-canvas")
		return EncoderGroup::DskHorizontalCanvas;
	return EncoderGroup::DskHorizontal;
}

QString targetStateToString(TargetState state)
{
	switch (state) {
	case TargetState::Stopped:
		return "Stopped";
	case TargetState::Starting:
		return "Starting";
	case TargetState::Live:
		return "Live";
	case TargetState::Stopping:
		return "Stopping";
	case TargetState::Error:
		return "Error";
	}
	return "Stopped";
}

QString targetAuthModeToString(TargetAuthMode mode)
{
	switch (mode) {
	case TargetAuthMode::ManualRtmp:
		return "manual-rtmp";
	case TargetAuthMode::TwitchOAuth:
		return "twitch-oauth";
	case TargetAuthMode::YouTubeOAuth:
		return "youtube-oauth";
	case TargetAuthMode::KickOAuth:
		return "kick-oauth";
	}
	return "manual-rtmp";
}

TargetAuthMode targetAuthModeFromString(const QString &value)
{
	if (value == "twitch-oauth")
		return TargetAuthMode::TwitchOAuth;
	if (value == "youtube-oauth")
		return TargetAuthMode::YouTubeOAuth;
	if (value == "kick-oauth")
		return TargetAuthMode::KickOAuth;
	return TargetAuthMode::ManualRtmp;
}

QString targetAuthModeDisplayName(TargetAuthMode mode)
{
	switch (mode) {
	case TargetAuthMode::ManualRtmp:
		return "Manual RTMP key";
	case TargetAuthMode::TwitchOAuth:
		return "Login with Twitch";
	case TargetAuthMode::YouTubeOAuth:
		return "Login with YouTube";
	case TargetAuthMode::KickOAuth:
		return "Login with Kick";
	}
	return "Manual RTMP key";
}

QString youtubeBroadcastModeToString(YouTubeBroadcastMode mode)
{
	switch (mode) {
	case YouTubeBroadcastMode::Normal:
		return QStringLiteral("normal");
	case YouTubeBroadcastMode::ArchiveRotation:
		return QStringLiteral("archive-rotation");
	}
	return QStringLiteral("normal");
}

YouTubeBroadcastMode youtubeBroadcastModeFromString(const QString &value)
{
	if (value == QStringLiteral("archive-rotation"))
		return YouTubeBroadcastMode::ArchiveRotation;
	return YouTubeBroadcastMode::Normal;
}

QString youtubeBroadcastModeDisplayName(YouTubeBroadcastMode mode)
{
	switch (mode) {
	case YouTubeBroadcastMode::Normal:
		return QStringLiteral("Normal - keep one YouTube broadcast");
	case YouTubeBroadcastMode::ArchiveRotation:
		return QStringLiteral("Archive rotation");
	}
	return QStringLiteral("Normal - keep one YouTube broadcast");
}

QString targetSceneModeToString(TargetSceneMode mode)
{
	switch (mode) {
	case TargetSceneMode::FollowObs:
		return "follow-obs";
	case TargetSceneMode::FixedScene:
		return "fixed-scene";
	case TargetSceneMode::LinkedScene:
		return "linked-scene";
	}
	return "follow-obs";
}

TargetSceneMode targetSceneModeFromString(const QString &value)
{
	if (value == "fixed-scene")
		return TargetSceneMode::FixedScene;
	if (value == "linked-scene")
		return TargetSceneMode::LinkedScene;
	return TargetSceneMode::FollowObs;
}

QString targetSceneModeDisplayName(TargetSceneMode mode)
{
	switch (mode) {
	case TargetSceneMode::FollowObs:
		return "Follow OBS Program";
	case TargetSceneMode::FixedScene:
		return "Fixed OBS Scene";
	case TargetSceneMode::LinkedScene:
		return "Linked OBS Scene";
	}
	return "Follow OBS Program";
}

bool platformSupportsAuthMode(const QString &platformId, TargetAuthMode mode)
{
	if (mode == TargetAuthMode::ManualRtmp)
		return true;
	if (mode == TargetAuthMode::TwitchOAuth)
		return platformId == "twitch";
	if (mode == TargetAuthMode::YouTubeOAuth)
		return platformId == "youtube";
	if (mode == TargetAuthMode::KickOAuth)
		return platformId == "kick";
	return false;
}

bool migratePublisherManagedOAuthCredentials(OutputTarget &target)
{
	if (target.authMode != TargetAuthMode::TwitchOAuth && target.authMode != TargetAuthMode::KickOAuth)
		return false;

	// Client values are left from versions that used the broadcaster's own app.
	// Their refresh token cannot be renewed by the DSK relay.
	const bool changed = !target.oauthClientId.isEmpty() || !target.oauthClientSecret.isEmpty() ||
			     !target.oauthClientSecretRef.isEmpty();
	if (changed) {
		target.oauthClientId.clear();
		target.oauthClientSecret.clear();
		target.oauthClientSecretRef.clear();
		target.oauthRefreshToken.clear();
		target.oauthRefreshTokenRef.clear();
	}
	return changed;
}

QString maskedKey(const QString &streamKey)
{
	if (streamKey.isEmpty())
		return {};
	return QStringLiteral("********");
}

QString newTargetId()
{
	return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool validYouTubeDualServer(const QString &server)
{
	const QUrl url(server, QUrl::StrictMode);
	const QString host = url.host().toLower();
#ifdef DSK_INCLUDE_E2E_HOOKS
	if (url.isValid() && host == QStringLiteral("127.0.0.1") && url.scheme() == QStringLiteral("rtmp") &&
	    url.userInfo().isEmpty() && url.path() == QStringLiteral("/live") && url.port() > 0 &&
	    !url.hasQuery() && !url.hasFragment())
		return true;
#endif
	return url.isValid() && url.scheme().compare(QStringLiteral("rtmps"), Qt::CaseInsensitive) == 0 &&
	       (host == "a.rtmps.youtube.com" || host == "b.rtmps.youtube.com") && url.userInfo().isEmpty() &&
	       url.path() == QStringLiteral("/live2") && url.port(443) == 443 &&
	       !url.hasQuery() && !url.hasFragment();
}

static bool hasPairedYouTubeKey(const OutputTarget &target)
{
	return !target.youtubeDualOutput && target.platformId == QStringLiteral("youtube") &&
	       target.authMode == TargetAuthMode::YouTubeOAuth &&
	       (!target.youtubeVerticalKey.trimmed().isEmpty() || !target.youtubeVerticalKeyRef.trimmed().isEmpty());
}

bool usesSavedYouTubeVerticalOutput(const OutputTarget &target)
{
	return hasPairedYouTubeKey(target) && target.encoderGroup == EncoderGroup::DskVertical;
}

bool usesSavedYouTubeHorizontalOutput(const OutputTarget &target)
{
	// Moving a paired horizontal stream to OBS Main changes only the picture.
	// Keep the selected ingest and manual Studio start. Archive rotation has its own API flow.
	return hasPairedYouTubeKey(target) &&
	       (target.encoderGroup == EncoderGroup::DskHorizontalCanvas ||
		(target.encoderGroup == EncoderGroup::DskHorizontal &&
		 target.youtubeBroadcastMode == YouTubeBroadcastMode::Normal));
}

QString joinServerParams(const QString &streamKey, const QString &params)
{
	const QString key = streamKey.trimmed();
	return key.isEmpty() || params.isEmpty() ? key : key + QLatin1Char('\n') + params;
}

QString streamKeyOnly(const QString &saved)
{
	return saved.section(QLatin1Char('\n'), 0, 0);
}

QString serverParamsOnly(const QString &saved)
{
	return saved.section(QLatin1Char('\n'), 1);
}

bool validateOutputTargetConfig(const OutputTarget &target, QString *errorMessage, bool requireEnabled, bool savingDisconnect)
{
	if (requireEnabled && !target.enabled) {
		if (errorMessage)
			*errorMessage = "Target is disabled.";
		return false;
	}

	if (!platformSupportsAuthMode(target.platformId, target.authMode)) {
		if (errorMessage)
			*errorMessage = "Login mode does not match the selected platform.";
		return false;
	}

	if (target.youtubeBroadcastMode == YouTubeBroadcastMode::ArchiveRotation &&
	    (target.platformId != QStringLiteral("youtube") || target.authMode != TargetAuthMode::YouTubeOAuth)) {
		if (errorMessage)
			*errorMessage = "YouTube archive splitting requires Login with YouTube.";
		return false;
	}

	// Only the editor can persist a deliberately disconnected row. Runtime starts
	// (including individual starts with requireEnabled=false) never get this exception.
	const bool disconnected = savingDisconnect && !requireEnabled && !target.enabled && !target.startWithAll &&
				  !target.autoStartWithObs && target.authMode != TargetAuthMode::ManualRtmp &&
				  target.authAccountName.isEmpty() && target.streamKey.isEmpty() && target.authCredentialRef.isEmpty() &&
				  target.youtubeVerticalKey.isEmpty() && target.youtubeVerticalKeyRef.isEmpty() &&
				  target.oauthRefreshToken.isEmpty() && target.oauthRefreshTokenRef.isEmpty();
	const bool savedVertical = usesSavedYouTubeVerticalOutput(target);
	const bool savedHorizontal = usesSavedYouTubeHorizontalOutput(target);
	if (savedVertical || savedHorizontal) {
		const QString &selectedServer = savedVertical ? target.youtubeVerticalServer : target.serverUrl;
		const bool missingHorizontalKey = savedHorizontal &&
			target.streamKey.trimmed().isEmpty() && target.authCredentialRef.trimmed().isEmpty();
		if ((target.oauthRefreshToken.isEmpty() && target.oauthRefreshTokenRef.isEmpty()) ||
		    target.youtubeBroadcastMode != YouTubeBroadcastMode::Normal ||
		    !validYouTubeDualServer(selectedServer) || missingHorizontalKey) {
			if (errorMessage)
				*errorMessage = QStringLiteral("Connect YouTube and select a valid RTMPS stream for this output.");
			return false;
		}
	}

	if (target.youtubeDualOutput) {
		if (target.platformId != QStringLiteral("youtube") || target.authMode != TargetAuthMode::YouTubeOAuth ||
		    target.youtubeBroadcastMode != YouTubeBroadcastMode::Normal ||
		    (target.encoderGroup != EncoderGroup::DskHorizontal &&
		     target.encoderGroup != EncoderGroup::DskHorizontalCanvas)) {
			if (errorMessage)
				*errorMessage = QStringLiteral("Horizontal + vertical requires Login with YouTube and normal broadcast mode.");
			return false;
		}
		if (!disconnected) {
			if (target.oauthRefreshToken.isEmpty() && target.oauthRefreshTokenRef.isEmpty()) {
				if (errorMessage)
					*errorMessage = QStringLiteral("Connect YouTube before selecting horizontal + vertical.");
				return false;
			}
			const QString horizontal = target.streamKey.trimmed();
			const QString vertical = target.youtubeVerticalKey.trimmed();
			const bool sameKey = !horizontal.isEmpty() && horizontal == vertical;
			const bool sameRef = !target.authCredentialRef.isEmpty() && target.authCredentialRef == target.youtubeVerticalKeyRef;
			if ((horizontal.isEmpty() && target.authCredentialRef.isEmpty()) ||
			    (vertical.isEmpty() && target.youtubeVerticalKeyRef.isEmpty()) || sameKey || sameRef) {
				if (errorMessage)
					*errorMessage = QStringLiteral("Select two different YouTube stream keys for horizontal and vertical.");
				return false;
			}
			if (!validYouTubeDualServer(target.serverUrl) || !validYouTubeDualServer(target.youtubeVerticalServer)) {
				if (errorMessage)
					*errorMessage = QStringLiteral("Horizontal + vertical requires YouTube RTMPS servers for both outputs.");
				return false;
			}
		}
	}

	const QString serverUrl = target.serverUrl.trimmed();
	if (serverUrl.isEmpty()) {
		if (errorMessage)
			*errorMessage = "Server URL is empty.";
		return false;
	}

	const QUrl url(serverUrl, QUrl::StrictMode);
	const QString scheme = url.scheme().toLower();
	if (!url.isValid() || (scheme != "rtmp" && scheme != "rtmps")) {
		if (errorMessage)
			*errorMessage = "Server URL must start with rtmp:// or rtmps://.";
		return false;
	}
	if (url.host().trimmed().isEmpty()) {
		if (errorMessage)
			*errorMessage = "Server URL must include a host name.";
		return false;
	}
	const QString host = url.host().toLower();
	const bool secure = scheme == "rtmps" && url.port(443) == 443;
	const bool plain = scheme == "rtmp" && url.port(1935) == 1935;
	const bool badEndpoint = !url.userInfo().isEmpty() || url.hasFragment() || url.hasQuery() ||
		(target.authMode == TargetAuthMode::YouTubeOAuth && !validYouTubeDualServer(serverUrl) &&
		 !(plain && (host == "a.rtmp.youtube.com" || host == "b.rtmp.youtube.com") && url.path() == "/live2")) ||
		(target.authMode == TargetAuthMode::TwitchOAuth &&
		 (!(secure || plain) || url.path() != "/app" ||
		  !(host == "live.twitch.tv" || host.endsWith(".contribute.live-video.net") ||
		    host.endsWith(".global-contribute.live-video.net")))) ||
		(target.authMode == TargetAuthMode::KickOAuth &&
		 (!secure || !(host.endsWith(".kick.com") || host.endsWith(".global-contribute.live-video.net"))));
	if (badEndpoint) {
		if (errorMessage)
			*errorMessage = "Check the provider ingest server. Enter credentials separately from the server URL.";
		return false;
	}
	if (target.platformId == QStringLiteral("tiktok") &&
	    url.host().compare(QStringLiteral("push.tiktokcdn.com"), Qt::CaseInsensitive) == 0 &&
	    url.path().compare(QStringLiteral("/live"), Qt::CaseInsensitive) == 0) {
		if (errorMessage)
			*errorMessage = "The legacy generic RTMP URL cannot be used. Paste the server URL issued for this stream.";
		return false;
	}

	const bool resolvesStreamKeyAtStart =
		target.platformId == QStringLiteral("youtube") && target.authMode == TargetAuthMode::YouTubeOAuth;
	if (!disconnected && !resolvesStreamKeyAtStart && target.streamKey.trimmed().isEmpty() &&
	    target.authCredentialRef.trimmed().isEmpty()) {
		if (errorMessage)
			*errorMessage = "Stream key is empty.";
		return false;
	}

	if (target.reconnectEnabled &&
	    (target.reconnectMaxRetries < 0 || target.reconnectMaxRetries > 1000 ||
	     target.reconnectDelaySeconds <= 0 || target.reconnectDelaySeconds > 3600)) {
		if (errorMessage)
			*errorMessage = "Reconnect settings are invalid.";
		return false;
	}

	if (target.videoBitrateKbps < 0 || target.videoBitrateKbps > 200000 ||
	    target.audioBitrateKbps < 0 || target.audioBitrateKbps > 2048 ||
	    target.keyframeSeconds < 0 || target.keyframeSeconds > 20) {
		if (errorMessage)
			*errorMessage = "Encoder settings are outside the supported range.";
		return false;
	}

	if (targetSupportsSeparateObsScene(target) && target.sceneMode == TargetSceneMode::FixedScene &&
	    target.sceneName.trimmed().isEmpty()) {
		if (errorMessage)
			*errorMessage = "Fixed scene mode needs an OBS scene.";
		return false;
	}

	if (errorMessage)
		errorMessage->clear();
	return true;
}

QVector<QString> startAllTargetIds(const QVector<OutputTarget> &targets)
{
	QVector<QString> ids;
	for (const auto &target : targets) {
		if (target.enabled && target.startWithAll)
			ids.push_back(target.id);
	}
	return ids;
}

} // namespace dsk
