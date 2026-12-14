#include "core/youtube-broadcast-selector.hpp"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QVector>

namespace dsk {

namespace {

bool isTransitionableLifecycle(const QString &lifecycle)
{
	return lifecycle == QStringLiteral("ready") || lifecycle == QStringLiteral("testing") ||
	       lifecycle == QStringLiteral("testStarting") || lifecycle == QStringLiteral("liveStarting") ||
	       lifecycle == QStringLiteral("live");
}

QString streamKeyForBroadcast(const QJsonObject &broadcast,
			      const QHash<QString, QJsonObject> &streamsById)
{
	const QString streamId = broadcast.value(QStringLiteral("contentDetails"))
					 .toObject()
					 .value(QStringLiteral("boundStreamId"))
					 .toString();
	return streamsById.value(streamId)
		.value(QStringLiteral("cdn"))
		.toObject()
		.value(QStringLiteral("ingestionInfo"))
		.toObject()
		.value(QStringLiteral("streamName"))
		.toString()
		.trimmed();
}

YouTubeBroadcastSelection selectedBroadcastResult(
	const QJsonObject &selected,
	const QVector<QJsonObject> &eligibleBroadcasts,
	const QHash<QString, QJsonObject> &streamsById)
{
	const QString selectedKey = streamKeyForBroadcast(selected, streamsById);
	QVector<QJsonObject> sameStreamCandidates;
	for (const QJsonObject &candidate : eligibleBroadcasts) {
		if (candidate == selected ||
		    (!selectedKey.isEmpty() && streamKeyForBroadcast(candidate, streamsById) == selectedKey))
			sameStreamCandidates.push_back(candidate);
	}
	return {YouTubeBroadcastSelectionState::Selected, selected, sameStreamCandidates, selectedKey};
}

QByteArray approvalDigest(const QJsonObject &broadcast, const QString &streamKey)
{
	const auto id = broadcast.value(QStringLiteral("id")).toString();
	const auto details = broadcast.value(QStringLiteral("contentDetails")).toObject();
	const auto stream = details.value(QStringLiteral("boundStreamId")).toString();
	const auto visibility = broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString();
	const auto automatic = details.value(QStringLiteral("enableAutoStart"));
	if (id.isEmpty() || stream.isEmpty() || streamKey.isEmpty() ||
	    (visibility != QStringLiteral("private") && visibility != QStringLiteral("unlisted") && visibility != QStringLiteral("public")) ||
	    !automatic.isBool())
		return {};
	QCryptographicHash hash(QCryptographicHash::Sha256);
	hash.addData(QJsonDocument(QJsonArray{id, stream, visibility, automatic}).toJson(QJsonDocument::Compact));
	hash.addData(streamKey.toUtf8());
	return hash.result();
}

} // namespace

QHash<QString, QJsonObject> youtubeBroadcastStreamsById(const QJsonArray &streams)
{
	QHash<QString, QJsonObject> result;
	for (const auto &value : streams) {
		const auto stream = value.toObject();
		const auto id = stream.value(QStringLiteral("id")).toString();
		const auto previous = result.constFind(id);
		if (id.isEmpty() || id != id.trimmed() || (previous != result.cend() && previous.value() != stream))
			return {};
		result.insert(id, stream);
	}
	return result;
}

QJsonArray YouTubeBroadcastReview::offer(const QVector<QJsonObject> &candidates, const QHash<QString, QJsonObject> &streams,
					 const QString &targetStreamKey)
{
	offered_.clear();
	approved_.clear();
	automatic_.clear();
	QJsonArray choices;
	for (const auto &candidate : candidates) {
		const auto key = streamKeyForBroadcast(candidate, streams);
		const auto digest = approvalDigest(candidate, key);
		if (digest.isEmpty())
			continue;
		offered_.insert(candidate.value(QStringLiteral("id")).toString(), digest);
		// The dialog needs to warn about a key switch without receiving the key.
		auto choice = candidate;
		choice.insert(QStringLiteral("dskUsesTargetStream"), key == targetStreamKey.trimmed());
		choices.append(choice);
	}
	return choices;
}

bool YouTubeBroadcastReview::approve(const QString &id)
{
	const auto it = offered_.constFind(id);
	if (it == offered_.cend())
		return false;
	approved_ = it.value();
	offered_.clear();
	return true;
}

bool YouTubeBroadcastReview::rememberPrivate(const YouTubeBroadcastSelection &selection)
{
	automatic_.clear();
	if (confirmed() || selection.state != YouTubeBroadcastSelectionState::Selected ||
	    !youtubeBroadcastIsPrivate(selection.broadcast))
		return false;
	automatic_ = approvalDigest(selection.broadcast, selection.streamKey);
	return automaticallySelected();
}

bool YouTubeBroadcastReview::matches(const YouTubeBroadcastSelection &selection) const
{
	const auto &expected = confirmed() ? approved_ : automatic_;
	return !expected.isEmpty() && selection.state == YouTubeBroadcastSelectionState::Selected &&
	       expected == approvalDigest(selection.broadcast, selection.streamKey);
}

bool youtubeBroadcastIsPrivate(const QJsonObject &broadcast)
{
	return broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")) ==
	       QStringLiteral("private");
}

YouTubeBroadcastSelection selectYouTubeBroadcast(const QJsonArray &broadcasts,
						  const QHash<QString, QJsonObject> &streamsById,
						  const QString &targetStreamKey,
						  const QString &preferredBroadcastId,
						  YouTubeBroadcastSelectionMode mode, bool requireSelection)
{
	QVector<QJsonObject> activeBroadcasts;
	QVector<QJsonObject> matchingBroadcasts;
	const QString cleanKey = targetStreamKey.trimmed();
	QHash<QString, QJsonObject> seen;

	for (const QJsonValue &value : broadcasts) {
		const QJsonObject broadcast = value.toObject();
		const auto id = broadcast.value(QStringLiteral("id")).toString();
		// An event can move from upcoming to active while pages are being read.
		// Never use a stale copy if two replies disagree about the same event.
		const auto previous = seen.constFind(id);
		if (id.isEmpty() || (previous != seen.cend() && previous.value() != broadcast))
			return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, {}, {}};
		if (previous != seen.cend())
			continue;
		seen.insert(id, broadcast);
		const QString lifecycle = broadcast.value(QStringLiteral("status"))
						  .toObject()
						  .value(QStringLiteral("lifeCycleStatus"))
						  .toString();
		if (!isTransitionableLifecycle(lifecycle))
			continue;

		const QString streamId = broadcast.value(QStringLiteral("contentDetails"))
						 .toObject()
						 .value(QStringLiteral("boundStreamId"))
						 .toString();
		const QJsonObject stream = streamsById.value(streamId);
		const QString streamStatus = stream.value(QStringLiteral("status"))
						   .toObject()
						   .value(QStringLiteral("streamStatus"))
						   .toString();
		if (mode == YouTubeBroadcastSelectionMode::ActiveSignal &&
		    streamStatus != QStringLiteral("active"))
			continue;

		activeBroadcasts.push_back(broadcast);
		const QString streamName = stream.value(QStringLiteral("cdn"))
						 .toObject()
						 .value(QStringLiteral("ingestionInfo"))
						 .toObject()
						 .value(QStringLiteral("streamName"))
						 .toString();
		if (!cleanKey.isEmpty() && streamName == cleanKey)
			matchingBroadcasts.push_back(broadcast);
	}

	const QString cleanPreferredId = preferredBroadcastId.trimmed();
	if (mode == YouTubeBroadcastSelectionMode::Preflight) {
		if (!cleanPreferredId.isEmpty()) {
			for (const QJsonObject &broadcast : activeBroadcasts) {
				// Until the preferred binding is usable, keep all alternatives
				// for explicit review. Never substitute one automatically.
				if (broadcast.value(QStringLiteral("id")).toString() == cleanPreferredId &&
				    !streamKeyForBroadcast(broadcast, streamsById).isEmpty())
					return selectedBroadcastResult(broadcast, activeBroadcasts, streamsById);
			}
			return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, activeBroadcasts, {}};
		}
		if (activeBroadcasts.size() == 1) {
			// A lone result is not consent to switch keys or to start a public event.
			// Use the existing explicit-choice flow, and do not expose a key until confirmed.
			if (requireSelection || matchingBroadcasts.isEmpty() || !youtubeBroadcastIsPrivate(activeBroadcasts.first()))
				return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, activeBroadcasts, {}};
			return selectedBroadcastResult(activeBroadcasts.first(), activeBroadcasts, streamsById);
		}
		if (activeBroadcasts.size() > 1)
			return {YouTubeBroadcastSelectionState::MultipleActiveBroadcasts, {}, activeBroadcasts, {}};
		return {};
	}

	const QVector<QJsonObject> eligibleBroadcasts = cleanKey.isEmpty() ? activeBroadcasts : matchingBroadcasts;
	if (!cleanPreferredId.isEmpty()) {
		for (const QJsonObject &broadcast : eligibleBroadcasts) {
			if (broadcast.value(QStringLiteral("id")).toString() == cleanPreferredId)
				return selectedBroadcastResult(broadcast, eligibleBroadcasts, streamsById);
		}
		return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, eligibleBroadcasts, {}};
	}

	if (cleanKey.isEmpty()) {
		if (activeBroadcasts.size() == 1)
			return selectedBroadcastResult(activeBroadcasts.first(), activeBroadcasts, streamsById);
		if (activeBroadcasts.size() > 1)
			return {YouTubeBroadcastSelectionState::MultipleActiveBroadcasts, {}, activeBroadcasts, {}};
		return {};
	}

	if (matchingBroadcasts.size() == 1)
		return selectedBroadcastResult(matchingBroadcasts.first(), matchingBroadcasts, streamsById);
	if (matchingBroadcasts.size() > 1)
		return {YouTubeBroadcastSelectionState::MultipleStreamKeyMatches, {}, matchingBroadcasts, {}};
	if (!activeBroadcasts.isEmpty())
		return {YouTubeBroadcastSelectionState::NoStreamKeyMatch, {}, activeBroadcasts, {}};
	return {};
}

YouTubeBroadcastSelection selectYouTubeStartCandidate(
	const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streamsById,
	const QString &targetStreamKey, const QString &preparedId, const QString &viewerId, bool requireSelection)
{
	// Force enumeration before considering either application's preferred ID.
	const auto listing = selectYouTubeBroadcast(broadcasts, streamsById, targetStreamKey, {},
						    YouTubeBroadcastSelectionMode::Preflight, true);
	QVector<QJsonObject> usable;
	for (const auto &event : listing.candidates) {
		const auto key = streamKeyForBroadcast(event, streamsById);
		if (approvalDigest(event, key).isEmpty())
			continue;
		const YouTubeBroadcastSelection candidate{YouTubeBroadcastSelectionState::Selected, event, {}, key};
		if (youtubeStreamConflict(broadcasts, streamsById, candidate) == YouTubeStreamConflict::None)
			usable.push_back(event);
	}
	if (usable.isEmpty())
		return {listing.candidates.isEmpty() ? listing.state : YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable,
			{}, {}, {}};
	if (usable.size() > 1)
		return {YouTubeBroadcastSelectionState::MultipleActiveBroadcasts, {}, usable, {}};

	const auto &event = usable.first();
	const auto id = event.value(QStringLiteral("id")).toString();
	const bool prepared = id == preparedId;
	const bool viewer = id == viewerId;
	// Never silently follow an unrelated event during API propagation, or
	// switch credentials or audience based on the local Viewer hint alone.
	const bool missingViewer = !viewerId.isEmpty() && !viewer;
	const bool unrelated = !preparedId.isEmpty() && !prepared && !viewer;
	const bool changedKey = streamKeyForBroadcast(event, streamsById) != targetStreamKey.trimmed();
	if (requireSelection || missingViewer || unrelated || changedKey || (!prepared && !youtubeBroadcastIsPrivate(event)))
		return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, usable, {}};
	return selectedBroadcastResult(event, usable, streamsById);
}

YouTubeStreamConflict youtubeStreamConflict(const QJsonArray &broadcasts,
					    const QHash<QString, QJsonObject> &streamsById,
					    const YouTubeBroadcastSelection &selection)
{
	const auto selectedId = selection.broadcast.value(QStringLiteral("id")).toString();
	if (selectedId.isEmpty() || selection.streamKey.isEmpty())
		return YouTubeStreamConflict::Unverified;

	auto conflict = YouTubeStreamConflict::None;
	for (const auto &value : broadcasts) {
		const auto other = value.toObject();
		if (other.value(QStringLiteral("id")).toString() == selectedId)
			continue;
		const auto lifecycle = other.value(QStringLiteral("status")).toObject()
					       .value(QStringLiteral("lifeCycleStatus")).toString();
		const auto key = streamKeyForBroadcast(other, streamsById);
		if (key.isEmpty()) {
			// A new unbound event is normal. A live event with an unresolved
			// input is not proof that a different key is in use.
			if (lifecycle == QStringLiteral("live") || lifecycle == QStringLiteral("liveStarting"))
				conflict = YouTubeStreamConflict::Unverified;
			continue;
		}
		if (key != selection.streamKey)
			continue;
		// An already live event can receive the next frame even with Auto-start
		// disabled and the ingest signal temporarily inactive.
		if (lifecycle == QStringLiteral("live") || lifecycle == QStringLiteral("liveStarting"))
			return YouTubeStreamConflict::Live;
		if (lifecycle == QStringLiteral("complete") || lifecycle == QStringLiteral("revoked"))
			continue;
		const auto automatic = other.value(QStringLiteral("contentDetails")).toObject()
					       .value(QStringLiteral("enableAutoStart"));
		if ((!isTransitionableLifecycle(lifecycle) && lifecycle != QStringLiteral("created")) || !automatic.isBool())
			conflict = YouTubeStreamConflict::Unverified;
		else if (automatic.toBool() && conflict == YouTubeStreamConflict::None)
			conflict = YouTubeStreamConflict::AutoStart;
	}
	return conflict;
}

} // namespace dsk
