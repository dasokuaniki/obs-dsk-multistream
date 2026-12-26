#pragma once

#include "ui/localized-text.hpp"
#include "core/youtube-api-warning.hpp"

namespace dsk {

inline QString validationMessageForDisplay(const QString &message)
{
	if (message == QStringLiteral("Login mode does not match the selected platform."))
		return localizedText("TargetEdit.ValidationAuthMode", "Login mode does not match the selected platform.");
	if (message == QStringLiteral("Server URL is empty."))
		return localizedText("TargetEdit.ValidationServerEmpty", "Enter a server URL.");
	if (message == QStringLiteral("Server URL must start with rtmp:// or rtmps://."))
		return localizedText("TargetEdit.ValidationServerScheme",
			    "The server URL must start with rtmp:// or rtmps://.");
	if (message == QStringLiteral("Server URL must include a host name."))
		return localizedText("TargetEdit.ValidationServerHost", "The server URL does not contain a host name.");
	if (message == QStringLiteral("The legacy generic RTMP URL cannot be used. Paste the server URL issued for this stream."))
		return localizedText("TargetEdit.ValidationLegacyUrl",
			    "The legacy generic RTMP URL cannot be used. Paste the server URL issued for this stream.");
	if (message == QStringLiteral("Server URL needs its hidden part again."))
		return localizedText("TargetEdit.ValidationServerParams",
			    "To change the stream key, paste the complete server URL again as well.");
	if (message == QStringLiteral("Check the provider ingest server. Enter credentials separately from the server URL."))
		return localizedText("TargetEdit.ValidationServerEndpoint",
			    "Check the server URL. Paste the one issued by the service, without a user name, password or #.");
	if (message == QStringLiteral("Stream key is empty."))
		return localizedText("TargetEdit.ValidationStreamKey", "Enter a stream key.");
	if (message == QStringLiteral("Stream key is needed for the new server."))
		return localizedText("TargetEdit.ValidationNewServerKey",
			    "The server URL has changed, so the saved stream key is not used. Paste the stream key for the new server as well.");
	if (message == QStringLiteral("Reconnect settings are invalid."))
		return localizedText("TargetEdit.ValidationReconnect", "Check the reconnect settings.");
	if (message == QStringLiteral("Encoder settings are outside the supported range."))
		return localizedText("TargetEdit.ValidationEncoder", "The encoder settings are outside the supported range.");
	if (message == QStringLiteral("Fixed scene mode needs an OBS scene."))
		return localizedText("TargetEdit.ValidationFixedScene",
			    "Select an OBS scene when using Fixed scene mode.");
	if (message == QStringLiteral("YouTube archive splitting requires Login with YouTube."))
		return localizedText("TargetEdit.ValidationArchiveLogin", "Log in with YouTube to split the archive.");
	if (message == QStringLiteral("Connect YouTube and select a valid RTMPS stream for this output."))
		return localizedText("TargetEdit.ValidationSavedYouTubeStream", "Log in with YouTube and select a stream key for this output.");
	if (message == QStringLiteral("Horizontal + vertical requires Login with YouTube and normal broadcast mode."))
		return localizedText("TargetEdit.ValidationDualMode", "Horizontal + vertical requires YouTube login and normal broadcast mode.");
	if (message == QStringLiteral("Connect YouTube before selecting horizontal + vertical."))
		return localizedText("TargetEdit.ValidationDualLogin", "Log in with YouTube to use horizontal + vertical.");
	if (message == QStringLiteral("Select two different YouTube stream keys for horizontal and vertical."))
		return localizedText("TargetEdit.ValidationDualKeys", "Choose a different YouTube stream key for each orientation.");
	if (message == QStringLiteral("Horizontal + vertical requires YouTube RTMPS servers for both outputs."))
		return localizedText("TargetEdit.ValidationDualServer", "Choose YouTube stream keys with an RTMPS server for both outputs.");
	if (message == QStringLiteral("Target is disabled."))
		return localizedText("TargetEdit.ValidationDisabled", "Automatic starts are turned off for this destination.");
	return message;
}

inline QString streamStatusForDisplay(const QString &message)
{
	if (message == QStringLiteral("The OBS native stream is already using this YouTube key."))
		return localizedText("Controls.ObsYouTubeKeyInUse", "OBS is already using this YouTube stream key. Choose a different key.");
	if (message == youtubeConflictText(YouTubeStreamConflict::AutoStart))
		return localizedText("Controls.BroadcastSharedAuto", "Turn off Auto-start on the other broadcast using the horizontal key, then retry.");
	if (message == youtubeConflictText(YouTubeStreamConflict::Live))
		return localizedText("Controls.BroadcastLiveKey", "Another broadcast is live or starting on the horizontal key.");
	if (message == youtubeConflictText(YouTubeStreamConflict::VerticalAutoStart))
		return localizedText("Controls.BroadcastVerticalAuto", "Turn off Auto-start on the other broadcast using the vertical key, then retry.");
	if (message == youtubeConflictText(YouTubeStreamConflict::VerticalLive))
		return localizedText("Controls.BroadcastVerticalLive", "Another broadcast is live or starting on the vertical key.");
	if (message == youtubeConflictText(YouTubeStreamConflict::WrongVertical))
		return localizedText("Controls.BroadcastWrongVertical", "Choose a broadcast assigned to the saved vertical key or its paired horizontal key.");
	if (message == youtubeConflictText(YouTubeStreamConflict::VerticalUnverified))
		return localizedText("Controls.BroadcastVerticalUnverified", "Check the vertical key and Auto-start settings in Studio, then retry.");
	if (message == youtubeConflictText(YouTubeStreamConflict::WrongHorizontal))
		return localizedText("Controls.BroadcastWrongHorizontal", "Choose the configured horizontal key in Studio, then retry.");
	if (message == youtubeConflictText(YouTubeStreamConflict::Unverified))
		return localizedText("Controls.BroadcastUnverified", "Check the stream key and broadcast settings in Studio, then retry.");
	if (message == QStringLiteral("Partial output failure"))
		return localizedText("Status.PartialFailure", "Partial output failure");
	if (message == QStringLiteral("Idle"))
		return localizedText("Status.Idle", "Idle");
	if (message == QStringLiteral("Ready"))
		return localizedText("Status.Ready", "Ready");
	if (message == QStringLiteral("Starting"))
		return localizedText("Status.Starting", "Starting");
	if (message == QStringLiteral("Connecting"))
		return localizedText("Status.Connecting", "Connecting");
	if (message == QStringLiteral("Stopping"))
		return localizedText("Status.Stopping", "Stopping");
	if (message == QStringLiteral("Reconnecting"))
		return localizedText("Status.Reconnecting", "Reconnecting");
	const QString reconnectPrefix = QStringLiteral("Reconnecting in ");
	const QString secondsSuffix = QStringLiteral(" sec");
	if (message.startsWith(reconnectPrefix) && message.endsWith(secondsSuffix)) {
		bool valid = false;
		const int seconds = message.mid(reconnectPrefix.size(), message.size() - reconnectPrefix.size() -
									 secondsSuffix.size()).toInt(&valid);
		if (valid && seconds > 0)
			return localizedText("Status.ReconnectCountdown", "Reconnecting in %1 sec").arg(seconds);
	}
	if (message == QStringLiteral("No YouTube broadcast was available. Video was not sent."))
		return localizedText("Status.YouTubeNoChoice", "No YouTube broadcast was available. Video was not sent.");
	if (message == QStringLiteral("No bound YouTube stream was available. Video was not sent."))
		return localizedText("Status.YouTubeNoBinding", "No bound YouTube stream was available. Video was not sent.");
	if (message == QStringLiteral("Choose the YouTube broadcast in DSK Streaming before video is sent."))
		return localizedText("Status.YouTubeConfirmChoice", "Choose the YouTube broadcast in DSK Streaming before video is sent.");
	if (message == QStringLiteral("Video was not sent. The selected YouTube broadcast changed. Review the stream, visibility and Auto-start before starting again."))
		return localizedText("Status.YouTubeChoiceChanged", "Video was not sent. The selected YouTube broadcast changed. Review the stream, visibility and Auto-start before starting again.");
	if (message == QStringLiteral("Video was not sent. Check the prepared YouTube reservation, stream key, visibility and Auto-start before starting."))
		return localizedText("Status.YouTubePreparedCheck", "Video was not sent. Check the prepared YouTube reservation, stream key, visibility and Auto-start before starting.");
	if (message == QStringLiteral("Video was not sent. Another YouTube broadcast on this key is live or starting. Choose a different key."))
		return localizedText("Status.YouTubeStreamLive", "Video was not sent. Another YouTube broadcast on this key is live or starting. Choose a different key.");
	if (message == QStringLiteral("Video was not sent. Could not verify the stream binding, status or Auto-start of another YouTube broadcast. Check Studio and retry."))
		return localizedText("Status.YouTubeStreamUnverified", "Video was not sent. Could not verify the stream binding, status or Auto-start of another YouTube broadcast. Check Studio and retry.");
	if (message == QStringLiteral("Another broadcast using this stream key has Auto-start enabled. Video was not sent; disable Auto-start on the other broadcast and retry."))
		return localizedText("Status.YouTubeStreamAutoStart", "Another broadcast using this stream key has Auto-start enabled. Video was not sent; disable Auto-start on the other broadcast and retry.");
	if (message == QStringLiteral("YouTube broadcast settings changed or could not be verified after connecting. Output stopped. Check Studio before retrying."))
		return localizedText("Status.YouTubeChangedAfterConnection", "YouTube broadcast settings changed or could not be verified after connecting. Output stopped. Check Studio before retrying.");
	if (message == QStringLiteral("Checking YouTube broadcast before RTMP"))
		return localizedText("Status.YouTubePreflight", "Checking YouTube broadcast before RTMP");
	if (message == QStringLiteral("Failed"))
		return localizedText("Status.Failed", "Failed");
	if (message == QStringLiteral("Error"))
		return localizedText("Status.Error", "Error");
	if (message == QStringLiteral("Stopped"))
		return localizedText("Status.Stopped", "Stopped");
	if (message == QStringLiteral("Live"))
		return localizedText("Status.Live", "Live");
	if (message == QStringLiteral("Auto start off"))
		return localizedText("Status.AutoOff", "Auto start off");
	if (message == QStringLiteral("Needs login"))
		return localizedText("Status.NeedsLogin", "Needs login");
	if (message == QStringLiteral("API warning"))
		return localizedText("Status.ApiWarning", "API warning");
	if (message == QStringLiteral("RTMP only"))
		return localizedText("Status.RtmpOnly", "RTMP only");
	if (message == QStringLiteral("RTMP sending"))
		return localizedText("Status.RtmpSending", "RTMP sending");
	if (message == QStringLiteral("RTMP reconnected"))
		return localizedText("Status.RtmpReconnected", "RTMP reconnected");
	if (message == QStringLiteral("YouTube Live"))
		return localizedText("Status.YouTubeLive", "YouTube Live");
	if (message == QStringLiteral("YouTube broadcast is live"))
		return localizedText("Status.YouTubeLiveDetail", "YouTube broadcast is live");
	if (message == QStringLiteral("YouTube testing"))
		return localizedText("Status.YouTubeTesting", "YouTube testing");
	if (message == QStringLiteral("YouTube starting"))
		return localizedText("Status.YouTubeStarting", "YouTube starting");
	if (message == QStringLiteral("YouTube monitor is testing"))
		return localizedText("Status.YouTubeTestingDetail", "YouTube monitor is testing");
	if (message == youtubeEndedText())
		return localizedText("Status.YouTubeEnded", "YouTube broadcast ended or was revoked. Output stopped.");
	if (message == youtubeStudioCheckText())
		return localizedText("Status.YouTubeStudioCheck", "Unable to verify YouTube broadcast status. Check YouTube Studio.");
	if (message == youtubeAutoStartEnabledText())
		return localizedText("Status.YouTubeAutoEnabled", "Auto-start enabled - check the broadcast in YouTube Studio");
	if (message == QStringLiteral("YouTube is switching to live"))
		return localizedText("Status.YouTubeLiveStarting", "YouTube is switching to live");
	if (message == QStringLiteral("RTMP connected - checking YouTube Live"))
		return localizedText("Status.YTCheck", "RTMP connected - checking YouTube Live");
	if (message == QStringLiteral("RTMP connected - YouTube preparing"))
		return localizedText("Status.YTPreparing", "RTMP connected - YouTube preparing");
	if (message == QStringLiteral("YouTube preparing - reconnect login"))
		return localizedText("Status.YTBadAuth", "YouTube preparing - reconnect login");
	if (message == QStringLiteral("RTMP connected - YouTube login expired"))
		return localizedText("Status.YTExpired", "RTMP connected - YouTube login expired");
	if (message == QStringLiteral("YouTube preparing - start in YouTube Studio"))
		return localizedText("Status.YTManual", "YouTube preparing - start in YouTube Studio");
	if (message == QStringLiteral("YouTube preparing - API quota blocked"))
		return localizedText("Status.YTQuota", "YouTube preparing - API quota blocked");
	if (message == QStringLiteral("YouTube preparing - stream key mismatch"))
		return localizedText("Status.YTKey", "YouTube preparing - stream key mismatch");
	if (message == QStringLiteral("YouTube preparing - multiple broadcasts"))
		return localizedText("Status.YTMultiple", "YouTube preparing - multiple broadcasts");
	if (message == QStringLiteral("RTMP connected - waiting for YouTube signal"))
		return localizedText("Status.YTSignal", "RTMP connected - waiting for YouTube signal");
	if (message == QStringLiteral("RTMP connected - YouTube API needs attention"))
		return localizedText("Status.YTAttention", "RTMP connected - YouTube API needs attention");
	return message;
}

inline QString streamErrorWithDetail(const QString &summary, const QString &detail)
{
	if (detail.trimmed().isEmpty())
		return summary;
	return localizedText("StreamError.Detail", "%1 Details: %2").arg(summary, detail.trimmed());
}

inline QString streamErrorForDisplay(const QString &message)
{
	if (message == QStringLiteral("Output is still stopping. Try again in a moment."))
		return localizedText("Status.Timeout", "Output is still stopping. Try again in a moment.");
	if (message == QStringLiteral("Could not load two different YouTube stream keys."))
		return localizedText("Status.DualKeys", "Could not load two different YouTube stream keys.");
	if (message == QStringLiteral("Video output is unavailable."))
		return localizedText("Status.VideoOutput", "Video output is unavailable.");
	if (message == QStringLiteral("Failed to create RTMP service."))
		return localizedText("Status.CreateService", "Failed to create RTMP service.");
	if (message == QStringLiteral("Failed to create output."))
		return localizedText("Status.CreateOutput", "Failed to create output.");
	if (message == QStringLiteral("Failed to create shared encoders."))
		return localizedText("Status.SharedEncoder", "Failed to create shared encoders.");
	if (message == QStringLiteral("Failed to create video encoder."))
		return localizedText("Status.VideoEncoder", "Failed to create video encoder.");
	if (message == QStringLiteral("Failed to create audio encoder."))
		return localizedText("Status.AudioEncoder", "Failed to create audio encoder.");
	if (message == QStringLiteral("OBS rejected the independent output start request."))
		return localizedText("Status.ObsRejected", "OBS rejected the independent output start request.");
	struct StopReason {
		const char *message;
		const char *key;
	};
	static constexpr StopReason reasons[] = {
		{"Bad output path or server URL.", "StreamError.BadPath"},
		{"Connection failed.", "StreamError.Connect"},
		{"Invalid stream. Check the stream key and platform ingest server.", "StreamError.InvalidStream"},
		{"Output error.", "StreamError.Output"},
		{"Disconnected.", "StreamError.Disconnected"},
		{"Unsupported output.", "StreamError.Unsupported"},
		{"No space left.", "StreamError.NoSpace"},
		{"Encoder error.", "StreamError.Encode"},
		{"HDR output is disabled.", "StreamError.Hdr"},
		{"Failed to read saved stream key:", "StreamError.SavedKey"},
	};
	for (const auto &reason : reasons) {
		const QLatin1StringView prefix(reason.message);
		if (message.startsWith(prefix))
			return streamErrorWithDetail(localizedText(reason.key, reason.message), message.mid(prefix.size()));
	}
	return validationMessageForDisplay(message);
}

inline QString streamDetailForDisplay(const QString &message)
{
	const QString horizontalPrefix = QStringLiteral("16:9: ");
	const QString verticalPrefix = QStringLiteral(" / 9:16: ");
	const qsizetype vertical = message.indexOf(verticalPrefix);
	const auto describeSide = [](const QString &side) {
		const QString failure = QStringLiteral("Failed: ");
		if (side.startsWith(failure))
			return streamStatusForDisplay(streamErrorForDisplay(side.mid(failure.size())));
		return streamStatusForDisplay(side);
	};
	if (message.startsWith(horizontalPrefix) && vertical >= horizontalPrefix.size())
		return localizedText("Status.Dual", "Horizontal: %1 / Vertical: %2")
			.arg(describeSide(message.mid(horizontalPrefix.size(), vertical - horizontalPrefix.size())),
			     describeSide(message.mid(vertical + verticalPrefix.size())));
	const QString verticalOnlyPrefix = QStringLiteral("9:16: ");
	if (message.startsWith(verticalOnlyPrefix))
		return localizedText("Status.VerticalFailure", "Vertical: %1")
			.arg(streamErrorForDisplay(message.mid(verticalOnlyPrefix.size())));
	return streamStatusForDisplay(streamErrorForDisplay(message));
}

inline QString oauthErrorForDisplay(const QString &message)
{
	struct LoginFailure {
		const char *prefix;
		const char *key;
	};
	static constexpr LoginFailure failures[] = {
		{"OAuth login timed out. Start the login again.", "LoginError.Timeout"},
		{"Could not open the system browser for OAuth login.", "LoginError.Browser"},
		{"OAuth rejected the login:", "LoginError.Rejected"},
		{"OAuth callback state did not match.", "LoginError.State"},
		{"Could not listen on ", "LoginError.Listen"},
		{"OAuth token exchange failed.", "LoginError.Token"},
		{"YouTube login did not return an offline refresh token.", "LoginError.YouTubePermission"},
		{"Twitch account lookup", "LoginError.TwitchAccount"},
		{"Twitch stream key lookup", "LoginError.TwitchKey"},
		{"Kick account lookup", "LoginError.KickAccount"},
		{"Kick did not return", "LoginError.KickKey"},
	};
	for (const auto &failure : failures) {
		if (message.startsWith(QLatin1StringView(failure.prefix)))
			return localizedText(failure.key, "%1").replace(QStringLiteral("%1"), message);
	}
	return localizedText("LoginError.Other", "Could not log in. See the OBS log for details.");
}

} // namespace dsk
