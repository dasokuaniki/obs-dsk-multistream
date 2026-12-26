#pragma once

#include "core/http-client.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QDeadlineTimer>

#include <functional>

namespace dsk {

// Tokens belong to a single dialog. Only the local identity and event data
// cross the UI boundary.
class TitleSession final : public QObject {
public:
	using Send = std::function<void(HttpRequest, HttpClient::Completion)>;
	using Reply = std::function<void(QJsonObject)>;
	explicit TitleSession(QObject *parent, Send send) : QObject(parent), send_(std::move(send)) {}
	static bool quotaLimited() { return !quotaPause_.hasExpired(); }
#ifdef DSK_DIAGNOSTICS_QT_FALLBACK
	static void expireQuotaForTest() { quotaPause_ = QDeadlineTimer{}; }
	static void setRetryStepForTest(int ms) { retryStepMs_ = ms; }
#endif
	void setDeadline(QDeadlineTimer deadline, std::function<void()> expired = {})
	{
		deadline_ = deadline;
		expired_ = std::move(expired);
	}
	void cancelRequests() { ++generation_; }
	QJsonArray completedWrites() const { return completed_; }
	void onWrite(std::function<void(const QString &)> observer) { onWrite_ = std::move(observer); }
	// Supplies a new access token after the service refused the given one. An empty
	// token means failure, and the flag tells whether reconnecting is required.
	using Renewed = std::function<void(QString token, QString client, bool reconnect)>;
	void onRenew(std::function<void(const QString &key, const QString &token, Renewed)> renew) { renew_ = std::move(renew); }
	void setWriteGuard(std::function<bool()> guard) { writeGuard_ = std::move(guard); }
	bool identityIncomplete(const QString &key) const { return incomplete_.contains(key); }
	bool authorized(const QString &key) const { return grants_.contains(key); }
	bool permissionDenied(const QString &key) const { return denied_.contains(key); }
	bool sessionExpired(const QString &key) const { return expiredKeys_.contains(key); }
	void clear() { grants_.clear(); accounts_ = {}; denied_.clear(); expiredKeys_.clear(); incomplete_.clear(); }
	static bool editableBroadcast(const QString &life)
	{
		return life == "live" || life == "testing" || life == "ready" || life == "created";
	}
	static bool validBroadcastId(const QString &id);
	void authorize(const QString &key, const QString &token, const QString &client);
	void connections(Reply done);
	void verify(QStringList keys, Reply done);
	void broadcasts(Reply done);
	void update(QJsonObject input, Reply done);
	void categories(const QString &key, const QString &query, Reply done);
	void twitchGame(const QString &id, Reply done);

private:
	struct Grant {
		QByteArray token, client;
	};
	Send send_;
	std::function<void(const QString &)> onWrite_;
	std::function<void(const QString &, const QString &, Renewed)> renew_;
	quint64 generation_ = 0;
	inline static int retryStepMs_ = 1000;
	// Accessed on the GUI thread. Share only the deadline, never the grants.
	inline static QDeadlineTimer quotaPause_{};
	QDeadlineTimer deadline_{QDeadlineTimer::Forever};
	std::function<void()> expired_;
	QJsonArray completed_;
	std::function<bool()> writeGuard_;
	QMap<QString, Grant> grants_;
	QSet<QString> denied_, expiredKeys_, incomplete_;
	QJsonObject accounts_;
	void call(const QString &key, const QString &path, HttpClient::Completion done,
		  QByteArray method = "GET", QJsonObject body = {}, QByteArray ifMatch = {},
		  bool renewed = false, bool retried = false);
	void authorizeAgain(const QString &key, const QString &token, const QString &client);
	void refuse(const QString &key, bool denied);
	void later(int ms, std::function<void()> action);
	void confirm(const QString &key, const QJsonObject &input, int attempt, std::function<void(bool)> done);
	void identify(QStringList keys, QJsonObject verified, Reply done);
	void page(bool active, QString cursor, int remaining, QJsonArray events, Reply done);
	void writeNext(QJsonObject input, QStringList keys, QJsonArray results, Reply done);
};

} // namespace dsk
