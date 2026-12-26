#include "core/title-access.hpp"
#include "core/diagnostics.hpp"
#include "core/oauth-provider.hpp"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QUrlQuery>

#include <algorithm>
#include <utility>

namespace dsk {
namespace {
constexpr int RefreshTimeoutMs = 20 * 1000;

bool relayMode(TargetAuthMode mode)
{
	return mode == TargetAuthMode::TwitchOAuth || mode == TargetAuthMode::KickOAuth;
}

QDeadlineTimer tokenExpiry(const QJsonObject &reply)
{
	const auto seconds = reply.value("expires_in").toVariant().toLongLong();
	// Renew early so that a token cannot expire between a check and a write.
	return QDeadlineTimer(std::clamp<qint64>(seconds > 0 ? seconds - 120 : 600, 0, 6 * 3600) * 1000);
}

QString digest(const QString &value)
{
	return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool usableToken(const QString &token)
{
	return !token.isEmpty() && !token.contains('\r') && !token.contains('\n');
}
} // namespace

TitleAccess::TitleAccess(QObject *parent, Send send, Read read, Write write)
	: QObject(parent), send_(std::move(send)), read_(std::move(read)), write_(std::move(write))
{
	if (!send_) {
		auto *http = new HttpClient(this);
		send_ = [http](HttpRequest request, HttpClient::Completion done) {
			http->send(std::move(request), std::move(done));
		};
	}
	if (!read_)
		read_ = [](const QString &ref, QString *secret) {
			return SecretStore::isOwnedCredentialRef(ref) ? SecretStore().readSecretResult(ref, secret)
								      : SecretReadResult::Error;
		};
	if (!write_)
		write_ = [](const QString &ref, const QString &secret) {
			return SecretStore::isOwnedCredentialRef(ref) && SecretStore().writeSecret(ref, secret);
		};
}

bool TitleAccess::connected(const OutputTarget &target)
{
	if (relayMode(target.authMode))
		return !target.oauthRefreshTokenRef.isEmpty() || !target.oauthRefreshToken.trimmed().isEmpty();
	return target.authMode == TargetAuthMode::YouTubeOAuth &&
	       (!target.oauthRefreshTokenRef.isEmpty() || !target.oauthRefreshToken.trimmed().isEmpty());
}

QString TitleAccess::cacheKey(const OutputTarget &target)
{
	const auto identity = target.oauthRefreshToken.trimmed().isEmpty()
		? QStringLiteral("ref:") + target.oauthRefreshTokenRef
		: QStringLiteral("hash:") + digest(target.oauthRefreshToken.trimmed());
	return targetAuthModeToString(target.authMode) + '|' + target.oauthClientId.trimmed() + '|' + identity;
}

void TitleAccess::reject(const OutputTarget &target, const QString &token)
{
	const auto found = cache_.constFind(cacheKey(target));
	if (found != cache_.constEnd() && found->token == token)
		cache_.erase(found);
}

void TitleAccess::finish(const QString &call, const TitleToken &result)
{
	for (const auto &done : pending_.take(call))
		done(result);
}

void TitleAccess::request(const OutputTarget &target, Done done)
{
	if (!connected(target)) {
		done({TitleToken::State::Reconnect, {}, {}});
		return;
	}
	const auto key = cacheKey(target);
	const auto ref = target.oauthRefreshTokenRef;
	const bool relay = relayMode(target.authMode);
	// An unsaved relay token would be consumed here and then saved in its old form.
	if (relay && ref.isEmpty()) {
		done({});
		return;
	}
	QString refresh = relay ? QString() : target.oauthRefreshToken.trimmed();
	if (refresh.isEmpty()) {
		// Read every time: the same reference holds another account after a reconnect.
		const auto result = read_(ref, &refresh);
		refresh = refresh.trimmed();
		if (result != SecretReadResult::Found || refresh.isEmpty()) {
			logWarning(QStringLiteral("Title access: saved %1 connection is unavailable")
					   .arg(targetAuthModeToString(target.authMode)));
			done({result == SecretReadResult::Error ? TitleToken::State::Retry
								: TitleToken::State::Reconnect, {}, {}});
			return;
		}
		const auto unsaved = unsaved_.value(ref);
		if (!unsaved.rotated.isEmpty()) {
			if (refresh != unsaved.stored) {
				unsaved_.remove(ref);
			} else {
				refresh = unsaved.rotated;
				if (write_(ref, refresh))
					unsaved_.remove(ref);
			}
		}
	}
	const auto cached = cache_.constFind(key);
	if (cached != cache_.constEnd() && cached->source == digest(refresh) && !cached->expiry.hasExpired()) {
		done({TitleToken::State::Ready, cached->token, cached->client});
		return;
	}
	// A provider that rotates refresh tokens accepts each one only once.
	const auto call = key + '|' + digest(refresh);
	const bool running = pending_.contains(call);
	pending_[call].append(std::move(done));
	if (running)
		return;

	HttpRequest request;
	request.method = QByteArrayLiteral("POST");
	request.timeoutMs = RefreshTimeoutMs;
	if (relay) {
		const auto provider = oauthProviderForAuthMode(target.authMode);
		request.url = oauthPublisherRelayTokenUrl(provider);
		request.headers = {{"Content-Type", "application/json"}};
		request.body = QJsonDocument(QJsonObject{{"grant_type", "refresh_token"},
							 {"profile", provider.publisherRelayProfile},
							 {"refresh_token", refresh}}).toJson(QJsonDocument::Compact);
	} else {
		auto secret = target.oauthClientSecret;
		if (secret.trimmed().isEmpty() && !target.oauthClientSecretRef.isEmpty()) {
			const auto result = read_(target.oauthClientSecretRef, &secret);
			if (result != SecretReadResult::Found) {
				finish(call, {result == SecretReadResult::Error ? TitleToken::State::Retry
									       : TitleToken::State::Reconnect, {}, {}});
				return;
			}
		}
		const auto credentials = oauthEffectiveClientCredentials(target.authMode, target.oauthClientId, secret);
		if (!credentials.isComplete()) {
			finish(call, {TitleToken::State::Reconnect, {}, {}});
			return;
		}
		QUrlQuery form;
		// QUrlQuery leaves '+' alone, which a form decoder would read as a space.
		const auto add = [&form](const char *name, const QString &value) {
			form.addQueryItem(name, QString::fromLatin1(QUrl::toPercentEncoding(value)));
		};
		add("grant_type", QStringLiteral("refresh_token"));
		add("client_id", credentials.clientId);
		add("client_secret", credentials.clientSecret);
		add("refresh_token", refresh);
		request.url = oauthProviderForAuthMode(target.authMode).tokenUrl;
		request.headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
		request.body = form.toString(QUrl::FullyEncoded).toUtf8();
	}
	send_(std::move(request), [self = QPointer<TitleAccess>(this), target, refresh, relay](HttpResponse reply) {
		if (!self)
			return;
		logInfo(QStringLiteral("Title access: %1 refresh HTTP %2")
				.arg(targetAuthModeToString(target.authMode)).arg(reply.statusCode));
		if (relay)
			self->handleRelay(target, refresh, reply);
		else
			self->handleGoogle(target, refresh, reply);
	});
}

void TitleAccess::keepRotated(const QString &ref, const QString &used, const QString &rotated)
{
	if (rotated.isEmpty() || rotated == used)
		return;
	// The connection may have been removed or replaced while the request ran.
	const auto unsaved = unsaved_.value(ref);
	const auto expected = unsaved.rotated == used ? unsaved.stored : used;
	QString current;
	const auto result = read_(ref, &current);
	if (result == SecretReadResult::NotFound ||
	    (result == SecretReadResult::Found && current.trimmed() != expected)) {
		unsaved_.remove(ref);
		return;
	}
	if (write_(ref, rotated)) {
		unsaved_.remove(ref);
	} else {
		unsaved_.insert(ref, {expected, rotated});
		logWarning(QStringLiteral("Title access: a renewed connection could not be saved yet"));
	}
}

void TitleAccess::handleRelay(const OutputTarget &target, const QString &used, const HttpResponse &reply)
{
	const auto key = cacheKey(target);
	const auto call = key + '|' + digest(used);
	const auto object = QJsonDocument::fromJson(reply.body).object();
	if (!reply.isSuccess()) {
		const auto code = object.value("code").toString();
		const bool reconnect = (reply.statusCode == 401 || reply.statusCode == 403) &&
			(code == "provider_rejected" || code == "scope_mismatch" || code == "client_mismatch");
		finish(call, {reconnect ? TitleToken::State::Reconnect : TitleToken::State::Retry, {}, {}});
		return;
	}
	// Save first: the previous refresh token may already be invalid.
	const auto rotated = object.value("refresh_token").toString().trimmed();
	keepRotated(target.oauthRefreshTokenRef, used, rotated);
	QString client;
	const auto provider = oauthProviderForAuthMode(target.authMode);
	const auto token = object.value("access_token").toString();
	if (!usableToken(token)) {
		finish(call, {});
		return;
	}
	if (!oauthValidatePublisherRelayTokenMetadata(provider, object, &client, true).isEmpty()) {
		finish(call, {TitleToken::State::Reconnect, {}, {}});
		return;
	}
	cache_.insert(key, {digest(rotated.isEmpty() ? used : rotated), token, client, tokenExpiry(object)});
	finish(call, {TitleToken::State::Ready, token, client});
}

void TitleAccess::handleGoogle(const OutputTarget &target, const QString &used, const HttpResponse &reply)
{
	const auto key = cacheKey(target);
	const auto call = key + '|' + digest(used);
	const auto object = QJsonDocument::fromJson(reply.body).object();
	if (!reply.isSuccess()) {
		const bool reconnect = reply.statusCode == 401 ||
			(reply.statusCode == 400 && object.value("error") == "invalid_grant");
		finish(call, {reconnect ? TitleToken::State::Reconnect : TitleToken::State::Retry, {}, {}});
		return;
	}
	const auto token = object.value("access_token").toString();
	if (!usableToken(token)) {
		finish(call, {});
		return;
	}
	cache_.insert(key, {digest(used), token, {}, tokenExpiry(object)});
	finish(call, {TitleToken::State::Ready, token, {}});
}

} // namespace dsk
