#pragma once

#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QString>

namespace dsk {

constexpr qint64 YouTubeArchiveRotationIntervalMs = (11 * 60 + 30) * 60 * 1000LL;

QString claimYouTubeArchiveSplit(const QString &directory, const QString &broadcastId);
struct YouTubeArchiveSplit {
	QString path;
	QString currentId;
	QString nextId;
	QString streamHash;
	QString privacy;
};

bool saveYouTubeArchiveSplit(const QString &path, const QString &currentId, const QString &nextId,
			    const QString &streamId, const QString &privacy);
YouTubeArchiveSplit findYouTubeArchiveSplit(const QString &directory, const QString &nextId);
bool youtubeArchiveSplitMatchesStream(const YouTubeArchiveSplit &split, const QString &streamId);

bool youtubeArchiveFrameMatches(const QJsonObject &frame, const QString &id, const QString &streamId,
				const QString &expectedPrivacy = {});

enum class YouTubeArchiveFailureAction {
	RetryLaterCurrentLive,
	ConfirmCurrentState,
	NeedsAttention,
};

qint64 youtubeArchiveRotationIntervalMs();
qint64 youtubeArchiveRotationDeadlineMs(qint64 actualStartMs);
qint64 youtubeArchiveRotationDelayMs(qint64 actualStartMs, qint64 nowMs);
qint64 youtubeArchiveRotationFallbackStartMs(bool previousArchiveConfirmedComplete,
					     qint64 sessionStartedAtMs, qint64 nowMs);
YouTubeArchiveFailureAction youtubeArchiveFailureAction(bool currentBroadcastMayBeComplete,
							 bool currentBroadcastConfirmedComplete,
							 int pollCount, int maxPolls);
qint64 youtubeBroadcastActualStartMs(const QJsonObject &broadcast, qint64 fallbackMs);
QString youtubeNextArchiveTitle(const QString &currentTitle, int nextPart);
int youtubeNextArchivePart(const QString &currentTitle);
QJsonObject youtubeArchiveBroadcastInsertBody(const QJsonObject &currentBroadcast, int nextPart,
					      const QString &scheduledStartTimeUtc);
QJsonObject youtubeMostRecentReusableCompletedBroadcast(
	const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streamsById,
	const QString &targetStreamKey = {});
QJsonObject youtubeReusedBroadcastInsertBody(const QJsonObject &completedBroadcast,
					     const QString &scheduledStartTimeUtc);

QJsonObject youtubeBroadcastTemplateInsertBody(const QJsonObject &completedBroadcast,
					       const QString &scheduledStartTimeUtc);

QJsonObject youtubeReservationBeforeBinding(QJsonObject body);

} // namespace dsk
