#pragma once

#include "core/http-client.hpp"
#include "core/output-target.hpp"
#include "core/secret-store.hpp"

#include <QDeadlineTimer>
#include <QHash>

#include <functional>

namespace dsk {

struct TitleToken {
	// Reconnect: the saved connection is unusable. Retry: a temporary failure.
	enum class State { Ready, Reconnect, Retry };
	State state = State::Retry;
	QString token;
	QString client;
};

// Turns the connection saved with a streaming destination into a short-lived
// access token. It outlives the title dialog so that a rotated refresh token is
// always written back, even when the dialog closes while a request is running.
class TitleAccess final : public QObject {
public:
	using Send = std::function<void(HttpRequest, HttpClient::Completion)>;
	using Read = std::function<SecretReadResult(const QString &, QString *)>;
	using Write = std::function<bool(const QString &, const QString &)>;
	using Done = std::function<void(TitleToken)>;

	explicit TitleAccess(QObject *parent = nullptr, Send send = {}, Read read = {}, Write write = {});

	// The destination has a saved connection that can be used for titles.
	static bool connected(const OutputTarget &target);
	void request(const OutputTarget &target, Done done);
	// The service refused this access token. The next request gets a new one.
	void reject(const OutputTarget &target, const QString &token);

private:
	struct Cached {
		QString source, token, client;
		QDeadlineTimer expiry;
	};
	struct Unsaved {
		QString stored, rotated;
	};
	static QString cacheKey(const OutputTarget &target);
	void finish(const QString &call, const TitleToken &result);
	void keepRotated(const QString &ref, const QString &used, const QString &rotated);
	void handleRelay(const OutputTarget &target, const QString &used, const HttpResponse &reply);
	void handleGoogle(const OutputTarget &target, const QString &used, const HttpResponse &reply);

	Send send_;
	Read read_;
	Write write_;
	QHash<QString, Cached> cache_;
	QHash<QString, QList<Done>> pending_;
	// Rotated tokens that could not be stored yet, by credential reference.
	QHash<QString, Unsaved> unsaved_;
};

} // namespace dsk
