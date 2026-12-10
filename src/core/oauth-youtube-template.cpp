
#include "core/oauth-connector.hpp"
#include "core/secret-store.hpp"
#include "core/youtube-archive-rotation.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>

namespace dsk {
namespace {

constexpr int TemplateRequestTimeoutMs = 20 * 1000;
constexpr int MaxCompletedPages = 10;
constexpr int MaxReservationPages = 10;
constexpr int MaxReservationRecordBytes = 144;

QJsonObject youtubeResponse(const HttpResponse &response)
{
	return response.isSuccess() ? QJsonDocument::fromJson(response.body).object() : QJsonObject();
}

QJsonObject contentDetails(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("contentDetails")).toObject();
}

QString privacyStatus(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString();
}

QJsonObject snippet(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("snippet")).toObject();
}

QByteArray reservationTitleHash(const QJsonObject &broadcast)
{
	return QCryptographicHash::hash(snippet(broadcast).value(QStringLiteral("title")).toString().toUtf8(),
					QCryptographicHash::Sha256).toHex();
}

QDateTime scheduledStart(const QJsonObject &broadcast)
{
	return QDateTime::fromString(snippet(broadcast).value(QStringLiteral("scheduledStartTime")).toString(), Qt::ISODate);
}

YouTubeTemplateOutcome insertFailure(const HttpResponse &response)
{
	if (!response.transportError.isEmpty() || response.statusCode < 400 ||
	    response.statusCode >= 500 || response.statusCode == 408)
		return YouTubeTemplateOutcome::CreateUnconfirmed;

	const auto error = QJsonDocument::fromJson(response.body).object().value(QStringLiteral("error")).toObject();
	const auto errors = error.value(QStringLiteral("errors")).toArray();
	const auto reason = errors.isEmpty() ? QString() : errors.first().toObject().value(QStringLiteral("reason")).toString();
	if (response.statusCode == 409)
		return YouTubeTemplateOutcome::CreateUnconfirmed;
	if (response.statusCode == 401 || reason == QStringLiteral("authError"))
		return YouTubeTemplateOutcome::LoginRequired;
	if (reason == QStringLiteral("invalidScheduledStartTime"))
		return YouTubeTemplateOutcome::InvalidSchedule;
	if (reason == QStringLiteral("userBroadcastsExceedLimit"))
		return YouTubeTemplateOutcome::ReservationLimit;
	if (response.statusCode == 429 || reason == QStringLiteral("quotaExceeded") ||
	    reason == QStringLiteral("rateLimitExceeded") || reason == QStringLiteral("userRequestsExceedRateLimit") ||
	    reason == QStringLiteral("userRateLimitExceeded") || reason == QStringLiteral("dailyLimitExceeded"))
		return YouTubeTemplateOutcome::RateLimited;
	if (response.statusCode == 403)
		return YouTubeTemplateOutcome::PermissionDenied;
	return YouTubeTemplateOutcome::CreateFailed;
}

bool validBroadcastId(const QString &id)
{
	static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z0-9_-]{11}\\z"));
	return pattern.match(id).hasMatch();
}

} // namespace

bool OAuthConnector::prepareYouTubeTemplate(const OutputTarget &target, YouTubeReservationReview review)
{
	if (running_ || target.authMode != TargetAuthMode::YouTubeOAuth ||
	    target.platformId != QStringLiteral("youtube") || target.encoderGroup == EncoderGroup::DskVertical)
		return false;

	QString key = target.streamKey.trimmed();
	if (key.isEmpty() && SecretStore::isOwnedCredentialRef(target.authCredentialRef))
		SecretStore().readSecret(target.authCredentialRef, &key);
	if (key.trimmed().isEmpty()) {
		emit youtubeTemplateFinished(YouTubeTemplateOutcome::StreamUnavailable, {});
		return false;
	}

	authMode_ = TargetAuthMode::YouTubeOAuth;
	youtubeTemplate_.emplace();
	youtubeTemplate_->streamKey = key.trimmed();
	youtubeTemplate_->review = review;
	return requestSavedYouTubeToken(target, [this](const QString &accessToken, bool loginRequired) {
		if (accessToken.isEmpty()) {
			finishYouTubeTemplate(loginRequired ? YouTubeTemplateOutcome::LoginRequired : YouTubeTemplateOutcome::LookupFailed);
			return;
		}
		youtubeTemplate_->accessToken = accessToken;
		fetchYouTubeStreams(accessToken);
	});
}

bool OAuthConnector::isPreparingYouTubeTemplate() const
{
	return youtubeTemplate_ && !youtubeTemplate_->creating;
}

bool OAuthConnector::isCreatingYouTubeTemplate() const
{
	return youtubeTemplate_ && youtubeTemplate_->creating;
}

void OAuthConnector::cancelYouTubeTemplate()
{
	if (isPreparingYouTubeTemplate())
		reset();
}

void OAuthConnector::finishYouTubeStreamLookup(const QString &warning)
{
	if (!youtubeTemplate_) {
		completeYouTubeLogin(warning);
		return;
	}

	const auto stream = std::find_if(youtubeStreams_.cbegin(), youtubeStreams_.cend(),
					 [this](const YouTubeStreamOption &option) {
						 return option.streamKey == youtubeTemplate_->streamKey;
					 });
	if (stream == youtubeStreams_.cend() || stream->id.isEmpty()) {
		finishYouTubeTemplate(warning.isEmpty() ? YouTubeTemplateOutcome::StreamUnavailable : YouTubeTemplateOutcome::LookupFailed);
		return;
	}

	youtubeTemplate_->streamId = stream->id;
	youtubeTemplate_->streamLabel = youtubeStreamOptionLabel(*stream);
	youtubeStreams_.clear();
	if (!lockYouTubeReservation())
		return;
	if (youtubeTemplate_->pendingSchedule.isValid()) {
		if (youtubeTemplate_->review != reservationReview_ || youtubeTemplate_->reservationPath != reservationReviewPath_ ||
		    youtubeTemplate_->pendingRecord != reservationReviewRecord_)
			youtubeTemplate_->review = YouTubeReservationReview::Unreviewed;
		if (youtubeTemplate_->pendingId.isEmpty())
			checkUpcomingYouTubeReservations(true);
		else
			findKnownYouTubeReservation();
		return;
	}
	if (youtubeTemplate_->review != YouTubeReservationReview::Unreviewed) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingCleared);
		return;
	}
	listCompletedYouTubeTemplates();
}

HttpRequest OAuthConnector::youtubeTemplateRequest(const QString &resource, const QUrlQuery &query,
						   const QByteArray &method) const
{
	HttpRequest request;
	request.url = QUrl(QStringLiteral("https://www.googleapis.com/youtube/v3/") + resource);
	request.url.setQuery(query);
	request.method = method;
	request.timeoutMs = TemplateRequestTimeoutMs;
	request.headers.push_back({QByteArrayLiteral("Authorization"),
				   QByteArrayLiteral("Bearer ") + youtubeTemplate_->accessToken.toUtf8()});
	if (method == QByteArrayLiteral("POST") || method == QByteArrayLiteral("PUT"))
		request.headers.push_back({QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")});
	return request;
}

void OAuthConnector::listCompletedYouTubeTemplates(const QString &pageToken)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,snippet,status,contentDetails"));
	query.addQueryItem(QStringLiteral("broadcastStatus"), QStringLiteral("completed"));
	query.addQueryItem(QStringLiteral("broadcastType"), QStringLiteral("event"));
	query.addQueryItem(QStringLiteral("maxResults"), QStringLiteral("50"));
	if (!pageToken.isEmpty())
		query.addQueryItem(QStringLiteral("pageToken"), pageToken);

	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query), [this](HttpResponse response) {
		const auto page = youtubeResponse(response);
		const auto items = page.value(QStringLiteral("items"));
		if (!items.isArray()) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::LookupFailed);
			return;
		}
		for (const auto &item : items.toArray())
			youtubeTemplate_->completed.append(item);

		const QString next = page.value(QStringLiteral("nextPageToken")).toString();
		if (!next.isEmpty() && ++youtubeTemplate_->pageCount < MaxCompletedPages) {
			listCompletedYouTubeTemplates(next);
			return;
		}

		const QJsonObject reusableStream{
			{QStringLiteral("contentDetails"), QJsonObject{{QStringLiteral("isReusable"), true}}},
			{QStringLiteral("cdn"), QJsonObject{
				{QStringLiteral("ingestionInfo"), QJsonObject{{QStringLiteral("streamName"), youtubeTemplate_->streamKey}}}}},
		};
		youtubeTemplate_->source = youtubeMostRecentReusableCompletedBroadcast(
			youtubeTemplate_->completed, {{youtubeTemplate_->streamId, reusableStream}}, youtubeTemplate_->streamKey);
		youtubeTemplate_->completed = {};
		youtubeTemplate_->streamKey.clear();
		if (youtubeTemplate_->source.isEmpty()) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::NoSource);
			return;
		}

		const QJsonObject body = youtubeBroadcastTemplateInsertBody(youtubeTemplate_->source, {});
		const QJsonObject details = contentDetails(body);
		emit youtubeTemplateReady({body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")).toString(),
					   youtubeTemplate_->streamLabel,
					   privacyStatus(body),
					   details.value(QStringLiteral("enableAutoStart")).toBool(),
					   details.value(QStringLiteral("enableAutoStop")).toBool()});
	});
}

void OAuthConnector::createYouTubeTemplate(const QDateTime &scheduledStart)
{
	if (!isPreparingYouTubeTemplate() || youtubeTemplate_->source.isEmpty())
		return;
	if (!scheduledStart.isValid() || scheduledStart <= QDateTime::currentDateTimeUtc()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::CreateFailed);
		return;
	}
	youtubeTemplate_->creating = true;
	youtubeTemplate_->body = youtubeBroadcastTemplateInsertBody(youtubeTemplate_->source, scheduledStart.toUTC().toString(Qt::ISODate));
	checkUpcomingYouTubeReservations(false);
}

bool OAuthConnector::lockYouTubeReservation()
{
	if (youtubeReservationDirectory_.isEmpty() || !QDir().mkpath(youtubeReservationDirectory_)) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
		return false;
	}
	const auto key = QCryptographicHash::hash(youtubeTemplate_->streamId.toUtf8(), QCryptographicHash::Sha256).toHex();
	youtubeTemplate_->reservationPath = QDir(youtubeReservationDirectory_).filePath(
		QStringLiteral("pending-v1-%1").arg(QString::fromLatin1(key)));
	auto lock = std::make_unique<QLockFile>(youtubeTemplate_->reservationPath + QStringLiteral(".lock"));
	lock->setStaleLockTime(0);
	if (!lock->tryLock()) {
		finishYouTubeTemplate(lock->error() == QLockFile::LockFailedError ? YouTubeTemplateOutcome::ReservationBusy
										: YouTubeTemplateOutcome::StorageUnavailable);
		return false;
	}
	youtubeTemplate_->reservationLock = std::move(lock);

	QFile pending(youtubeTemplate_->reservationPath);
	if (!pending.exists())
		return true;
	if (pending.open(QIODevice::ReadOnly) && pending.size() <= MaxReservationRecordBytes) {
		youtubeTemplate_->pendingRecord = pending.readAll();
		const auto parts = youtubeTemplate_->pendingRecord.split('\n');
		if (parts.size() == 2 || parts.size() == 4) {
			youtubeTemplate_->pendingSchedule = QDateTime::fromString(QString::fromUtf8(parts.first()), Qt::ISODate);
			youtubeTemplate_->pendingTitleHash = parts.at(1);
			if (parts.size() == 4) {
				youtubeTemplate_->pendingOperationId = parts.at(2);
				youtubeTemplate_->pendingId = QString::fromLatin1(parts.at(3));
			}
			if (youtubeTemplate_->pendingSchedule.isValid() && youtubeTemplate_->pendingTitleHash.size() == 64 &&
			    (parts.size() == 2 || !QUuid::fromString(QString::fromLatin1(youtubeTemplate_->pendingOperationId)).isNull()) &&
			    (youtubeTemplate_->pendingId.isEmpty() || validBroadcastId(youtubeTemplate_->pendingId)))
				return true;
		}
	}
	finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
	return false;
}

bool OAuthConnector::writeYouTubeReservation(const QString &id)
{
	if (youtubeTemplate_->pendingOperationId.isEmpty())
		youtubeTemplate_->pendingOperationId = QUuid::createUuid().toString(QUuid::WithoutBraces).toLatin1();
	const QByteArray record = youtubeTemplate_->pendingSchedule.toUTC().toString(Qt::ISODate).toUtf8() + '\n' +
		youtubeTemplate_->pendingTitleHash + '\n' + youtubeTemplate_->pendingOperationId + '\n' + id.toLatin1();
	QSaveFile pending(youtubeTemplate_->reservationPath);
	if (!pending.open(QIODevice::WriteOnly) || pending.write(record) != record.size() || !pending.commit())
		return false;
	youtubeTemplate_->pendingRecord = record;
	youtubeTemplate_->pendingId = id;
	return true;
}

void OAuthConnector::findKnownYouTubeReservation()
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id"));
	query.addQueryItem(QStringLiteral("id"), youtubeTemplate_->pendingId);
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query), [this](HttpResponse response) {
		const auto items = youtubeResponse(response).value(QStringLiteral("items"));
		if (!items.isArray()) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::ReservationCheckFailed);
			return;
		}
		if (items.toArray().isEmpty()) {
			finishYouTubeReservationSearch();
			return;
		}
		if (items.toArray().size() != 1 || items.toArray().first().toObject().value(QStringLiteral("id")).toString() !=
		    youtubeTemplate_->pendingId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::ReservationCheckFailed);
			return;
		}
		youtubeTemplate_->broadcastId = youtubeTemplate_->pendingId;
		finishYouTubeTemplate(YouTubeTemplateOutcome::RecoveredReservation);
	});
}

void OAuthConnector::finishYouTubeReservationSearch()
{
	const auto &candidates = youtubeTemplate_->boundCandidates.isEmpty() ? youtubeTemplate_->unboundCandidates
									    : youtubeTemplate_->boundCandidates;
	if (candidates.size() > 1 && youtubeTemplate_->review != YouTubeReservationReview::Ambiguous) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingAmbiguous);
		return;
	}
	if (candidates.size() == 1) {
		const auto id = candidates.first();
		if (!writeYouTubeReservation(id)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
			return;
		}
		youtubeTemplate_->broadcastId = id;
		finishYouTubeTemplate(YouTubeTemplateOutcome::RecoveredReservation);
		return;
	}
	if (candidates.isEmpty() && youtubeTemplate_->review != YouTubeReservationReview::Missing) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingNotFound);
		return;
	}
	finishYouTubeTemplate(QFile::remove(youtubeTemplate_->reservationPath) ? YouTubeTemplateOutcome::PendingCleared
									     : YouTubeTemplateOutcome::StorageUnavailable);
}

void OAuthConnector::acknowledgeYouTubeReservation(const QString &id, bool notify)
{
	if (running_ || !validBroadcastId(id) || id != reservationReviewId_ || reservationReviewPath_.isEmpty())
		return;
	QLockFile lock(reservationReviewPath_ + QStringLiteral(".lock"));
	lock.setStaleLockTime(0);
	if (!lock.tryLock()) {
		emit youtubeTemplateFinished(lock.error() == QLockFile::LockFailedError ? YouTubeTemplateOutcome::ReservationBusy
										  : YouTubeTemplateOutcome::StorageUnavailable, {});
		return;
	}
	QFile pending(reservationReviewPath_);
	if (pending.exists()) {
		if (!pending.open(QIODevice::ReadOnly) || pending.size() > MaxReservationRecordBytes || pending.readAll() != reservationReviewRecord_) {
			emit youtubeTemplateFinished(YouTubeTemplateOutcome::ReservationCheckFailed, {});
			return;
		}
		pending.close();
		if (!pending.remove()) {
			emit youtubeTemplateFinished(YouTubeTemplateOutcome::StorageUnavailable, {});
			return;
		}
	}
	reservationReviewPath_.clear();
	reservationReviewRecord_.clear();
	reservationReviewId_.clear();
	reservationReview_ = YouTubeReservationReview::Unreviewed;
	if (notify)
		emit youtubeTemplateFinished(YouTubeTemplateOutcome::PendingCleared, {});
}

void OAuthConnector::checkUpcomingYouTubeReservations(bool recovering, const QString &pageToken, int page)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,snippet,contentDetails"));
	query.addQueryItem(QStringLiteral("broadcastStatus"), QStringLiteral("upcoming"));
	query.addQueryItem(QStringLiteral("maxResults"), QStringLiteral("50"));
	if (!pageToken.isEmpty())
		query.addQueryItem(QStringLiteral("pageToken"), pageToken);

	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query),
			   [this, recovering, page](HttpResponse response) {
		const auto result = youtubeResponse(response);
		const auto items = result.value(QStringLiteral("items"));
		const bool afterBind = !youtubeTemplate_->broadcastId.isEmpty();
		const auto unavailable = afterBind ? YouTubeTemplateOutcome::AutoStartUnconfirmed
						   : YouTubeTemplateOutcome::ReservationCheckFailed;
		if (!items.isArray()) {
			finishYouTubeTemplate(unavailable);
			return;
		}

		const auto slot = recovering ? youtubeTemplate_->pendingSchedule : scheduledStart(youtubeTemplate_->body);
		const auto title = snippet(youtubeTemplate_->body).value(QStringLiteral("title"));
		const bool autoStart = contentDetails(youtubeTemplate_->body).value(QStringLiteral("enableAutoStart")).toBool();
		for (const auto &value : items.toArray()) {
			const auto reservation = value.toObject();
			const auto id = reservation.value(QStringLiteral("id")).toString();
			if (!validBroadcastId(id) || id == youtubeTemplate_->broadcastId)
				continue;
			const auto details = contentDetails(reservation);
			const auto stream = details.value(QStringLiteral("boundStreamId")).toString();
			const bool sameKey = stream == youtubeTemplate_->streamId;
			const bool sameTitle = snippet(reservation).value(QStringLiteral("title")) == title;
			if (recovering) {
				if (scheduledStart(reservation) != slot)
					continue;
				if (sameKey && !youtubeTemplate_->boundCandidates.contains(id))
					youtubeTemplate_->boundCandidates.append(id);
				else if (stream.isEmpty() && reservationTitleHash(reservation) == youtubeTemplate_->pendingTitleHash &&
					 !youtubeTemplate_->unboundCandidates.contains(id))
					youtubeTemplate_->unboundCandidates.append(id);
				continue;
			}
			if (!afterBind && scheduledStart(reservation) == slot && (sameKey || (stream.isEmpty() && sameTitle))) {
				youtubeTemplate_->broadcastId = id;
				finishYouTubeTemplate(YouTubeTemplateOutcome::ExistingReservation);
				return;
			}
			if (sameKey && autoStart && details.value(QStringLiteral("enableAutoStart")).toBool()) {
				if (!afterBind)
					youtubeTemplate_->broadcastId = id;
				finishYouTubeTemplate(afterBind ? unavailable : YouTubeTemplateOutcome::KeyConflict);
				return;
			}
		}

		const auto next = result.value(QStringLiteral("nextPageToken")).toString();
		if (!next.isEmpty()) {
			if (page < MaxReservationPages)
				checkUpcomingYouTubeReservations(recovering, next, page + 1);
			else
				finishYouTubeTemplate(unavailable);
			return;
		}
		if (recovering) {
			finishYouTubeReservationSearch();
			return;
		}

		checkYouTubeTemplateStreamIdle([this, afterBind](bool idle) {
			if (!idle) {
				finishYouTubeTemplate(afterBind ? YouTubeTemplateOutcome::AutoStartUnconfirmed
							       : YouTubeTemplateOutcome::StreamUnavailable);
				return;
			}
			if (afterBind) {
				enableYouTubeTemplateAutoStart();
				return;
			}
			QJsonObject body = youtubeTemplate_->body;
			auto details = contentDetails(body);
			// Bind while Auto-start is off. YouTube refuses to enable it once ingest is active.
			details.insert(QStringLiteral("enableAutoStart"), false);
			body.insert(QStringLiteral("contentDetails"), details);
			insertYouTubeTemplate(body);
		});
	});
}

void OAuthConnector::checkYouTubeTemplateStreamIdle(std::function<void(bool)> completion)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,status"));
	query.addQueryItem(QStringLiteral("id"), youtubeTemplate_->streamId);
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveStreams"), query),
		    [this, completion = std::move(completion)](HttpResponse response) {
		const auto items = youtubeResponse(response).value(QStringLiteral("items")).toArray();
		const auto stream = !items.isEmpty() ? items.first().toObject() : QJsonObject();
		const auto state = stream.value(QStringLiteral("status")).toObject().value(QStringLiteral("streamStatus")).toString();
		completion(items.size() == 1 && stream.value(QStringLiteral("id")).toString() == youtubeTemplate_->streamId &&
			   (state == QStringLiteral("ready") || state == QStringLiteral("inactive")));
	});
}

void OAuthConnector::insertYouTubeTemplate(QJsonObject body)
{
	const auto schedule = scheduledStart(body);
	if (schedule <= QDateTime::currentDateTimeUtc()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::InvalidSchedule);
		return;
	}
	youtubeTemplate_->pendingSchedule = schedule;
	youtubeTemplate_->pendingTitleHash = reservationTitleHash(body);
	if (!writeYouTubeReservation()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
		return;
	}

	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("snippet,status,contentDetails"));
	HttpRequest request = youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query, QByteArrayLiteral("POST"));
	request.body = QJsonDocument(body).toJson(QJsonDocument::Compact);
	sendYouTubeRequest_(std::move(request), [this](HttpResponse response) {
		const auto created = youtubeResponse(response);
		const auto id = created.value(QStringLiteral("id")).toString();
		if (!validBroadcastId(id)) {
			const auto outcome = insertFailure(response);
			if (outcome != YouTubeTemplateOutcome::CreateUnconfirmed && !QFile::remove(youtubeTemplate_->reservationPath)) {
				finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
				return;
			}
			finishYouTubeTemplate(outcome);
			return;
		}
		youtubeTemplate_->broadcastId = id;
		if (!writeYouTubeReservation(id)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		if (privacyStatus(created) != privacyStatus(youtubeTemplate_->body) ||
		    !contentDetails(created).value(QStringLiteral("enableAutoStart")).isBool() ||
		    contentDetails(created).value(QStringLiteral("enableAutoStart")).toBool()) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		bindYouTubeTemplate();
	});
}

void OAuthConnector::bindYouTubeTemplate()
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,status,contentDetails"));
	query.addQueryItem(QStringLiteral("id"), youtubeTemplate_->broadcastId);
	query.addQueryItem(QStringLiteral("streamId"), youtubeTemplate_->streamId);
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts/bind"), query, QByteArrayLiteral("POST")),
		    [this](HttpResponse response) {
		const auto bound = youtubeResponse(response);
		if (bound.value(QStringLiteral("id")).toString() != youtubeTemplate_->broadcastId ||
		    privacyStatus(bound) != privacyStatus(youtubeTemplate_->body) ||
		    contentDetails(bound).value(QStringLiteral("boundStreamId")).toString() != youtubeTemplate_->streamId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		if (contentDetails(youtubeTemplate_->body).value(QStringLiteral("enableAutoStart")).toBool())
			checkUpcomingYouTubeReservations(false);
		else
			finishYouTubeTemplate(YouTubeTemplateOutcome::Created);
	});
}

void OAuthConnector::enableYouTubeTemplateAutoStart()
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("contentDetails"));
	HttpRequest request = youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query, QByteArrayLiteral("PUT"));
	request.body = QJsonDocument(QJsonObject{
		{QStringLiteral("id"), youtubeTemplate_->broadcastId},
		{QStringLiteral("contentDetails"), QJsonObject{
			{QStringLiteral("enableAutoStart"), true},
			{QStringLiteral("monitorStream"), QJsonObject{{QStringLiteral("enableMonitorStream"), false}}},
		}},
	}).toJson(QJsonDocument::Compact);
	sendYouTubeRequest_(std::move(request), [this](HttpResponse response) {
		const auto updated = youtubeResponse(response);
		const bool confirmed = updated.value(QStringLiteral("id")).toString() == youtubeTemplate_->broadcastId &&
			contentDetails(updated).value(QStringLiteral("enableAutoStart")).toBool();
		finishYouTubeTemplate(confirmed ? YouTubeTemplateOutcome::Created : YouTubeTemplateOutcome::AutoStartUnconfirmed);
	});
}

void OAuthConnector::finishYouTubeTemplate(YouTubeTemplateOutcome outcome)
{
	const QString id = youtubeTemplate_ ? youtubeTemplate_->broadcastId : QString();
	if (youtubeTemplate_ && (outcome == YouTubeTemplateOutcome::Created ||
				 outcome == YouTubeTemplateOutcome::PendingNotFound ||
				 outcome == YouTubeTemplateOutcome::PendingAmbiguous ||
				 outcome == YouTubeTemplateOutcome::RecoveredReservation)) {
		reservationReviewPath_ = youtubeTemplate_->reservationPath;
		reservationReviewRecord_ = youtubeTemplate_->pendingRecord;
		reservationReviewId_ = id;
		reservationReview_ = YouTubeReservationReview::Unreviewed;
		if (outcome == YouTubeTemplateOutcome::PendingNotFound)
			reservationReview_ = YouTubeReservationReview::Missing;
		else if (outcome == YouTubeTemplateOutcome::PendingAmbiguous)
			reservationReview_ = YouTubeReservationReview::Ambiguous;
	} else {
		reservationReviewPath_.clear();
		reservationReviewRecord_.clear();
		reservationReviewId_.clear();
		reservationReview_ = YouTubeReservationReview::Unreviewed;
	}
	reset();
	emit youtubeTemplateFinished(outcome, id);
}

} // namespace dsk
