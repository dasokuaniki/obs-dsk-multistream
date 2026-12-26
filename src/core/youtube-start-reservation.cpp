#include "core/youtube-start-reservation.hpp"

#ifndef DSK_DIAGNOSTICS_QT_FALLBACK
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/bmem.h>
#endif

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

namespace dsk {

// The journal is shared by OBS profiles. The editor only sees destinations
// from its own profile, so absence elsewhere is not evidence of deletion.
static QString reservationProfile()
{
#ifdef DSK_DIAGNOSTICS_QT_FALLBACK
	return QStringLiteral("fixture");
#else
	char *path = obs_frontend_get_current_profile_path();
	if (!path)
		return {};
	const QString profile = QDir::cleanPath(QString::fromUtf8(path));
	bfree(path);
	return QString::fromLatin1(QCryptographicHash::hash(profile.toUtf8(), QCryptographicHash::Sha256).toHex());
#endif
}

QString youtubeReservationDirectory()
{
#ifndef DSK_DIAGNOSTICS_QT_FALLBACK
	char *path = obs_module_config_path("youtube-reservations");
	if (path) {
		const auto directory = QString::fromUtf8(path);
		bfree(path);
		return directory;
	}
#endif
	return {};
}

QByteArray youtubeStreamIdHash(const QString &id)
{
	if (id.isEmpty())
		return {};
	return QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
}

bool validYouTubeBroadcastId(const QString &id)
{
	static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9_-]{11}\\z"));
	return pattern.match(id).hasMatch();
}

bool validYouTubePrivacy(const QString &privacy)
{
	return privacy == QStringLiteral("private") || privacy == QStringLiteral("unlisted") || privacy == QStringLiteral("public");
}

QString YouTubeStartReservation::recordName(const QString &targetId)
{
	const auto hash = QCryptographicHash::hash(targetId.toUtf8(), QCryptographicHash::Sha256).toHex();
	return QStringLiteral("start-v1-%1").arg(QString::fromLatin1(hash));
}

static QJsonObject readStartRecord(QFile &file)
{
	constexpr qint64 maxBytes = 1024;
	if (!file.open(QIODevice::ReadOnly))
		return {};
	const auto bytes = file.read(maxBytes + 1);
	if (file.error() != QFileDevice::NoError || bytes.size() > maxBytes || bytes.size() != file.size())
		return {};
	const auto record = QJsonDocument::fromJson(bytes).object();
	if (record.contains(QStringLiteral("select")))
		return record.size() == 1 && record.value(QStringLiteral("select")).toBool() ? record : QJsonObject{};
	const auto expected = record.value(QStringLiteral("stream")).toString().toLatin1();
	const auto id = record.value(QStringLiteral("id"));
	const auto automatic = record.value(QStringLiteral("allowAutoStart"));
	if ((!automatic.isUndefined() && !automatic.isBool()) || expected.size() != 64 ||
	    QByteArray::fromHex(expected).toHex() != expected ||
	    !validYouTubePrivacy(record.value(QStringLiteral("privacy")).toString()) ||
	    QUuid::fromString(record.value(QStringLiteral("operation")).toString()).isNull() ||
	    !id.isString() || (!id.toString().isEmpty() && !validYouTubeBroadcastId(id.toString())))
		return {};
	return record;
}

bool YouTubeStartReservation::open(const QString &directory, const QString &targetId)
{
	if (lock_ || targetId.isEmpty() || directory.isEmpty() || !QDir().mkpath(directory))
		return false;
	path_ = QDir(directory).filePath(recordName(targetId));
	lock_ = std::make_unique<QLockFile>(path_ + QStringLiteral(".lock"));
	lock_->setStaleLockTime(0);
	if (!lock_->tryLock())
		return false;
	QFile file(path_);
	if (!file.exists())
		return true;
	record_ = readStartRecord(file);
	return !record_.isEmpty();
}

bool YouTubeStartReservation::anotherTargetPending(const QByteArray &operation,
						   const std::optional<QSet<QString>> &registered) const
{
	if (operation.isEmpty() || operationId() == operation)
		return false;
	// The per-stream lock protects this operation. Start files are replaced
	// atomically. Never take another target's lock or modify its start decision.
	const QDir directory = QFileInfo(path_).dir();
	const auto prefix = QStringLiteral("start-v1-");
	const auto names = directory.entryList({prefix + QLatin1Char('*')}, QDir::Files | QDir::NoSymLinks);
	for (const auto &name : names) {
		// A cancelled draft or removed destination cannot perform an owner
		// review. Without a registry, conservatively protect every start file.
		if (name.size() != prefix.size() + 64)
			continue;
		QFile file(directory.filePath(name));
		if (file.fileName() == path_)
			continue;
		const auto record = readStartRecord(file);
		if (record.isEmpty())
			return true; // Cannot rule out a pending owner. Preserve the journal.
		if (record.value(QStringLiteral("operation")).toString().toLatin1() == operation &&
		    record.value(QStringLiteral("id")).toString().isEmpty()) {
			const auto ownerProfile = record.value(QStringLiteral("profile")).toString();
			if (registered && !registered->contains(name) && !ownerProfile.isEmpty() &&
			    ownerProfile == reservationProfile())
				continue;
			return true;
		}
	}
	return false;
}

bool YouTubeStartReservation::busy() const
{
	return lock_ && lock_->error() == QLockFile::LockFailedError;
}

QByteArray YouTubeStartReservation::operationId() const
{
	return record_.value(QStringLiteral("operation")).toString().toLatin1();
}

QByteArray YouTubeStartReservation::streamHash() const
{
	return record_.value(QStringLiteral("stream")).toString().toLatin1();
}

bool YouTubeStartReservation::matchesStream(const QString &streamId) const
{
	return !streamId.isEmpty() && youtubeStreamIdHash(streamId) == streamHash();
}

bool YouTubeStartReservation::requireSelection()
{
	// Deleting a stale ID would allow a lone, unrelated private event or the
	// completed-broadcast fallback. Keep this decision across restarts and Cancel.
	return selectionRequired() || (!pending() && write({{QStringLiteral("select"), true}}));
}

bool YouTubeStartReservation::matchesPrivacy(const QString &privacy) const
{
	return validYouTubePrivacy(privacy) && record_.value(QStringLiteral("privacy")) == privacy;
}

QString YouTubeStartReservation::broadcastId() const
{
	return record_.value(QStringLiteral("id")).toString();
}

bool YouTubeStartReservation::matches(const QJsonObject &broadcast) const
{
	const auto details = broadcast.value(QStringLiteral("contentDetails")).toObject();
	const auto binding = details.value(QStringLiteral("boundStreamId"));
	const auto automatic = details.value(QStringLiteral("enableAutoStart"));
	const auto privacy = broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus"));
	return !broadcastId().isEmpty() && broadcast.value(QStringLiteral("id")) == broadcastId() &&
	       matchesStream(binding.toString()) && matchesPrivacy(privacy.toString()) && automatic.isBool() &&
	       (!automatic.toBool() || record_.value(QStringLiteral("allowAutoStart")).toBool());
}

bool YouTubeStartReservation::write(const QJsonObject &record)
{
	if (!lock_ || !lock_->isLocked())
		return false;
	if (record.isEmpty()) {
		if (exists() && !QFile::remove(path_))
			return false;
	} else {
		const auto bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
		QSaveFile file(path_);
		if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
			return false;
	}
	record_ = record;
	return true;
}

bool YouTubeStartReservation::begin(const QByteArray &operation, const QString &streamId, const QString &privacy,
				    bool allowAutoStart)
{
	const auto uuid = QString::fromLatin1(operation);
	if (pending() || QUuid::fromString(uuid).isNull() || streamId.isEmpty() || !validYouTubePrivacy(privacy))
		return false;
	previous_ = record_;
	return write({{QStringLiteral("operation"), uuid},
		      {QStringLiteral("profile"), reservationProfile()},
		      {QStringLiteral("stream"), QString::fromLatin1(youtubeStreamIdHash(streamId))},
		      {QStringLiteral("privacy"), privacy}, {QStringLiteral("allowAutoStart"), allowAutoStart},
		      {QStringLiteral("id"), QStringLiteral("")}});
}

bool YouTubeStartReservation::confirm(const QByteArray &operation, const QString &id)
{
	if (!validYouTubeBroadcastId(id) || record_.value(QStringLiteral("operation")) != QString::fromLatin1(operation))
		return false;
	if (!pending())
		return broadcastId() == id;
	auto confirmed = record_;
	confirmed.insert(QStringLiteral("id"), id);
	return write(confirmed);
}

bool YouTubeStartReservation::discardReviewed(const QByteArray &operation, bool requireSelection)
{
	// A missing event can already have a confirmed ID. Never clear a different
	// reservation when a shared stream was reviewed from another destination.
	if (!exists() || operation.isEmpty() || operationId() != operation)
		return true;
	return requireSelection ? write({{QStringLiteral("select"), true}}) : write({});
}

bool YouTubeStartReservation::rollback()
{
	return pending() && write(previous_);
}

bool YouTubeStartReservation::consume(const QString &id, bool selectionConfirmed)
{
	return validYouTubeBroadcastId(id) && (selectionRequired() ? selectionConfirmed : broadcastId() == id) && write({});
}

} // namespace dsk
