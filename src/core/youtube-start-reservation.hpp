#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QLockFile>
#include <QString>
#include <QSet>
#include <optional>

#include <memory>

namespace dsk {

QString youtubeReservationDirectory();
QByteArray youtubeStreamIdHash(const QString &id);
bool validYouTubeBroadcastId(const QString &id);
bool validYouTubePrivacy(const QString &privacy);

// A target can be edited, closed or restarted between insert and RTMP preflight.
// This record is independent of the per-stream duplicate/recovery journal. It contains
// no credentials, titles, or ingest keys. The owner holds the lock while making a decision.
class YouTubeStartReservation {
public:
	bool open(const QString &directory, const QString &targetId);
	bool busy() const;
	static QString recordName(const QString &targetId);
	bool anotherTargetPending(const QByteArray &operation, const std::optional<QSet<QString>> &registered) const;
	bool exists() const { return !record_.isEmpty(); }
	bool selectionRequired() const { return record_.value(QStringLiteral("select")).toBool(); }
	bool pending() const { return exists() && !selectionRequired() && broadcastId().isEmpty(); }
	bool requireSelection();
	QByteArray operationId() const;
	QString broadcastId() const;
	QByteArray streamHash() const;
	bool matchesStream(const QString &streamId) const;
	bool matchesPrivacy(const QString &privacy) const;
	bool matches(const QJsonObject &broadcast) const;

	bool begin(const QByteArray &operation, const QString &streamId, const QString &privacy, bool allowAutoStart = false);
	bool confirm(const QByteArray &operation, const QString &broadcastId);
	bool discardReviewed(const QByteArray &operation, bool requireSelection = false);
	bool rollback();
	bool consume(const QString &broadcastId, bool selectionConfirmed = false);

private:
	bool write(const QJsonObject &record);
	std::unique_ptr<QLockFile> lock_;
	QString path_;
	QJsonObject record_;
	QJsonObject previous_;
};

} // namespace dsk
