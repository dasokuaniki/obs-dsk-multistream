#include "core/title-session.hpp"
#include "core/diagnostics.hpp"

#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

#include <optional>

namespace dsk {
namespace {
const QMap<QString, QString> roots{
	{"twitch", "https://api.twitch.tv/helix/"},
	{"kick", "https://api.kick.com/public/v1/"},
	{"youtube", "https://www.googleapis.com/youtube/v3/"},
};

QJsonObject json(const HttpResponse &response)
{
	return response.isSuccess() ? QJsonDocument::fromJson(response.body).object() : QJsonObject{};
}
// The resource ETag may already contain HTTP quotes. Never allow a wildcard or a list.
QByteArray strongTag(QString tag)
{
	if (tag.size() >= 2 && tag.startsWith('"') && tag.endsWith('"'))
		tag = tag.mid(1, tag.size() - 2);
	static const QRegularExpression valid(QStringLiteral(R"(\A[A-Za-z0-9_./+=-]{1,512}\z)"));
	return valid.match(tag).hasMatch() ? '"' + tag.toLatin1() + '"' : QByteArray{};
}

bool quotaError(const HttpResponse &reply)
{
	if (reply.statusCode == 429)
		return true;
	if (reply.statusCode != 403)
		return false;
	const auto error = QJsonDocument::fromJson(reply.body).object().value("error").toObject();
	if (error.value("status") == "RESOURCE_EXHAUSTED")
		return true;
	for (const auto *field : {"errors", "details"}) {
		for (const auto &item : error.value(field).toArray()) {
			const auto reason = item.toObject().value("reason").toString();
			if (reason == "quotaExceeded" || reason == "dailyLimitExceeded" || reason == "rateLimitExceeded" ||
			    reason == "userRateLimitExceeded" || reason == "RATE_LIMIT_EXCEEDED" || reason == "QUOTA_EXCEEDED")
				return true;
		}
	}
	return false;
}

bool insufficientPermission(const HttpResponse &reply)
{
	if (reply.statusCode != 403)
		return false;
	const auto root = QJsonDocument::fromJson(reply.body).object();
	const auto error = root.value("error").toObject();
	for (const auto *field : {"errors", "details"}) {
		for (const auto &item : error.value(field).toArray()) {
			const auto reason = item.toObject().value("reason").toString();
			if (reason == "insufficientPermissions" || reason == "ACCESS_TOKEN_SCOPE_INSUFFICIENT")
				return true;
		}
	}
	return root.value("error") == "insufficient_scope" ||
	       root.value("message").toString().contains("missing scope", Qt::CaseInsensitive);
}

bool categoryIdValid(const QString &id)
{
	static const QRegularExpression numeric(QStringLiteral(R"(\A[1-9][0-9]{0,14}\z)"));
	return numeric.match(id).hasMatch();
}

QString escape(const QString &s) { return QString::fromLatin1(QUrl::toPercentEncoding(s)); }
} // namespace

bool TitleSession::validBroadcastId(const QString &id)
{
	static const QRegularExpression pattern(QStringLiteral(R"(\A[A-Za-z0-9_-]{11}\z)"));
	return pattern.match(id).hasMatch();
}

void TitleSession::authorize(const QString &key, const QString &token, const QString &client)
{
	accounts_.remove(key);
	authorizeAgain(key, token, client);
}

void TitleSession::authorizeAgain(const QString &key, const QString &token, const QString &client)
{
	incomplete_.remove(key);
	denied_.remove(key);
	expiredKeys_.remove(key);
	grants_.remove(key);
	if (roots.contains(key) && !token.isEmpty() && (key != "twitch" || !client.isEmpty()) &&
	    !token.contains('\r') && !token.contains('\n') && !client.contains('\r') && !client.contains('\n'))
		grants_.insert(key, {token.toUtf8(), client.toUtf8()});
}

void TitleSession::call(const QString &key, const QString &path, HttpClient::Completion done,
			QByteArray method, QJsonObject body, QByteArray ifMatch, bool renewed, bool retried)
{
	if (!grants_.contains(key) || (key == "youtube" && quotaLimited())) {
		done({});
		return;
	}
	const auto grant = grants_.value(key);
	HttpRequest req;
	req.url = QUrl(roots.value(key) + path);
	if (key == "kick" && path.startsWith("categories?"))
		req.url.setPath("/public/v2/categories");
	req.method = method;
	req.timeoutMs = 12000;
	req.headers = {{"Authorization", "Bearer " + grant.token}};
	if (!ifMatch.isEmpty())
		req.headers.append(qMakePair(QByteArray("If-Match"), ifMatch));
	if (key == "twitch")
		req.headers.append(qMakePair(QByteArray("Client-Id"), grant.client));
	if (!body.isEmpty()) {
		req.headers.append(qMakePair(QByteArray("Content-Type"), QByteArray("application/json")));
		req.body = QJsonDocument(body).toJson(QJsonDocument::Compact);
	}
	// A queued completion can run before the UI timer even after its deadline.
	req.deadline = deadline_;
	if (deadline_.hasExpired()) {
		auto expired = expired_;
		if (expired)
			expired();
		else
			done({});
		return;
	}
	if (req.method != "GET" && onWrite_)
		onWrite_(key);
	send_(std::move(req), [self = QPointer<TitleSession>(this), generation = generation_, key, path, method, body, ifMatch,
			       renewed, retried, token = QString::fromUtf8(grant.token), done = std::move(done)](HttpResponse reply) {
		if (!self || generation != self->generation_)
			return;
		if (key == "youtube" && quotaError(reply))
			quotaPause_ = QDeadlineTimer(60000, Qt::PreciseTimer);
		// Reading again is harmless. Never repeat a write whose outcome is unknown.
		const bool transient = !reply.transportError.isEmpty() || reply.statusCode >= 500;
		if (method == "GET" && transient && !retried) {
			self->later(retryStepMs_ / 2, [self, key, path, done, method, body, ifMatch, renewed] {
				self->call(key, path, done, method, body, ifMatch, renewed, true);
			});
			return;
		}
		const bool denied = insufficientPermission(reply);
		// A 401 is refused before anything is applied, so any method can be sent again.
		if (reply.statusCode == 401 && !denied && !renewed && self->renew_) {
			self->renew_(key, token, [self, generation, key, path, method, body, ifMatch, retried, done, reply](
						  QString fresh, QString client, bool reconnect) {
				if (!self || generation != self->generation_)
					return;
				if (fresh.isEmpty()) {
					if (reconnect)
						self->refuse(key, false);
					done(reply);
					return;
				}
				self->authorizeAgain(key, fresh, client);
				if (method != "GET" && self->writeGuard_ && !self->writeGuard_()) {
					done(reply);
					return;
				}
				self->call(key, path, done, method, body, ifMatch, true, retried);
			});
			return;
		}
		if (reply.statusCode == 401 || denied)
			self->refuse(key, denied);
		done(std::move(reply));
	});
}

void TitleSession::refuse(const QString &key, bool denied)
{
	authorize(key, {}, {});
	(denied ? denied_ : expiredKeys_).insert(key);
}

void TitleSession::later(int ms, std::function<void()> action)
{
	QTimer::singleShot(ms, this, [this, generation = generation_, action = std::move(action)] {
		if (generation == generation_)
			action();
	});
}

void TitleSession::connections(Reply done)
{
	identify(grants_.keys(), {}, std::move(done));
}

void TitleSession::verify(QStringList keys, Reply done)
{
	// Recheck every selected identity. Publish the new snapshot only when
	// complete, so cancelling a pending request preserves the last listing.
	auto verified = accounts_;
	for (const auto &key : keys)
		verified.remove(key);
	identify(keys, std::move(verified), std::move(done));
}

void TitleSession::identify(QStringList keys, QJsonObject verified, Reply done)
{
	if (keys.isEmpty()) {
		accounts_ = std::move(verified);
		done(accounts_);
		return;
	}
	const auto key = keys.takeFirst();
	const auto path = key == "youtube" ? "channels?part=snippet&mine=true" : "users";
	call(key, path, [this, key, keys, verified = std::move(verified), done](HttpResponse reply) mutable {
		const auto rows = json(reply).value(key == "youtube" ? "items" : "data").toArray();
		const auto row = rows.size() == 1 ? rows.first().toObject() : QJsonObject{};
		const auto id = row.value(key == "kick" ? "user_id" : "id").toVariant().toString();
		const auto name = key == "youtube" ? row.value("snippet").toObject().value("title")
						   : row.value(key == "kick" ? "name" : "display_name");
		incomplete_.remove(key);
		const bool valid = !id.trimmed().isEmpty() && !name.toString().simplified().isEmpty() &&
			(key != "kick" || (id.toULongLong() > 0 && QString::number(id.toULongLong()) == id));
		if (!valid && reply.isSuccess())
			incomplete_.insert(key);
		if (key == "kick")
			logInfo(QStringLiteral("Kick title account check: HTTP %1 verified=%2").arg(reply.statusCode).arg(valid));
		if (valid)
			verified.insert(key, QJsonObject{{"platform",key},{"status","connected"},{"accountId",id},
				{"channelId",id},{"displayName",name},{"capabilities",QJsonObject{{"broadcastManage",true}}}});
		identify(keys, std::move(verified), std::move(done));
	});
}

void TitleSession::broadcasts(Reply done)
{
	page(false, {}, 10, {}, std::move(done));
}

void TitleSession::page(bool active, QString cursor, int remaining, QJsonArray events, Reply done)
{
	if (!remaining || !accounts_.contains("youtube")) {
		done({});
		return;
	}
	QString path = "liveBroadcasts?part=snippet,status&broadcastType=all&maxResults=50&broadcastStatus=";
	path += active ? "active" : "upcoming";
	if (!cursor.isEmpty())
		path += "&pageToken=" + escape(cursor);
	call("youtube", path, [this, active, remaining, events, done](HttpResponse reply) mutable {
		const auto obj = json(reply);
		if (!obj.value("items").isArray()) {
			done({});
			return;
		}
		for (const auto &v : obj.value("items").toArray()) {
			const auto row = v.toObject();
			const auto snippet = row.value("snippet").toObject();
			const auto status = row.value("status").toObject();
			const auto life = status.value("lifeCycleStatus").toString();
			if (snippet.value("channelId") != accounts_.value("youtube").toObject().value("channelId") ||
			    (!editableBroadcast(life) && life != "liveStarting" && life != "testStarting"))
				continue;
			events.append(QJsonObject{{"id",row.value("id")},{"title",snippet.value("title")},
				{"scheduledStartTime",snippet.value("scheduledStartTime")},{"lifeCycleStatus",life},
				{"privacyStatus",status.value("privacyStatus")}});
		}
		const auto next = obj.value("nextPageToken").toString();
		if (!next.isEmpty())
			page(active, next, remaining - 1, events, done);
		else if (!active)
			page(true, {}, 10, events, done);
		else
			done({{"broadcasts",events},{"exactTitleTarget",true}});
	});
}

void TitleSession::categories(const QString &key, const QString &query, Reply done)
{
	const QString term = query.simplified();
	if (!accounts_.contains(key) || term.size() > 100 || (key != "youtube" && term.isEmpty())) {
		done({});
		return;
	}
	const QString path = key == "twitch" ? "search/categories?first=20&query=" + escape(term)
		: key == "kick" ? "categories?limit=100&name=" + escape(term)
		: QStringLiteral("videoCategories?part=snippet&regionCode=JP&hl=ja");
	call(key, path, [key, done](HttpResponse reply) {
		const bool yt = key == "youtube";
		const auto data = json(reply).value(yt ? "items" : "data");
		if (!data.isArray()) {
			done({});
			return;
		}
		QJsonArray options;
		QSet<QString> seen;
		for (const auto &value : data.toArray()) {
			const auto item = value.toObject();
			const auto snippet = item.value("snippet").toObject();
			if (yt && !snippet.value("assignable").toBool())
				continue;
			const auto id = item.value("id").toVariant().toString();
			const auto name = (yt ? snippet.value("title") : item.value("name")).toString().simplified();
			if (!categoryIdValid(id) || name.isEmpty() || name.size() > 100 || seen.contains(id))
				continue;
			seen.insert(id);
			options.append(QJsonObject{{"id", id}, {"name", name}});
			if (options.size() == 100)
				break;
		}
		done({{"options", options}});
	});
}

void TitleSession::twitchGame(const QString &id, Reply done)
{
	if (!categoryIdValid(id)) {
		done({});
		return;
	}
	call("twitch", "games?id=" + id, [id, done](HttpResponse reply) {
		const auto data = json(reply).value("data").toArray();
		const auto game = data.size() == 1 ? data.first().toObject() : QJsonObject{};
		const auto igdb = game.value("igdb_id").toString();
		done({{"game", game.value("id").toString() == id && categoryIdValid(igdb)}});
	});
}

void TitleSession::update(QJsonObject input, Reply done)
{
	QStringList keys;
	const auto expected = input.value("expectedAccounts").toObject();
	for (const auto &value : input.value("platforms").toArray()) {
		const auto key = value.toString();
		const auto id = accounts_.value(key).toObject().value("channelId").toString();
		if (keys.contains(key) || id.isEmpty() || expected.value(key).toObject().value("channelId") != id ||
		    expected.value(key).toObject().value("accountId") != id) {
			done({});
			return;
		}
		if (key == "youtube")
			keys.prepend(key);
		else
			keys.append(key);
	}
	const auto title = input.value("title").toString();
	const auto categories = input.value("categories").toObject();
	for (const auto &key : keys) {
		if ((categories.contains(key) && !categoryIdValid(categories.value(key).toString())) ||
		    (title.trimmed().isEmpty() && (!title.isEmpty() || !categories.contains(key)))) {
			done({});
			return;
		}
	}
	if (keys.isEmpty() || title.toUcs4().size() > 100 ||
	    (keys.contains("youtube") && (!validBroadcastId(input.value("youtubeBroadcastId").toString()) ||
					  title.contains('<') || title.contains('>')))) {
		done({});
		return;
	}
	completed_ = {};
	writeNext(input, keys, {}, std::move(done));
}

void TitleSession::confirm(const QString &key, const QJsonObject &input, int attempt, std::function<void(bool)> done)
{
	if (!grants_.contains(key) || (key == "youtube" && quotaLimited())) {
		done(false);
		return;
	}
	const auto channel = accounts_.value(key).toObject().value("channelId").toString();
	const auto event = input.value("youtubeBroadcastId").toString();
	const auto path = key == "twitch" ? "channels?broadcaster_id=" + escape(channel)
		: key == "kick" ? QStringLiteral("channels")
		: "videos?part=snippet&id=" + escape(event);
	call(key, path, [this, key, input, attempt, channel, event, done](HttpResponse reply) {
		const bool youtube = key == "youtube";
		const auto rows = json(reply).value(youtube ? "items" : "data").toArray();
		const auto row = rows.size() == 1 ? rows.first().toObject() : QJsonObject{};
		const auto snippet = row.value("snippet").toObject();
		const auto id = row.value(youtube ? "id" : key == "twitch" ? "broadcaster_id" : "broadcaster_user_id");
		const auto title = youtube ? snippet.value("title") : row.value(key == "twitch" ? "title" : "stream_title");
		const auto category = youtube ? snippet.value("categoryId")
			: key == "twitch" ? row.value("game_id") : row.value("category").toObject().value("id");
		const auto plain = [](const QString &text) {
			return text.normalized(QString::NormalizationForm_C).simplified();
		};
		const auto wantedTitle = input.value("title").toString();
		const auto wantedCategory = input.value("categories").toObject().value(key).toString();
		if (id.toVariant().toString() == (youtube ? event : channel) &&
		    (wantedTitle.isEmpty() || plain(title.toString()) == plain(wantedTitle)) &&
		    (wantedCategory.isEmpty() || category.toVariant().toString() == wantedCategory)) {
			done(true);
			return;
		}
		// The new values can take a moment to appear.
		if (attempt >= 3) {
			logWarning(QStringLiteral("Title update: %1 did not show the new values, HTTP %2").arg(key).arg(reply.statusCode));
			done(false);
			return;
		}
		later(retryStepMs_ * (attempt + 1), [this, key, input, attempt, done] {
			confirm(key, input, attempt + 1, done);
		});
	});
}

void TitleSession::writeNext(QJsonObject input, QStringList keys, QJsonArray results, Reply done)
{
	const auto title = input.value("title").toString();
	if (keys.isEmpty()) {
		done({{"title",title},{"results",results}});
		return;
	}
	// Recheck after every asynchronous step. Already sent requests retain their results.
	auto stop = [keys, results, title, done]() mutable {
		for (const auto &remaining : keys)
			results.append(QJsonObject{{"platform", remaining}, {"notSent", true}});
		done({{"title", title}, {"results", results}, {"contextChanged", true}});
	};
	if (writeGuard_ && !writeGuard_()) {
		stop();
		return;
	}
	const auto key = keys.takeFirst();
	const auto channel = accounts_.value(key).toObject().value("channelId").toString();
	const auto category = input.value("categories").toObject().value(key).toString();
	auto finish = [this, input, keys, results, done, key, category](HttpResponse reply) mutable {
		QJsonObject result{{"platform",key}};
		if (key == "youtube" && reply.statusCode == 412) {
			done({{"conflict", true}});
			return;
		}
		const bool rejected = reply.statusCode >= 400 && reply.statusCode < 500;
		bool applied = false;
		if (reply.isSuccess() && key == "youtube")
			applied = json(reply).value("id") == input.value("youtubeBroadcastId") &&
			    json(reply).value("snippet").toObject().value("title") ==
				(input.value("title").toString().isEmpty() ? input.value("previousTitle") : input.value("title")) &&
			    (category.isEmpty() || json(reply).value("snippet").toObject().value("categoryId") == category);
		auto next = [this, input, keys, results, done, result](std::optional<bool> ok, bool accepted = false) mutable {
			if (accepted)
				result.insert("accepted", true);
			if (ok)
				result.insert("ok", *ok);
			if (ok == true)
				result.insert("changed", true);
			results.append(result);
			completed_ = results;
			writeNext(input, keys, results, done);
		};
		if (applied || rejected) {
			next(applied);
			return;
		}
		// An accepted request can still leave the channel unchanged, and a lost
		// reply can still have been applied. Only the service itself can tell.
		// Kick can keep returning the old values after applying a change
		// (KickDevDocs issue 205), so its acceptance is the best evidence.
		if (key == "kick" && reply.isSuccess()) {
			logInfo(QStringLiteral("Title update: kick accepted the change, HTTP %1").arg(reply.statusCode));
			next(true, true);
			return;
		}
		confirm(key, input, 0, [next, key, status = reply.statusCode](bool matches) mutable {
			if (!matches)
				logWarning(QStringLiteral("Title update: %1 write returned HTTP %2, not confirmed").arg(key).arg(status));
			next(matches ? std::optional<bool>(true) : std::nullopt);
		});
	};
	if (key == "youtube") {
		const auto id = input.value("youtubeBroadcastId").toString();
		call(key, "videos?part=snippet,status&id=" + escape(id), [this, id, channel, input, title, category, finish, done, stop](HttpResponse r) mutable {
			if (writeGuard_ && !writeGuard_()) {
				stop();
				return;
			}
			const auto items = json(r).value("items").toArray();
			const auto video = items.size() == 1 ? items.first().toObject() : QJsonObject{};
			const auto tag = strongTag(video.value("etag").toString());
			if (!video.isEmpty() && tag.isEmpty()) {
				done({{"conflict", true}});
				return;
			}
			const auto source = video.value("snippet").toObject();
			const auto privacy = video.value("status").toObject().value("privacyStatus").toString();
			if ((privacy != "private" && privacy != "public" && privacy != "unlisted") ||
			    privacy != input.value("previousPrivacy").toString() ||
			    video.value("id") != id || source.value("channelId") != channel ||
			    source.value("title") != input.value("previousTitle") ||
			    source.value("categoryId").toString().isEmpty() || !source.value("description").isString()) {
				// YouTube is always first, so no destination has been written yet.
				done({{"notSent", true}});
				return;
			}
			QJsonObject snippet{{"title", title.isEmpty() ? source.value("title") : QJsonValue(title)}};
			for (const auto *field : {"categoryId","description","tags","defaultLanguage","defaultAudioLanguage"})
				if (source.contains(field))
					snippet.insert(field, source.value(field));
			if (!category.isEmpty())
				snippet.insert("categoryId", category);
			call("youtube", "videos?part=snippet", finish, "PUT", {{"id",id},{"snippet",snippet}}, tag);
		});
	} else {
		const bool twitch = key == "twitch";
		QJsonObject patch;
		if (!title.isEmpty())
			patch.insert(twitch ? "title" : "stream_title", title);
		if (!category.isEmpty()) {
			if (twitch)
				patch.insert("game_id", category);
			else
				patch.insert("category_id", category.toLongLong());
		}
		call(key, twitch ? "channels?broadcaster_id=" + escape(channel) : QStringLiteral("channels"),
		     finish, "PATCH", patch);
	}
}
} // namespace dsk
