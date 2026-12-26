#include "core/youtube-stream-options.hpp"

#include <QJsonArray>
#include <QJsonValue>
#include <QHash>
#include <QUrl>

namespace dsk {

namespace {

QString boundedText(const QJsonValue &value, int maximumLength)
{
	QString text = value.toString().trimmed();
	text.replace(QLatin1Char('\r'), QLatin1Char(' '));
	text.replace(QLatin1Char('\n'), QLatin1Char(' '));
	text.replace(QLatin1Char('\t'), QLatin1Char(' '));
	while (text.contains(QStringLiteral("  ")))
		text.replace(QStringLiteral("  "), QStringLiteral(" "));
	return text.left(maximumLength);
}

QString validRtmpUrl(const QJsonValue &value)
{
	const QString candidate = boundedText(value, 2048);
	const QUrl url(candidate, QUrl::StrictMode);
	const QString scheme = url.scheme().toLower();
	const QString host = url.host().toLower();
	if (!url.isValid() || !host.endsWith(QStringLiteral(".youtube.com")) || !url.userName().isEmpty() ||
	    !url.password().isEmpty() || (scheme != QStringLiteral("rtmp") && scheme != QStringLiteral("rtmps")))
		return {};
	return candidate;
}

} // namespace

YouTubeStreamPage parseYouTubeStreamPage(const QJsonObject &response)
{
	YouTubeStreamPage page;
	const auto next = response.value(QStringLiteral("nextPageToken"));
	page.nextPageToken = next.toString();
	page.complete = response.value(QStringLiteral("items")).isArray() &&
			(next.isUndefined() || (next.isString() && page.nextPageToken.size() <= 2048 &&
						page.nextPageToken == page.nextPageToken.trimmed()));

	QHash<QString, QString> seenKeys;
	const QJsonArray items = response.value(QStringLiteral("items")).toArray();
	for (const QJsonValue &value : items) {
		const QJsonObject item = value.toObject();
		const auto id = item.value(QStringLiteral("id")).toString().trimmed();
		const auto cdn = item.value(QStringLiteral("cdn")).toObject();
		const auto type = cdn.value(QStringLiteral("ingestionType")).toString().trimmed().toLower();
		const auto details = item.value(QStringLiteral("contentDetails"));
		const auto reusable = details.toObject().value(QStringLiteral("isReusable"));
		if (id.isEmpty() || id.size() > 256 || type.isEmpty() ||
		    (!details.isUndefined() && !details.isObject()) || (!reusable.isUndefined() && !reusable.isBool())) {
			page.complete = false;
			continue;
		}
		// Supported rows must be usable. A missing field is not evidence that
		// a previously selected stream has been deleted.
		if (type != QStringLiteral("rtmp") || !reusable.toBool(true))
			continue;

		const QJsonObject ingestion = cdn.value(QStringLiteral("ingestionInfo")).toObject();
		const auto streamKey = ingestion.value(QStringLiteral("streamName")).toString().trimmed();
		QString serverUrl = validRtmpUrl(ingestion.value(QStringLiteral("rtmpsIngestionAddress")));
		if (serverUrl.isEmpty())
			serverUrl = validRtmpUrl(ingestion.value(QStringLiteral("ingestionAddress")));
		if (serverUrl.isEmpty() || streamKey.isEmpty() || streamKey.size() > 512 ||
		    (seenKeys.contains(streamKey) && seenKeys.value(streamKey) != id)) {
			page.complete = false;
			continue;
		}
		if (seenKeys.contains(streamKey))
			continue;
		YouTubeStreamOption stream;
		stream.id = id;
		stream.title = boundedText(item.value(QStringLiteral("snippet")).toObject().value(QStringLiteral("title")), 128);
		if (stream.title.isEmpty())
			stream.title = QStringLiteral("YouTube stream");
		stream.serverUrl = serverUrl;
		stream.streamKey = streamKey;
		stream.status = boundedText(item.value(QStringLiteral("status")).toObject()
						.value(QStringLiteral("streamStatus")), 32);
		seenKeys.insert(streamKey, id);
		page.streams.push_back(std::move(stream));
	}
	return page;
}

QString youtubeStreamOptionLabel(const YouTubeStreamOption &stream)
{
	QString title = stream.title.trimmed();
	QString status = stream.status.trimmed();
	if (title.isEmpty() || (!stream.streamKey.isEmpty() && title.contains(stream.streamKey)))
		title = QStringLiteral("YouTube stream");
	if (!stream.streamKey.isEmpty() && status.contains(stream.streamKey))
		status.clear();
	return status.isEmpty() ? title : QStringLiteral("%1 (%2)").arg(title, status);
}

} // namespace dsk
