
#include "core/oauth-connector.hpp"
#include "core/secret-store.hpp"
#include "core/youtube-archive-rotation.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>

namespace dsk {
namespace {

constexpr int TemplateRequestTimeoutMs = 20 * 1000;
constexpr int MaxCompletedPages = 10;
constexpr int MaxReservationPages = 10;
constexpr int MaxReservationRecordBytes = 256; // Schedule, hashes, operation, broadcast ID, privacy and Auto-start.

// A partial read of a current record can look like a complete legacy record.
QByteArray readPendingReservation(QFile &file)
{
	if (!file.open(QIODevice::ReadOnly))
		return {};
	const auto bytes = file.read(MaxReservationRecordBytes + 1);
	if (file.error() != QFileDevice::NoError || bytes.size() > MaxReservationRecordBytes || bytes.size() != file.size())
		return {};
	return bytes;
}

QJsonObject youtubeResponse(const HttpResponse &response)
{
	return response.isSuccess() ? QJsonDocument::fromJson(response.body).object() : QJsonObject();
}

QJsonObject contentDetails(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("contentDetails")).toObject();
}

bool autoStartConfirmedOff(const QJsonObject &broadcast)
{
	const auto setting = contentDetails(broadcast).value(QStringLiteral("enableAutoStart"));
	return setting.isBool() && !setting.toBool();
}

QString privacyStatus(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString();
}

std::optional<YouTubeTemplateOutcome> privacyFailure(const QJsonObject &broadcast, const QJsonObject &requested)
{
	const auto visibility = privacyStatus(broadcast);
	if (!validYouTubePrivacy(visibility))
		return YouTubeTemplateOutcome::PrivacyUnconfirmed;
	if (visibility != privacyStatus(requested))
		return YouTubeTemplateOutcome::PrivacyMismatch;
	return std::nullopt;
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

} // namespace

QDateTime youtubeReservationMinute(const QDateTime &time)
{
	if (!time.isValid())
		return {};
	// Preserve the selected UTC offset, including during a repeated local hour.
	return time.addMSecs(-1000 * time.time().second() - time.time().msec());
}

void OAuthConnector::setRegisteredReservationTargets(const QVector<OutputTarget> &targets)
{
	auto &records = registeredReservationRecords_.emplace();
	for (const auto &target : targets)
		records.insert(YouTubeStartReservation::recordName(target.id));
}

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
	youtubeTemplate_->targetName = target.name;
	youtubeTemplate_->targetId = target.id;
	youtubeTemplate_->validDestination = validateOutputTargetConfig(target, nullptr, false);
	youtubeTemplate_->validServers = !target.youtubeDualOutput ||
		(validYouTubeDualServer(target.serverUrl) && validYouTubeDualServer(target.youtubeVerticalServer));
	youtubeTemplate_->dualOutput = target.youtubeDualOutput;
	if (target.youtubeDualOutput) {
		auto &verticalKey = youtubeTemplate_->verticalStreamKey;
		verticalKey = target.youtubeVerticalKey.trimmed();
		if (verticalKey.isEmpty() && SecretStore::isOwnedCredentialRef(target.youtubeVerticalKeyRef))
			SecretStore().readSecret(target.youtubeVerticalKeyRef, &verticalKey);
		verticalKey = verticalKey.trimmed();
	}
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

	// Absence is meaningful only after a complete lookup, including every page.
	if (!warning.isEmpty()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::LookupFailed);
		return;
	}
	auto &start = youtubeTemplate_->startReservation;
	if (!start.open(youtubeReservationDirectory_, youtubeTemplate_->targetId)) {
		finishYouTubeTemplate(start.busy() ? YouTubeTemplateOutcome::ReservationBusy
						  : YouTubeTemplateOutcome::StorageUnavailable);
		return;
	}
	if (start.pending() && !youtubeTemplate_->listedStreamHashes.contains(start.streamHash())) {
		reviewMissingYouTubeStream();
		return;
	}
	const auto stream = std::find_if(youtubeStreams_.cbegin(), youtubeStreams_.cend(),
					 [this](const YouTubeStreamOption &option) {
						 return option.streamKey == youtubeTemplate_->streamKey;
					 });
	if (stream == youtubeStreams_.cend() || stream->id.isEmpty()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::StreamUnavailable);
		return;
	}

	youtubeTemplate_->streamId = stream->id;
	youtubeTemplate_->streamLabel = youtubeStreamOptionLabel(*stream);
	if (start.pending() && !start.matchesStream(stream->id)) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingOtherStream);
		return;
	}
	if (!lockYouTubeReservation(youtubeStreamIdHash(stream->id)))
		return;
	if (start.pending() && start.operationId() != youtubeTemplate_->pendingOperationId) {
		// Another destination can finish reviewing the same stream. Do not silently
		// unlock this one, or clear the other destination's newer journal.
		const auto operation = start.operationId();
		youtubeTemplate_->pendingRecord.prepend(QByteArrayLiteral("review-start:") + operation + ':');
		if (youtubeTemplate_->review != YouTubeReservationReview::Missing ||
		    reservationReview_ != YouTubeReservationReview::Missing ||
		    youtubeTemplate_->reservationPath != reservationReviewPath_ ||
		    youtubeTemplate_->pendingRecord != reservationReviewRecord_) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::PendingNotFound);
			return;
		}
		finishYouTubeTemplate(start.discardReviewed(operation) ? YouTubeTemplateOutcome::PendingCleared
								      : YouTubeTemplateOutcome::StorageUnavailable);
		return;
	}
	if (youtubeTemplate_->dualOutput) {
		const auto vertical = std::find_if(youtubeStreams_.cbegin(), youtubeStreams_.cend(),
						  [this](const YouTubeStreamOption &option) {
							  return option.streamKey == youtubeTemplate_->verticalStreamKey;
						  });
		if (vertical != youtubeStreams_.cend() && !vertical->id.isEmpty() && vertical->id != stream->id) {
			youtubeTemplate_->verticalStreamId = vertical->id;
			youtubeTemplate_->verticalStreamLabel = youtubeStreamOptionLabel(*vertical);
		} else if (!youtubeTemplate_->pendingSchedule.isValid()) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::VerticalStreamUnavailable);
			return;
		}
		youtubeTemplate_->verticalStreamKey.clear();
	}
	youtubeStreams_.clear();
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
	// Reading an existing reservation must remain possible with incomplete local settings.
	if (!youtubeTemplate_->validServers) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::InvalidServer);
		return;
	}
	if (!youtubeTemplate_->validDestination) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::InvalidDestination);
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
		if (youtubeTemplate_->source.isEmpty())
			youtubeTemplate_->source.insert(QStringLiteral("snippet"),
							QJsonObject{{QStringLiteral("title"), youtubeTemplate_->targetName}});

		const QJsonObject body = youtubeBroadcastTemplateInsertBody(youtubeTemplate_->source, {});
		const QJsonObject details = contentDetails(body);
		emit youtubeTemplateReady({body.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")).toString(),
					   youtubeTemplate_->streamLabel,
					   privacyStatus(body),
					   !youtubeTemplate_->dualOutput && details.value(QStringLiteral("enableAutoStart")).toBool(),
					   details.value(QStringLiteral("enableAutoStop")).toBool(),
					   youtubeTemplate_->verticalStreamLabel});
	});
}

void OAuthConnector::createYouTubeTemplate(const QDateTime &scheduledStart, const YouTubeReservationOptions &options)
{
	if (!isPreparingYouTubeTemplate() || youtubeTemplate_->source.isEmpty())
		return;
	const auto minute = youtubeReservationMinute(scheduledStart).toUTC();
	if (!minute.isValid() || minute <= QDateTime::currentDateTimeUtc()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::InvalidSchedule);
		return;
	}
	auto body = youtubeBroadcastTemplateInsertBody(youtubeTemplate_->source, minute.toString(Qt::ISODate));
	const QString title = options.title.trimmed();
	if (!title.isEmpty()) {
		auto fields = snippet(body);
		fields.insert(QStringLiteral("title"), title.left(100).trimmed());
		body.insert(QStringLiteral("snippet"), fields);
	}
	if (validYouTubePrivacy(options.privacy)) {
		auto fields = body.value(QStringLiteral("status")).toObject();
		fields.insert(QStringLiteral("privacyStatus"), options.privacy);
		body.insert(QStringLiteral("status"), fields);
	}
	auto details = contentDetails(body);
	const bool autoStart = !youtubeTemplate_->dualOutput &&
			       options.autoStart.value_or(details.value(QStringLiteral("enableAutoStart")).toBool());
	details.insert(QStringLiteral("enableAutoStart"), autoStart);
	body.insert(QStringLiteral("contentDetails"), details);
	youtubeTemplate_->creating = true;
	youtubeTemplate_->body = body;
	youtubeTemplate_->thumbnail = options.thumbnail;
	checkUpcomingYouTubeReservations(false);
}

void OAuthConnector::reviewMissingYouTubeStream()
{
	auto &state = *youtubeTemplate_;
	auto &start = state.startReservation;
	if (!lockYouTubeReservation(start.streamHash()))
		return;
	const auto operation = start.operationId();
	const bool ownsJournal = operation == state.pendingOperationId;
	// A second destination may have replaced the shared journal. Bind the
	// confirmation to the exact old operation and bytes shown, never a new one.
	state.pendingRecord.prepend(QByteArrayLiteral("retired:") + operation + ':');
	if (state.review != YouTubeReservationReview::RetiredStream ||
	    reservationReview_ != YouTubeReservationReview::RetiredStream ||
	    state.reservationPath != reservationReviewPath_ || state.pendingRecord != reservationReviewRecord_) {
		if (ownsJournal)
			state.broadcastId = state.pendingId;
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingStreamMissing);
		return;
	}
	// Leave the start blocked if cleanup fails. This never modifies YouTube.
	const bool cleared = (!ownsJournal || QFile::remove(state.reservationPath)) && start.discardReviewed(operation, true);
	finishYouTubeTemplate(cleared ? YouTubeTemplateOutcome::PendingCleared : YouTubeTemplateOutcome::StorageUnavailable);
}

bool OAuthConnector::lockYouTubeReservation(const QByteArray &key)
{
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
	youtubeTemplate_->pendingRecord = readPendingReservation(pending);
	if (!youtubeTemplate_->pendingRecord.isEmpty()) {
		const auto parts = youtubeTemplate_->pendingRecord.split('\n');
		if (parts.size() == 2 || parts.size() == 4 || parts.size() == 5 || parts.size() == 7) {
			youtubeTemplate_->pendingSchedule = QDateTime::fromString(QString::fromUtf8(parts.first()), Qt::ISODate);
			youtubeTemplate_->pendingTitleHash = parts.at(1);
			if (parts.size() >= 4) {
				youtubeTemplate_->pendingOperationId = parts.at(2);
				youtubeTemplate_->pendingId = QString::fromLatin1(parts.at(3));
			}
			if (parts.size() == 7) {
				youtubeTemplate_->pendingPrivacy = QString::fromLatin1(parts.at(4));
				youtubeTemplate_->requestedAutoStart = parts.at(5) == "1";
				if (!validYouTubePrivacy(youtubeTemplate_->pendingPrivacy) ||
				    (parts.at(5) != "0" && parts.at(5) != "1") ||
				    (youtubeTemplate_->requestedAutoStart && !parts.last().isEmpty())) {
					finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
					return false;
				}
			}
			if (parts.size() == 5 || (parts.size() == 7 && !parts.last().isEmpty())) {
				const auto &hash = parts.last();
				if (hash.size() != 64 || QByteArray::fromHex(hash).toHex() != hash) {
					finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
					return false;
				}
				youtubeTemplate_->pendingVerticalIdHash = hash;
			}
			if (youtubeTemplate_->pendingSchedule.isValid() && youtubeTemplate_->pendingTitleHash.size() == 64 &&
			    QByteArray::fromHex(youtubeTemplate_->pendingTitleHash).toHex() == youtubeTemplate_->pendingTitleHash &&
			    (parts.size() == 2 || !QUuid::fromString(QString::fromLatin1(youtubeTemplate_->pendingOperationId)).isNull()) &&
			    (youtubeTemplate_->pendingId.isEmpty() || validYouTubeBroadcastId(youtubeTemplate_->pendingId)))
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
	QByteArray record = youtubeTemplate_->pendingSchedule.toUTC().toString(Qt::ISODate).toUtf8() + '\n' +
		youtubeTemplate_->pendingTitleHash + '\n' + youtubeTemplate_->pendingOperationId + '\n' + id.toLatin1();
	if (!youtubeTemplate_->pendingPrivacy.isEmpty()) {
		record += '\n' + youtubeTemplate_->pendingPrivacy.toLatin1();
		record += youtubeTemplate_->requestedAutoStart ? "\n1\n" : "\n0\n";
		record += youtubeTemplate_->pendingVerticalIdHash;
	} else if (!youtubeTemplate_->pendingVerticalIdHash.isEmpty()) {
		// Legacy records keep their original evidence; do not invent settings.
		record += '\n' + youtubeTemplate_->pendingVerticalIdHash;
	}
	QSaveFile pending(youtubeTemplate_->reservationPath);
	if (!pending.open(QIODevice::WriteOnly) || pending.write(record) != record.size() || !pending.commit())
		return false;
	youtubeTemplate_->pendingRecord = record;
	youtubeTemplate_->pendingId = id;
	return true;
}

bool OAuthConnector::rememberYouTubeCandidate(const QJsonObject &reservation)
{
	const auto id = reservation.value(QStringLiteral("id")).toString();
	const auto title = snippet(reservation).value(QStringLiteral("title"));
	const auto details = contentDetails(reservation);
	const auto fingerprint = QJsonDocument(QJsonArray{
		title, scheduledStart(reservation).toUTC().toString(Qt::ISODateWithMs),
		details.value(QStringLiteral("boundStreamId")).toString(),
		details.value(QStringLiteral("enableAutoStart")), privacyStatus(reservation)
	}).toJson(QJsonDocument::Compact);
	if (youtubeTemplate_->candidateDetails.contains(id) && youtubeTemplate_->candidateDetails.value(id) != fingerprint)
		return false;
	youtubeTemplate_->candidateDetails.insert(id, fingerprint);
	youtubeTemplate_->candidates.insert(id, title.toString());
	return true;
}

void OAuthConnector::findKnownYouTubeReservation()
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,snippet,status,contentDetails"));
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
		const auto event = items.toArray().first().toObject();
		const auto details = contentDetails(event);
		const auto bound = details.value(QStringLiteral("boundStreamId"));
		const auto automatic = details.value(QStringLiteral("enableAutoStart"));
		const auto &start = youtubeTemplate_->startReservation;
		const bool privacyMatches = youtubeTemplate_->pendingPrivacy.isEmpty()
			? start.matchesStream(youtubeTemplate_->streamId) && start.matchesPrivacy(privacyStatus(event)) &&
			  (start.operationId() == youtubeTemplate_->pendingOperationId || start.broadcastId() == youtubeTemplate_->pendingId)
			: privacyStatus(event) == youtubeTemplate_->pendingPrivacy;
		// Insert can succeed before bind. Recovering an unbound ID only opens
		// Studio; preflight still requires the exact horizontal binding.
		if (!privacyMatches || (!bound.isUndefined() && !bound.isString()) ||
		    (!bound.toString().isEmpty() && bound.toString() != youtubeTemplate_->streamId) ||
		    !automatic.isBool() || (automatic.toBool() && !youtubeTemplate_->requestedAutoStart)) {
			rememberYouTubeCandidate(event);
			youtubeTemplate_->uncertainMatch = true;
			finishYouTubeReservationSearch();
			return;
		}
		finishRecoveredYouTubeReservation(youtubeTemplate_->pendingId);
	});
}

void OAuthConnector::finishYouTubeReservationSearch()
{
	const auto &candidates = youtubeTemplate_->candidates;
	const bool ambiguous = candidates.size() > 1 || youtubeTemplate_->uncertainMatch;
	const bool reviewed = youtubeTemplate_->review == YouTubeReservationReview::Ambiguous;
	// A different single candidate is just as much a change as a different set.
	if (!candidates.isEmpty() && (youtubeTemplate_->review == YouTubeReservationReview::Missing || (ambiguous && !reviewed) ||
	    (reviewed && youtubeTemplate_->candidateDetails != reservationReviewDetails_))) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingAmbiguous);
		return;
	}
	if (!ambiguous && candidates.size() == 1) {
		const auto id = candidates.firstKey();
		if (!writeYouTubeReservation(id)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
			return;
		}
		finishRecoveredYouTubeReservation(id);
		return;
	}
	if (candidates.isEmpty() && youtubeTemplate_->review != YouTubeReservationReview::Missing) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingNotFound);
		return;
	}
	// Even when insert timed out before returning an ID, only the owner can
	// resolve the operation against its original settings.
	if (youtubeTemplate_->startReservation.anotherTargetPending(youtubeTemplate_->pendingOperationId,
								    registeredReservationRecords_)) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::PendingOwnerReview);
		return;
	}
	const bool cleared = QFile::remove(youtubeTemplate_->reservationPath) &&
			     youtubeTemplate_->startReservation.discardReviewed(youtubeTemplate_->pendingOperationId, ambiguous);
	finishYouTubeTemplate(cleared ? YouTubeTemplateOutcome::PendingCleared : YouTubeTemplateOutcome::StorageUnavailable);
}

void OAuthConnector::finishRecoveredYouTubeReservation(const QString &id)
{
	youtubeTemplate_->broadcastId = id;
	const auto &original = youtubeTemplate_->pendingVerticalIdHash;
	// Older records cannot establish which vertical stream was selected.
	const bool matched = youtubeTemplate_->dualOutput
				     ? !original.isEmpty() && original == youtubeStreamIdHash(youtubeTemplate_->verticalStreamId)
				     : original.isEmpty();
	if (!matched)
		youtubeTemplate_->verticalStreamLabel.clear();
	finishYouTubeTemplate(matched ? YouTubeTemplateOutcome::RecoveredReservation
				    : YouTubeTemplateOutcome::RecoveredKeysUnconfirmed);
}

void OAuthConnector::acknowledgeYouTubeReservation(const QString &id, bool notify)
{
	if (running_ || reservationReview_ != YouTubeReservationReview::Unreviewed || !validYouTubeBroadcastId(id) ||
	    id != reservationReviewId_ || reservationReviewPath_.isEmpty())
		return;
	QLockFile lock(reservationReviewPath_ + QStringLiteral(".lock"));
	lock.setStaleLockTime(0);
	if (!lock.tryLock()) {
		emit youtubeTemplateFinished(lock.error() == QLockFile::LockFailedError ? YouTubeTemplateOutcome::ReservationBusy
										  : YouTubeTemplateOutcome::StorageUnavailable, {});
		return;
	}
	QFile pending(reservationReviewPath_);
	const bool hasRecord = pending.exists();
	const bool needsOwner = hasRecord && reservationReviewNeedsOwner_;
	if (hasRecord) {
		if (reservationReviewRecord_.isEmpty() || readPendingReservation(pending) != reservationReviewRecord_) {
			emit youtubeTemplateFinished(YouTubeTemplateOutcome::ReservationCheckFailed, {});
			return;
		}
		pending.close();
		if (!needsOwner && !pending.remove()) {
			emit youtubeTemplateFinished(YouTubeTemplateOutcome::StorageUnavailable, {});
			return;
		}
	}
	reservationReviewPath_.clear();
	reservationReviewRecord_.clear();
	reservationReviewId_.clear();
	reservationReviewNeedsOwner_ = false;
	reservationReview_ = YouTubeReservationReview::Unreviewed;
	if (notify)
		emit youtubeTemplateFinished(needsOwner ? YouTubeTemplateOutcome::PendingOwnerReview : YouTubeTemplateOutcome::PendingCleared, {});
}

void OAuthConnector::checkUpcomingYouTubeReservations(bool recovering, const QString &pageToken, int page)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,snippet,contentDetails,status"));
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

		const auto slot = youtubeReservationMinute(recovering ? youtubeTemplate_->pendingSchedule : scheduledStart(youtubeTemplate_->body));
		const auto title = snippet(youtubeTemplate_->body).value(QStringLiteral("title"));
		for (const auto &value : items.toArray()) {
			const auto reservation = value.toObject();
			const auto id = reservation.value(QStringLiteral("id")).toString();
			const auto details = contentDetails(reservation);
			const auto binding = details.value(QStringLiteral("boundStreamId"));
			if (!validYouTubeBroadcastId(id) || (!binding.isUndefined() && !binding.isString())) {
				finishYouTubeTemplate(unavailable);
				return;
			}
			const auto stream = binding.toString();
			const bool sameKey = stream == youtubeTemplate_->streamId;
			if (id == youtubeTemplate_->broadcastId) {
				if (!sameKey || !autoStartConfirmedOff(reservation)) {
					finishYouTubeTemplate(sameKey ? YouTubeTemplateOutcome::AutoStartUnconfirmed
								      : YouTubeTemplateOutcome::BindingUnconfirmed);
					return;
				}
				continue;
			}
			const auto candidateTitle = snippet(reservation).value(QStringLiteral("title"));
			const bool sameMinute = youtubeReservationMinute(scheduledStart(reservation)) == slot;
			if (recovering) {
				if (!sameMinute || (!sameKey && !stream.isEmpty()))
					continue;
				const bool sameTitle = reservationTitleHash(reservation) == youtubeTemplate_->pendingTitleHash;
				if (sameKey || sameTitle) {
					// Minute precision prevents duplicates. Recovery needs the exact instant
					// and title, and a manual review must still describe the same candidates.
					const auto at = scheduledStart(reservation);
					if (!rememberYouTubeCandidate(reservation)) {
						finishYouTubeTemplate(unavailable);
						return;
					}
					const auto &start = youtubeTemplate_->startReservation;
					// Only the originating operation can turn a guessed ID into a
					// shared fact. Legacy records can also prove a previously pinned ID.
					const bool owner = !start.operationId().isEmpty() &&
						start.operationId() == youtubeTemplate_->pendingOperationId;
					const bool knownLegacy = youtubeTemplate_->pendingOperationId.isEmpty() && start.broadcastId() == id;
					const bool changedSettings = (!owner && !knownLegacy) ||
						!start.matchesStream(youtubeTemplate_->streamId) || !start.matchesPrivacy(privacyStatus(reservation)) ||
						(!youtubeTemplate_->pendingPrivacy.isEmpty() && privacyStatus(reservation) != youtubeTemplate_->pendingPrivacy) ||
						!autoStartConfirmedOff(reservation);
					youtubeTemplate_->uncertainMatch |= !sameTitle || at != youtubeTemplate_->pendingSchedule || changedSettings;
				}
				continue;
			}
			const bool sameVertical = !stream.isEmpty() && stream == youtubeTemplate_->verticalStreamId;
			const auto autoStart = details.value(QStringLiteral("enableAutoStart"));
			if ((sameKey || sameVertical) && !autoStart.isBool()) {
				finishYouTubeTemplate(unavailable);
				return;
			}
			if ((sameKey || sameVertical) && autoStart.toBool()) {
				if (afterBind) {
					finishYouTubeTemplate(unavailable);
					return;
				}
				youtubeTemplate_->broadcastId = id;
				finishYouTubeTemplate(sameVertical ? YouTubeTemplateOutcome::VerticalKeyConflict
								 : YouTubeTemplateOutcome::KeyConflict);
				return;
			}
			// Keep scanning later pages for an auto-start conflict before suggesting an existing slot.
			if (!afterBind && sameMinute && (sameKey || (stream.isEmpty() && candidateTitle == title)))
				youtubeTemplate_->candidates.insert(id, candidateTitle.toString());
		}

		const auto token = result.value(QStringLiteral("nextPageToken"));
		if (!token.isUndefined() && !token.isString()) {
			finishYouTubeTemplate(unavailable);
			return;
		}
		const auto next = token.toString();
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
		if (youtubeTemplate_->candidates.size() > 1) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::ExistingAmbiguous);
			return;
		}
		if (!youtubeTemplate_->candidates.isEmpty()) {
			youtubeTemplate_->broadcastId = youtubeTemplate_->candidates.firstKey();
			finishYouTubeTemplate(YouTubeTemplateOutcome::ExistingReservation);
			return;
		}

		checkActiveYouTubeReservations(afterBind);
	});
}

void OAuthConnector::checkActiveYouTubeReservations(bool afterBind, const QString &pageToken, int page)
{
	// An inactive ingest does not mean the event using it has ended.
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,contentDetails"));
	query.addQueryItem(QStringLiteral("broadcastStatus"), QStringLiteral("active"));
	query.addQueryItem(QStringLiteral("maxResults"), QStringLiteral("50"));
	if (!pageToken.isEmpty())
		query.addQueryItem(QStringLiteral("pageToken"), pageToken);
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query),
			    [this, afterBind, page](HttpResponse response) {
		const auto result = youtubeResponse(response);
		const auto rows = result.value(QStringLiteral("items"));
		const auto token = result.value(QStringLiteral("nextPageToken"));
		const auto unavailable = afterBind ? YouTubeTemplateOutcome::AutoStartUnconfirmed
						   : YouTubeTemplateOutcome::ReservationCheckFailed;
		if (!rows.isArray() || (!token.isUndefined() && !token.isString())) {
			finishYouTubeTemplate(unavailable);
			return;
		}
		for (const auto &row : rows.toArray()) {
			const auto event = row.toObject();
			const auto id = event.value(QStringLiteral("id")).toString();
			const auto stream = contentDetails(event).value(QStringLiteral("boundStreamId")).toString();
			if (!validYouTubeBroadcastId(id) || stream.isEmpty() || stream.trimmed() != stream) {
				finishYouTubeTemplate(unavailable);
				return;
			}
			if (stream == youtubeTemplate_->streamId || stream == youtubeTemplate_->verticalStreamId) {
				if (!afterBind)
					youtubeTemplate_->broadcastId = id;
				finishYouTubeTemplate(afterBind ? unavailable : YouTubeTemplateOutcome::ActiveKeyConflict);
				return;
			}
		}
		if (!token.toString().isEmpty()) {
			if (page >= MaxReservationPages)
				finishYouTubeTemplate(unavailable);
			else
				checkActiveYouTubeReservations(afterBind, token.toString(), page + 1);
			return;
		}
		checkYouTubeTemplateStreamsIdle(afterBind);
	});
}

void OAuthConnector::checkYouTubeTemplateStreamsIdle(bool afterBind)
{
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,status"));
	QStringList ids{youtubeTemplate_->streamId};
	if (youtubeTemplate_->dualOutput)
		ids.append(youtubeTemplate_->verticalStreamId);
	query.addQueryItem(QStringLiteral("id"), ids.join(QLatin1Char(',')));
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveStreams"), query), [this, afterBind](HttpResponse response) {
		const auto result = youtubeResponse(response);
		const auto items = result.value(QStringLiteral("items")).toArray();
		const auto token = result.value(QStringLiteral("nextPageToken"));
		if (!token.isUndefined() && (!token.isString() || !token.toString().isEmpty())) {
			finishYouTubeTemplate(afterBind ? YouTubeTemplateOutcome::AutoStartUnconfirmed
						       : YouTubeTemplateOutcome::ReservationCheckFailed);
			return;
		}
		const auto idle = [&items](const QString &id) {
			bool found = false;
			for (const auto &item : items) {
				const auto stream = item.toObject();
				if (stream.value(QStringLiteral("id")).toString() != id)
					continue;
				const auto state = stream.value(QStringLiteral("status")).toObject().value(QStringLiteral("streamStatus"));
				if (found || (state != QStringLiteral("ready") && state != QStringLiteral("inactive")))
					return false;
				found = true;
			}
			return found;
		};
		if (!idle(youtubeTemplate_->streamId)) {
			finishYouTubeTemplate(afterBind ? YouTubeTemplateOutcome::AutoStartUnconfirmed
						       : YouTubeTemplateOutcome::StreamUnavailable);
			return;
		}
		if (youtubeTemplate_->dualOutput && !idle(youtubeTemplate_->verticalStreamId)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::VerticalStreamUnavailable);
			return;
		}
		if (afterBind) {
			verifyYouTubeTemplateBinding();
			return;
		}
		// Bind while Auto-start is off. YouTube refuses to enable it once ingest is active.
		insertYouTubeTemplate(youtubeReservationBeforeBinding(youtubeTemplate_->body));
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
	youtubeTemplate_->pendingVerticalIdHash = youtubeStreamIdHash(youtubeTemplate_->verticalStreamId);
	youtubeTemplate_->pendingPrivacy = privacyStatus(body);
	youtubeTemplate_->requestedAutoStart = contentDetails(youtubeTemplate_->body).value(QStringLiteral("enableAutoStart")).toBool();
	if (!writeYouTubeReservation()) {
		finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
		return;
	}
	// Publish the block before the first remote write. A timeout or crash must not
	// leave the start path free to choose another broadcast.
	if (!youtubeTemplate_->startReservation.begin(youtubeTemplate_->pendingOperationId,
						    youtubeTemplate_->streamId, privacyStatus(body),
						    youtubeTemplate_->requestedAutoStart)) {
		QFile::remove(youtubeTemplate_->reservationPath);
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
		if (!validYouTubeBroadcastId(id)) {
			const auto outcome = insertFailure(response);
			if (outcome != YouTubeTemplateOutcome::CreateUnconfirmed &&
			    (!youtubeTemplate_->startReservation.rollback() || !QFile::remove(youtubeTemplate_->reservationPath))) {
				finishYouTubeTemplate(YouTubeTemplateOutcome::StorageUnavailable);
				return;
			}
			finishYouTubeTemplate(outcome);
			return;
		}
		youtubeTemplate_->broadcastId = id;
		const bool saved = writeYouTubeReservation(id);
		if (const auto failure = privacyFailure(created, youtubeTemplate_->body)) {
			finishYouTubeTemplate(*failure);
			return;
		}
		if (!saved || !autoStartConfirmedOff(created)) {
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
		if (bound.value(QStringLiteral("id")).toString() != youtubeTemplate_->broadcastId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		if (const auto failure = privacyFailure(bound, youtubeTemplate_->body)) {
			finishYouTubeTemplate(*failure);
			return;
		}
		if (contentDetails(bound).value(QStringLiteral("boundStreamId")).toString() != youtubeTemplate_->streamId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		if (!autoStartConfirmedOff(bound)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::AutoStartUnconfirmed);
			return;
		}
		if (contentDetails(youtubeTemplate_->body).value(QStringLiteral("enableAutoStart")).toBool())
			checkUpcomingYouTubeReservations(false);
		else
			finishYouTubeTemplate(YouTubeTemplateOutcome::Created);
	});
}

void OAuthConnector::verifyYouTubeTemplateBinding()
{
	// The upcoming list can lag behind bind. Verify this exact broadcast immediately
	// before enabling Auto-start, even when it did not appear on any list page.
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("part"), QStringLiteral("id,status,contentDetails"));
	query.addQueryItem(QStringLiteral("id"), youtubeTemplate_->broadcastId);
	sendYouTubeRequest_(youtubeTemplateRequest(QStringLiteral("liveBroadcasts"), query), [this](HttpResponse response) {
		const auto rows = youtubeResponse(response).value(QStringLiteral("items")).toArray();
		const auto current = rows.size() == 1 ? rows.first().toObject() : QJsonObject{};
		if (current.value(QStringLiteral("id")) != youtubeTemplate_->broadcastId ||
		    contentDetails(current).value(QStringLiteral("boundStreamId")) != youtubeTemplate_->streamId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		if (const auto failure = privacyFailure(current, youtubeTemplate_->body)) {
			finishYouTubeTemplate(*failure);
			return;
		}
		if (!autoStartConfirmedOff(current)) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::AutoStartUnconfirmed);
			return;
		}
		enableYouTubeTemplateAutoStart();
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
		if (updated.value(QStringLiteral("id")) != youtubeTemplate_->broadcastId ||
		    contentDetails(updated).value(QStringLiteral("boundStreamId")) != youtubeTemplate_->streamId) {
			finishYouTubeTemplate(YouTubeTemplateOutcome::BindingUnconfirmed);
			return;
		}
		const bool confirmed = contentDetails(updated).value(QStringLiteral("enableAutoStart")).toBool();
		finishYouTubeTemplate(confirmed ? YouTubeTemplateOutcome::Created : YouTubeTemplateOutcome::AutoStartUnconfirmed);
	});
}

void OAuthConnector::finishYouTubeTemplate(YouTubeTemplateOutcome outcome)
{
	const QString id = youtubeTemplate_ ? youtubeTemplate_->broadcastId : QString();
	if (youtubeTemplate_ &&
	    (outcome == YouTubeTemplateOutcome::Created || outcome == YouTubeTemplateOutcome::RecoveredReservation ||
	     outcome == YouTubeTemplateOutcome::RecoveredKeysUnconfirmed) &&
	    youtubeTemplate_->startReservation.pending() &&
	    !youtubeTemplate_->startReservation.confirm(youtubeTemplate_->pendingOperationId, id))
		outcome = YouTubeTemplateOutcome::StorageUnavailable;
	if (youtubeTemplate_) {
		auto &start = youtubeTemplate_->startReservation;
		const bool otherEvent = outcome == YouTubeTemplateOutcome::ExistingReservation ||
					outcome == YouTubeTemplateOutcome::RecoveredReservation ||
					outcome == YouTubeTemplateOutcome::RecoveredKeysUnconfirmed;
		const bool uncertain = outcome == YouTubeTemplateOutcome::ExistingAmbiguous ||
				       outcome == YouTubeTemplateOutcome::PendingAmbiguous ||
				       outcome == YouTubeTemplateOutcome::PendingNotFound ||
				       outcome == YouTubeTemplateOutcome::KeyConflict ||
				       outcome == YouTubeTemplateOutcome::VerticalKeyConflict ||
				       outcome == YouTubeTemplateOutcome::ActiveKeyConflict;
		// An ID presented for Studio review is not consent to start it or
		// to reuse an earlier pin on the destination that opened the review.
		const bool changedRequest = outcome == YouTubeTemplateOutcome::ExistingReservation &&
					    (!start.matchesPrivacy(privacyStatus(youtubeTemplate_->body)) ||
					     !start.matchesStream(youtubeTemplate_->streamId));
		if (!start.pending() && (uncertain || changedRequest || (otherEvent && start.broadcastId() != id)) &&
		    !start.requireSelection())
			outcome = YouTubeTemplateOutcome::StorageUnavailable;
	}
	reservationReviewNeedsOwner_ = false;
	reservationReviewCandidates_.clear();
	reservationReviewDetails_.clear();
	if (youtubeTemplate_ && (outcome == YouTubeTemplateOutcome::ExistingAmbiguous ||
				 outcome == YouTubeTemplateOutcome::PendingAmbiguous)) {
		reservationReviewCandidates_ = youtubeTemplate_->candidates;
		reservationReviewDetails_ = youtubeTemplate_->candidateDetails;
	}
	if (youtubeTemplate_ && (outcome == YouTubeTemplateOutcome::Created ||
				 outcome == YouTubeTemplateOutcome::PendingNotFound ||
				 outcome == YouTubeTemplateOutcome::PendingStreamMissing ||
				 outcome == YouTubeTemplateOutcome::PendingAmbiguous ||
				 outcome == YouTubeTemplateOutcome::RecoveredReservation ||
				 outcome == YouTubeTemplateOutcome::RecoveredKeysUnconfirmed)) {
		reservationReviewPath_ = youtubeTemplate_->reservationPath;
		reservationReviewRecord_ = youtubeTemplate_->pendingRecord;
		reservationReviewId_ = id;
		// Acknowledging a Studio visit must not erase another destination's
		// only copy of the video ID while it is waiting for a bind reply.
		reservationReviewNeedsOwner_ = !id.isEmpty() &&
			youtubeTemplate_->startReservation.anotherTargetPending(youtubeTemplate_->pendingOperationId,
									   registeredReservationRecords_);
		reservationReview_ = YouTubeReservationReview::Unreviewed;
		if (outcome == YouTubeTemplateOutcome::PendingStreamMissing)
			reservationReview_ = YouTubeReservationReview::RetiredStream;
		else if (outcome == YouTubeTemplateOutcome::PendingNotFound)
			reservationReview_ = YouTubeReservationReview::Missing;
		else if (outcome == YouTubeTemplateOutcome::PendingAmbiguous)
			reservationReview_ = YouTubeReservationReview::Ambiguous;
	} else {
		reservationReviewPath_.clear();
		reservationReviewRecord_.clear();
		reservationReviewId_.clear();
		reservationReview_ = YouTubeReservationReview::Unreviewed;
	}
	const QString verticalLabel = youtubeTemplate_ ? youtubeTemplate_->verticalStreamLabel : QString();
	std::optional<ThumbnailUpload> upload;
	if (youtubeTemplate_ && validYouTubeBroadcastId(id) && !youtubeTemplate_->accessToken.isEmpty() &&
	    (outcome == YouTubeTemplateOutcome::Created || outcome == YouTubeTemplateOutcome::ExistingReservation ||
	     outcome == YouTubeTemplateOutcome::RecoveredReservation)) {
		upload = ThumbnailUpload{id, youtubeTemplate_->accessToken, verticalLabel, outcome, {}};
		if (outcome == YouTubeTemplateOutcome::Created)
			upload->image = std::move(youtubeTemplate_->thumbnail);
	}
	reset();
	thumbnailUpload_ = std::move(upload);
	// Only a newly created reservation can use the image without a second confirmation.
	if (outcome == YouTubeTemplateOutcome::Created && uploadYouTubeThumbnail(id))
		return;
	emit youtubeTemplateFinished(outcome, id, verticalLabel);
}

bool OAuthConnector::canUploadYouTubeThumbnail(const QString &id) const
{
	return thumbnailUpload_ && !running_ && thumbnailUpload_->id == id;
}

bool OAuthConnector::isUploadingYouTubeThumbnail() const
{
	return thumbnailUpload_ && thumbnailUpload_->uploading;
}

YouTubeThumbnailStatus OAuthConnector::youtubeThumbnailStatus(const QString &id) const
{
	return thumbnailUpload_ && thumbnailUpload_->id == id ? thumbnailUpload_->status : YouTubeThumbnailStatus::None;
}

void OAuthConnector::discardYouTubeThumbnail(const QString &id)
{
	if (canUploadYouTubeThumbnail(id))
		thumbnailUpload_.reset();
}

bool OAuthConnector::uploadYouTubeThumbnail(const QString &id, const YouTubeThumbnail &image)
{
	if (!canUploadYouTubeThumbnail(id) || (!image.bytes.isEmpty() && !image.valid()))
		return false;
	auto &upload = *thumbnailUpload_;
	if (image.valid())
		upload.image = image;
	if (!upload.image.valid())
		return false;

	HttpRequest request;
	request.url = QUrl(QStringLiteral("https://youtube.googleapis.com/upload/youtube/v3/thumbnails/set"));
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("videoId"), id);
	query.addQueryItem(QStringLiteral("uploadType"), QStringLiteral("media"));
	request.url.setQuery(query);
	request.method = QByteArrayLiteral("POST");
	request.headers.push_back({QByteArrayLiteral("Authorization"),
				   QByteArrayLiteral("Bearer ") + upload.accessToken.toUtf8()});
	request.headers.push_back({QByteArrayLiteral("Content-Type"), upload.image.mimeType});
	request.body = upload.image.bytes;
	request.timeoutMs = TemplateRequestTimeoutMs;
	request.maxResponseBytes = 64 * 1024;
	upload.uploading = true;
	running_ = true;
	sendYouTubeRequest_(std::move(request), [this, id](HttpResponse response) {
		if (!thumbnailUpload_ || !thumbnailUpload_->uploading || thumbnailUpload_->id != id)
			return;
		auto &active = *thumbnailUpload_;
		const auto items = QJsonDocument::fromJson(response.body).object().value(QStringLiteral("items")).toArray();
		active.status = response.isSuccess() && !items.isEmpty() && items.first().isObject()
					? YouTubeThumbnailStatus::Uploaded : YouTubeThumbnailStatus::Failed;
		if (active.status == YouTubeThumbnailStatus::Uploaded)
			active.image = {};
		active.uploading = false;
		running_ = false;
		const auto outcome = active.outcome;
		const auto label = active.verticalLabel;
		emit youtubeTemplateFinished(outcome, id, label);
	});
	return true;
}

} // namespace dsk
