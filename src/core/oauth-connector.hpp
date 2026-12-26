#pragma once

#include "core/http-client.hpp"
#include "core/output-target.hpp"
#include "core/youtube-stream-options.hpp"
#include "core/youtube-start-reservation.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QObject>
#include <QLockFile>
#include <memory>
#include <optional>
#include <QString>
#include <QStringList>

class QTcpServer;
class QTcpSocket;
class QTimer;
class QUrl;
class QUrlQuery;

namespace dsk {

constexpr int oauthInteractiveTimeoutMs()
{
	return 15 * 60 * 1000;
}

struct OAuthConnectionResult {
	TargetAuthMode authMode = TargetAuthMode::ManualRtmp;
	QString accountName;
	QString serverUrl;
	QString streamKey;
	QString refreshToken;
	QVector<YouTubeStreamOption> youtubeStreams;
	QString youtubeStreamLookupWarning;
	QString errorMessage;
	bool youtubeStreamRefresh = false;
	bool youtubeLoginRequired = false;
};


struct YouTubeTemplatePreview {
	QString title;
	QString horizontalStream;
	QString privacy;
	bool autoStart = false;
	bool autoStop = false;
	QString verticalStream;
};

constexpr qsizetype MaxYouTubeThumbnailBytes = 2 * 1024 * 1024;

struct YouTubeThumbnail {
	QByteArray bytes;
	QByteArray mimeType;
	bool valid() const
	{
		return bytes.size() >= 4 && bytes.size() <= MaxYouTubeThumbnailBytes &&
		       ((mimeType == "image/png" && bytes.startsWith("\x89PNG\r\n\x1a\n")) ||
			(mimeType == "image/jpeg" && bytes.startsWith("\xff\xd8\xff")));
	}
};

enum class YouTubeThumbnailStatus { None, Uploaded, Failed };

struct YouTubeReservationOptions {
	QString title;
	QString privacy;
	std::optional<bool> autoStart;
	YouTubeThumbnail thumbnail;
};

QDateTime youtubeReservationMinute(const QDateTime &time);

enum class YouTubeTemplateOutcome {
	Created, StreamUnavailable, VerticalStreamUnavailable, LoginRequired, LookupFailed, CreateFailed,
	CreateUnconfirmed, BindingUnconfirmed, AutoStartUnconfirmed, PrivacyMismatch, PrivacyUnconfirmed,
	KeyConflict, VerticalKeyConflict, ActiveKeyConflict, ExistingReservation, ExistingAmbiguous, RecoveredReservation, RecoveredKeysUnconfirmed,
	PendingAmbiguous, PendingNotFound,
	PendingCleared, PendingOwnerReview, ReservationCheckFailed, InvalidServer, InvalidDestination, PendingOtherStream, PendingStreamMissing,
	InvalidSchedule, PermissionDenied, ReservationLimit, RateLimited, StorageUnavailable, ReservationBusy,
};

enum class YouTubeReservationReview { Unreviewed, Missing, Ambiguous, RetiredStream };

class OAuthConnector : public QObject {
	Q_OBJECT

public:
	using RequestSender = std::function<void(HttpRequest, HttpClient::Completion)>;

	explicit OAuthConnector(QObject *parent = nullptr, RequestSender youtubeRequestSender = {},
				QString youtubeReservationDirectory = {});
	~OAuthConnector() override;

	bool begin(TargetAuthMode authMode, const QString &clientId, const QString &clientSecret);
	bool refreshYouTubeStreams(const OutputTarget &target);
	bool isRefreshingYouTubeStreams() const;
	bool prepareYouTubeTemplate(const OutputTarget &target, YouTubeReservationReview review = YouTubeReservationReview::Unreviewed);
	bool isCreatingYouTubeTemplate() const;
	bool isPreparingYouTubeTemplate() const;
	void createYouTubeTemplate(const QDateTime &scheduledStart, const YouTubeReservationOptions &options = {});
	void cancelYouTubeTemplate();
	bool canUploadYouTubeThumbnail(const QString &id) const;
	bool uploadYouTubeThumbnail(const QString &id, const YouTubeThumbnail &image = {});
	bool isUploadingYouTubeThumbnail() const;
	YouTubeThumbnailStatus youtubeThumbnailStatus(const QString &id) const;
	void discardYouTubeThumbnail(const QString &id);
	const QMap<QString, QString> &youtubeReservationCandidates() const { return reservationReviewCandidates_; }
	void setRegisteredReservationTargets(const QVector<OutputTarget> &targets);
	void acknowledgeYouTubeReservation(const QString &id, bool notify = true);
	bool isRunning() const;

signals:
	void finished(const dsk::OAuthConnectionResult &result);
	void youtubeTemplateReady(const dsk::YouTubeTemplatePreview &preview);
	void youtubeTemplateFinished(dsk::YouTubeTemplateOutcome outcome, const QString &broadcastId,
				     const QString &verticalStreamLabel = {});

private slots:
	void acceptCallbackConnection();

private:
	void fail(const QString &message);
	void handleCallbackSocket(QTcpSocket *socket);
	void processCallbackRequest(QTcpSocket *socket);
	void sendBrowserResponse(QTcpSocket *socket, const QString &body);
	void exchangeAuthorizationCode(const QString &code);
	void handleTokenReply(HttpResponse response);
	void fetchTwitchUser(const QString &accessToken);
	void handleTwitchUserReply(HttpResponse response, const QString &accessToken);
	void fetchTwitchStreamKey(const QString &accessToken, const QString &broadcasterId, const QString &accountName);
	void handleTwitchStreamKeyReply(HttpResponse response, const QString &accountName);
	void fetchKickChannel(const QString &accessToken, const QString &accountName);
	void handleKickChannelReply(HttpResponse response, const QString &accountName);
	void fetchYouTubeStreams(const QString &accessToken, const QString &pageToken = {});
	void handleYouTubeStreamsReply(HttpResponse response, const QString &accessToken);
	void completeYouTubeLogin(const QString &streamLookupWarning = {});
	using SavedYouTubeToken = std::function<void(const QString &accessToken, bool loginRequired)>;
	bool requestSavedYouTubeToken(const OutputTarget &target, SavedYouTubeToken completion);
	void finishYouTubeStreamLookup(const QString &warning = {});
	void listCompletedYouTubeTemplates(const QString &pageToken = {});
	void checkActiveYouTubeReservations(bool afterBind, const QString &pageToken = {}, int page = 1);
	void checkYouTubeTemplateStreamsIdle(bool afterBind);
	bool lockYouTubeReservation(const QByteArray &streamHash);
	void reviewMissingYouTubeStream();
	bool rememberYouTubeCandidate(const QJsonObject &reservation);
	bool writeYouTubeReservation(const QString &id = {});
	void findKnownYouTubeReservation();
	void finishYouTubeReservationSearch();
	void finishRecoveredYouTubeReservation(const QString &id);
	void checkUpcomingYouTubeReservations(bool recovering, const QString &pageToken = {}, int page = 1);
	void insertYouTubeTemplate(QJsonObject body);
	void bindYouTubeTemplate();
	void verifyYouTubeTemplateBinding();
	void enableYouTubeTemplateAutoStart();
	void finishYouTubeTemplate(YouTubeTemplateOutcome outcome);
	HttpRequest youtubeTemplateRequest(const QString &resource, const QUrlQuery &query,
					   const QByteArray &method = QByteArrayLiteral("GET")) const;
	void reset();
	QUrl redirectUri() const;

	struct YouTubeTemplate {
		QString accessToken;
		QString streamKey;
		QString streamId;
		QString streamLabel;
		QString verticalStreamKey;
		QString verticalStreamId;
		QString verticalStreamLabel;
		QString targetName;
		QString targetId;
		YouTubeStartReservation startReservation;
		bool validServers = false;
		bool validDestination = false;
		QString broadcastId;
		QString reservationPath;
		QDateTime pendingSchedule;
		QByteArray pendingTitleHash;
		QByteArray pendingVerticalIdHash;
		QByteArray pendingRecord;
		QByteArray pendingOperationId;
		QString pendingId;
		QSet<QByteArray> listedStreamHashes;
		QString pendingPrivacy;
		bool requestedAutoStart = false;
		QMap<QString, QString> candidates; // Video ID to display title, across all pages.
		QMap<QString, QByteArray> candidateDetails;
		bool uncertainMatch = false;
		std::unique_ptr<QLockFile> reservationLock;
		QJsonArray completed;
		QJsonObject source;
		QJsonObject body;
		YouTubeThumbnail thumbnail;
		int pageCount = 0;
		bool creating = false;
		bool dualOutput = false;
		YouTubeReservationReview review = YouTubeReservationReview::Unreviewed;
	};
	std::optional<YouTubeTemplate> youtubeTemplate_;
	struct ThumbnailUpload {
		QString id;
		QString accessToken;
		QString verticalLabel;
		YouTubeTemplateOutcome outcome;
		YouTubeThumbnail image;
		YouTubeThumbnailStatus status = YouTubeThumbnailStatus::None;
		bool uploading = false;
	};
	std::optional<ThumbnailUpload> thumbnailUpload_;
	TargetAuthMode authMode_ = TargetAuthMode::ManualRtmp;
	QString clientId_;
	QString clientSecret_;
	QString refreshToken_;
	QString state_;
	QString codeVerifier_;
	QVector<YouTubeStreamOption> youtubeStreams_;
	int youtubeStreamPageCount_ = 0;
	QTcpServer *server_ = nullptr;
	HttpClient *http_ = nullptr;
	QTimer *timeout_ = nullptr;
	RequestSender sendYouTubeRequest_;
	QString youtubeReservationDirectory_;
	std::optional<QSet<QString>> registeredReservationRecords_;
	QString reservationReviewPath_;
	QByteArray reservationReviewRecord_;
	QString reservationReviewId_;
	bool reservationReviewNeedsOwner_ = false;
	QMap<QString, QString> reservationReviewCandidates_;
	QMap<QString, QByteArray> reservationReviewDetails_;
	YouTubeReservationReview reservationReview_ = YouTubeReservationReview::Unreviewed;
	bool running_ = false;
	bool refreshingYouTubeStreams_ = false;
	bool callbackHandled_ = false;
};

} // namespace dsk

Q_DECLARE_METATYPE(dsk::OAuthConnectionResult)
