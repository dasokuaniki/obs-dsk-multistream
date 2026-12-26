#include "core/youtube-archive-rotation.hpp"

#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QSaveFile>

namespace dsk {

static QString splitDigest(const QString &value)
{
	return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

static QString splitFileName(const QString &id)
{
	return QStringLiteral("split-") + splitDigest(id) + QStringLiteral(".pending");
}

static bool validSplitPrivacy(const QString &privacy)
{
	return privacy == "private" || privacy == "unlisted" || privacy == "public";
}

// Acquire before POST. A crash or lost response must not cause a second
// broadcast to be created for the same live event on restart.
QString claimYouTubeArchiveSplit(const QString &directory, const QString &broadcastId)
{
	if (directory.isEmpty() || broadcastId.isEmpty() || !QDir().mkpath(directory))
		return {};
	QFile marker(QDir(directory).filePath(splitFileName(broadcastId)));
	if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly))
		return {};
	return marker.fileName();
}

bool saveYouTubeArchiveSplit(const QString &path, const QString &currentId, const QString &nextId,
			    const QString &streamId, const QString &privacy)
{
	if (currentId.isEmpty() || nextId.isEmpty() || currentId == nextId || streamId.isEmpty() ||
	    !validSplitPrivacy(privacy) || QFileInfo(path).fileName() != splitFileName(currentId) ||
	    !QFile::exists(path))
		return false;
	const QJsonObject record{{"current", currentId}, {"next", nextId}, {"streamHash", splitDigest(streamId)},
				 {"privacy", privacy}};
	const auto payload = QJsonDocument(record).toJson(QJsonDocument::Compact);
	QSaveFile file(path);
	return file.open(QIODevice::WriteOnly) && file.write(payload) == payload.size() && file.commit();
}

YouTubeArchiveSplit findYouTubeArchiveSplit(const QString &directory, const QString &nextId)
{
	if (directory.isEmpty() || nextId.isEmpty())
		return {};
	const QDir dir(directory);
	for (const auto &entry : dir.entryInfoList({"split-*.pending"}, QDir::Files | QDir::NoSymLinks)) {
		QFile file(entry.absoluteFilePath());
		if (entry.size() > 4096 || !file.open(QIODevice::ReadOnly))
			continue;
		const auto record = QJsonDocument::fromJson(file.read(4096)).object();
		YouTubeArchiveSplit split{file.fileName(), record.value("current").toString(),
					  record.value("next").toString(), record.value("streamHash").toString(),
					  record.value("privacy").toString()};
		if (split.nextId == nextId && !split.currentId.isEmpty() && split.currentId != nextId &&
		    entry.fileName() == splitFileName(split.currentId) && validSplitPrivacy(split.privacy))
			return split;
	}
	return {};
}

bool youtubeArchiveSplitMatchesStream(const YouTubeArchiveSplit &split, const QString &streamId)
{
	return !streamId.isEmpty() && split.streamHash == splitDigest(streamId);
}

bool youtubeArchiveFrameMatches(const QJsonObject &frame, const QString &id, const QString &streamId,
				const QString &expectedPrivacy)
{
	const auto status = frame.value("status").toObject();
	const auto details = frame.value("contentDetails").toObject();
	const auto privacy = status.value("privacyStatus").toString();
	if (id.isEmpty() || streamId.isEmpty() || frame.value("id").toString() != id ||
	    details.value("boundStreamId").toString() != streamId ||
	    (privacy != "private" && privacy != "unlisted" && privacy != "public"))
		return false;
	if (expectedPrivacy.isEmpty())
		return status.value("lifeCycleStatus").toString() == "live";
	return privacy == expectedPrivacy && status.value("lifeCycleStatus").toString() == "ready" &&
	       !details.value("enableAutoStart").toBool(true) &&
	       !details.value("monitorStream").toObject().value("enableMonitorStream").toBool(true);
}


namespace {

QJsonObject youtubeBroadcastInsertBody(const QJsonObject &sourceBroadcast,
				       const QString &title,
				       const QString &scheduledStartTimeUtc)
{
	const QJsonObject sourceSnippet = sourceBroadcast.value(QStringLiteral("snippet")).toObject();
	QJsonObject snippet;
	snippet.insert(QStringLiteral("title"), title);
	snippet.insert(QStringLiteral("description"), sourceSnippet.value(QStringLiteral("description")).toString());
	snippet.insert(QStringLiteral("scheduledStartTime"), scheduledStartTimeUtc);

	const QJsonObject sourceStatus = sourceBroadcast.value(QStringLiteral("status")).toObject();
	QJsonObject status;
	status.insert(QStringLiteral("privacyStatus"),
		      sourceStatus.value(QStringLiteral("privacyStatus")).toString(QStringLiteral("private")));
	if (sourceStatus.value(QStringLiteral("selfDeclaredMadeForKids")).isBool())
		status.insert(QStringLiteral("selfDeclaredMadeForKids"),
			      sourceStatus.value(QStringLiteral("selfDeclaredMadeForKids")));

	const QJsonObject sourceDetails = sourceBroadcast.value(QStringLiteral("contentDetails")).toObject();
	QJsonObject details;
	details.insert(QStringLiteral("enableAutoStart"), false);
	details.insert(QStringLiteral("enableAutoStop"), true);
	details.insert(QStringLiteral("monitorStream"),
		       QJsonObject{{QStringLiteral("enableMonitorStream"), false}});
	for (const QString &field : {QStringLiteral("enableDvr"), QStringLiteral("recordFromStart")}) {
		if (sourceDetails.value(field).isBool())
			details.insert(field, sourceDetails.value(field));
	}
	const QString latency = sourceDetails.value(QStringLiteral("latencyPreference")).toString();
	if (latency == QStringLiteral("normal") || latency == QStringLiteral("low") ||
	    latency == QStringLiteral("ultraLow"))
		details.insert(QStringLiteral("latencyPreference"), latency);

	return QJsonObject{
		{QStringLiteral("snippet"), snippet},
		{QStringLiteral("status"), status},
		{QStringLiteral("contentDetails"), details},
	};
}

qint64 youtubeCompletedBroadcastTimeMs(const QJsonObject &broadcast)
{
	const QJsonObject snippet = broadcast.value(QStringLiteral("snippet")).toObject();
	for (const QString &field : {QStringLiteral("actualEndTime"),
				     QStringLiteral("actualStartTime"),
				     QStringLiteral("scheduledStartTime")}) {
		const QDateTime parsed = QDateTime::fromString(snippet.value(field).toString(), Qt::ISODate);
		if (parsed.isValid())
			return parsed.toMSecsSinceEpoch();
	}
	return 0;
}

} // namespace

qint64 youtubeArchiveRotationIntervalMs()
{
	bool parsed = false;
	const int minutes = qEnvironmentVariableIntValue("DSK_YOUTUBE_ARCHIVE_ROTATION_MINUTES", &parsed);
	constexpr int DefaultMinutes = 11 * 60 + 30;
	if (!parsed || minutes < 1 || minutes > DefaultMinutes)
		return YouTubeArchiveRotationIntervalMs;
	return qint64(minutes) * 60 * 1000;
}

qint64 youtubeArchiveRotationDeadlineMs(qint64 actualStartMs)
{
	return actualStartMs > 0 ? actualStartMs + youtubeArchiveRotationIntervalMs() : 0;
}

qint64 youtubeArchiveRotationDelayMs(qint64 actualStartMs, qint64 nowMs)
{
	return qMax<qint64>(0, youtubeArchiveRotationDeadlineMs(actualStartMs) - nowMs);
}

qint64 youtubeArchiveRotationFallbackStartMs(bool previousArchiveConfirmedComplete,
					     qint64 sessionStartedAtMs, qint64 nowMs)
{
	if (previousArchiveConfirmedComplete || sessionStartedAtMs <= 0)
		return nowMs;
	return sessionStartedAtMs;
}

YouTubeArchiveFailureAction youtubeArchiveFailureAction(bool currentBroadcastMayBeComplete,
							 bool currentBroadcastConfirmedComplete,
							 int pollCount, int maxPolls)
{
	if (!currentBroadcastMayBeComplete)
		return YouTubeArchiveFailureAction::RetryLaterCurrentLive;
	if (currentBroadcastConfirmedComplete || maxPolls <= 0 || pollCount >= maxPolls)
		return YouTubeArchiveFailureAction::NeedsAttention;
	return YouTubeArchiveFailureAction::ConfirmCurrentState;
}

qint64 youtubeBroadcastActualStartMs(const QJsonObject &broadcast, qint64 fallbackMs)
{
	const QString value = broadcast.value(QStringLiteral("snippet"))
				      .toObject()
				      .value(QStringLiteral("actualStartTime"))
				      .toString()
				      .trimmed();
	const QDateTime parsed = QDateTime::fromString(value, Qt::ISODate);
	return parsed.isValid() ? parsed.toMSecsSinceEpoch() : fallbackMs;
}

QString youtubeNextArchiveTitle(const QString &currentTitle, int nextPart)
{
	QString base = currentTitle.trimmed();
	static const QRegularExpression suffix(
		QStringLiteral(R"(\s*[\(（]Part\s+\d+[\)）]\s*$)"),
		QRegularExpression::CaseInsensitiveOption);
	base.remove(suffix);
	if (base.isEmpty())
		base = QStringLiteral("Live stream");
	const QString partSuffix = QStringLiteral(" (Part %1)").arg(qMax(2, nextPart));
	const int maxBaseLength = qMax(1, 100 - partSuffix.size());
	if (base.size() > maxBaseLength)
		base = base.left(maxBaseLength).trimmed();
	return base + partSuffix;
}

int youtubeNextArchivePart(const QString &currentTitle)
{
	static const QRegularExpression suffix(
		QStringLiteral(R"([\(（]Part\s+(\d+)[\)）]\s*$)"),
		QRegularExpression::CaseInsensitiveOption);
	const QRegularExpressionMatch match = suffix.match(currentTitle.trimmed());
	bool ok = false;
	const int currentPart = match.hasMatch() ? match.captured(1).toInt(&ok) : 0;
	return ok && currentPart >= 1 && currentPart < 9999 ? currentPart + 1 : 2;
}

QJsonObject youtubeArchiveBroadcastInsertBody(const QJsonObject &currentBroadcast, int nextPart,
					      const QString &scheduledStartTimeUtc)
{
	const QJsonObject currentSnippet = currentBroadcast.value(QStringLiteral("snippet")).toObject();
	return youtubeBroadcastInsertBody(
		currentBroadcast,
		youtubeNextArchiveTitle(currentSnippet.value(QStringLiteral("title")).toString(), nextPart),
		scheduledStartTimeUtc);
}

QJsonObject youtubeMostRecentReusableCompletedBroadcast(
	const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streamsById,
	const QString &targetStreamKey)
{
	const QString cleanTargetKey = targetStreamKey.trimmed();
	QJsonObject selected;
	qint64 selectedTimeMs = -1;
	QString selectedId;
	for (const QJsonValue &value : broadcasts) {
		const QJsonObject broadcast = value.toObject();
		if (broadcast.value(QStringLiteral("status"))
			    .toObject()
			    .value(QStringLiteral("lifeCycleStatus"))
			    .toString() != QStringLiteral("complete"))
			continue;
		const QString streamId = broadcast.value(QStringLiteral("contentDetails"))
					 .toObject()
					 .value(QStringLiteral("boundStreamId"))
					 .toString()
					 .trimmed();
		const QJsonObject stream = streamsById.value(streamId);
		if (streamId.isEmpty() || stream.isEmpty() ||
		    !stream.value(QStringLiteral("contentDetails"))
			    .toObject()
			    .value(QStringLiteral("isReusable"))
			    .toBool(false))
			continue;
		const QString streamKey = stream.value(QStringLiteral("cdn"))
					  .toObject()
					  .value(QStringLiteral("ingestionInfo"))
					  .toObject()
					  .value(QStringLiteral("streamName"))
					  .toString()
					  .trimmed();
		if (streamKey.isEmpty() || (!cleanTargetKey.isEmpty() && streamKey != cleanTargetKey))
			continue;

		const qint64 candidateTimeMs = youtubeCompletedBroadcastTimeMs(broadcast);
		const QString candidateId = broadcast.value(QStringLiteral("id")).toString().trimmed();
		if (candidateId.isEmpty())
			continue;
		if (selected.isEmpty() || candidateTimeMs > selectedTimeMs ||
		    (candidateTimeMs == selectedTimeMs && candidateId > selectedId)) {
			selected = broadcast;
			selectedTimeMs = candidateTimeMs;
			selectedId = candidateId;
		}
	}
	return selected;
}

QJsonObject youtubeReusedBroadcastInsertBody(const QJsonObject &completedBroadcast,
					     const QString &scheduledStartTimeUtc)
{
	QString title = completedBroadcast.value(QStringLiteral("snippet"))
				.toObject()
				.value(QStringLiteral("title"))
				.toString()
				.trimmed();
	if (title.isEmpty())
		title = QStringLiteral("Live stream");
	if (title.size() > 100)
		title = title.left(100).trimmed();
	// Reuse without an explicit visibility choice must never publish an event.
	auto body = youtubeBroadcastInsertBody(completedBroadcast, title, scheduledStartTimeUtc);
	QJsonObject status = body.value(QStringLiteral("status")).toObject();
	status.insert(QStringLiteral("privacyStatus"), QStringLiteral("private"));
	body.insert(QStringLiteral("status"), status);
	return body;
}

QJsonObject youtubeBroadcastTemplateInsertBody(const QJsonObject &completedBroadcast,
					       const QString &scheduledStartTimeUtc)
{
	QJsonObject body = youtubeReusedBroadcastInsertBody(completedBroadcast, scheduledStartTimeUtc);
	const QJsonObject previous = completedBroadcast.value(QStringLiteral("contentDetails")).toObject();
	QJsonObject details = body.value(QStringLiteral("contentDetails")).toObject();
	for (const QString &flag : {QStringLiteral("enableAutoStart"), QStringLiteral("enableAutoStop")})
		details.insert(flag, previous.value(flag).toBool());
	body.insert(QStringLiteral("contentDetails"), details);
	return body;
}

QJsonObject youtubeReservationBeforeBinding(QJsonObject body)
{
	auto details = body.value(QStringLiteral("contentDetails")).toObject();
	// Use the final user choice, not the previous broadcast or the temporary binding state.
	const bool manual = !details.value(QStringLiteral("enableAutoStart")).toBool();
	details.insert(QStringLiteral("enableAutoStart"), false);
	QJsonObject monitor{{QStringLiteral("enableMonitorStream"), manual}};
	if (manual)
		monitor.insert(QStringLiteral("broadcastStreamDelayMs"), 0);
	details.insert(QStringLiteral("monitorStream"), monitor);
	body.insert(QStringLiteral("contentDetails"), details);
	return body;
}

} // namespace dsk
