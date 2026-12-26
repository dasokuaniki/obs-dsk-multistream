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

bool knownPrivacy(const QString &value)
{
	return value == QStringLiteral("private") || value == QStringLiteral("unlisted") || value == QStringLiteral("public");
}

QByteArray approvalDigest(const QJsonObject &broadcast, const QString &streamKey)
{
	const auto id = broadcast.value(QStringLiteral("id")).toString();
	const auto details = broadcast.value(QStringLiteral("contentDetails")).toObject();
	const auto stream = details.value(QStringLiteral("boundStreamId")).toString();
	const auto visibility = broadcast.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString();
	const auto automatic = details.value(QStringLiteral("enableAutoStart"));
	if (id.isEmpty() || stream.isEmpty() || streamKey.isEmpty() ||
	    !knownPrivacy(visibility) ||
	    !automatic.isBool())
		return {};
	QCryptographicHash hash(QCryptographicHash::Sha256);
	hash.addData(QJsonDocument(QJsonArray{id, stream, visibility, automatic}).toJson(QJsonDocument::Compact));
	hash.addData(streamKey.toUtf8());
	return hash.result();
}

} // namespace

YouTubeApprovedSettings youtubeApprovedSettingsFor(const QJsonObject &event)
{
	const auto details = event.value(QStringLiteral("contentDetails")).toObject();
	return {event.value(QStringLiteral("id")).toString(),
		details.value(QStringLiteral("boundStreamId")).toString(),
		event.value(QStringLiteral("status")).toObject().value(QStringLiteral("privacyStatus")).toString(),
		details.value(QStringLiteral("enableAutoStart")).toBool()};
}

YouTubeApprovalCheck checkYouTubeApproval(const QJsonArray &events, const YouTubeApprovedSettings &approved)
{
	bool found = false;
	bool incomplete = false;
	bool changed = false;
	for (const auto &value : events) {
		const auto event = value.toObject();
		if (approved.id.isEmpty() || event.value(QStringLiteral("id")).toString() != approved.id)
			continue;
		found = true;
		const auto status = event.value(QStringLiteral("status")).toObject();
		const auto lifecycle = status.value(QStringLiteral("lifeCycleStatus")).toString();
		if (lifecycle == QStringLiteral("complete") || lifecycle == QStringLiteral("revoked"))
			return YouTubeApprovalCheck::Ended;

		const auto details = event.value(QStringLiteral("contentDetails")).toObject();
		const auto stream = details.value(QStringLiteral("boundStreamId")).toString();
		const auto privacy = status.value(QStringLiteral("privacyStatus")).toString();
		const auto automatic = details.value(QStringLiteral("enableAutoStart"));
		// A missing field is inconclusive, but must never hide a known change
		// in another field or a second copy from the active page.
		if ((!stream.isEmpty() && stream != approved.streamId) ||
		    (knownPrivacy(privacy) && privacy != approved.privacy) ||
		    (automatic.isBool() && automatic.toBool() != approved.automatic))
			changed = true;
		if (stream.isEmpty() || !knownPrivacy(privacy) || !automatic.isBool() || !isTransitionableLifecycle(lifecycle))
			incomplete = true;
	}
	if (changed)
		return YouTubeApprovalCheck::Changed;
	return found && !incomplete ? YouTubeApprovalCheck::Verified : YouTubeApprovalCheck::Incomplete;
}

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
		const auto id = candidate.value("id").toString();
		if (id.isEmpty())
			continue;
		auto choice = candidate;
		const auto lifecycle = candidate.value("status").toObject().value("lifeCycleStatus").toString();
		if (!choice.contains(QStringLiteral("dskBlockReason"))) {
			if (digest.isEmpty() || !isTransitionableLifecycle(lifecycle))
				choice.insert(QStringLiteral("dskBlockReason"), static_cast<int>(YouTubeStreamConflict::Unverified));
			else
				offered_.insert(id, digest);
		}
		// The dialog needs to warn about a key switch without receiving the key.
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

void YouTubeBroadcastReview::rememberUpdatedSelection(const YouTubeBroadcastSelection &selection)
{
	approved_ = approvalDigest(selection.broadcast, selection.streamKey);
}

bool canSkipYouTubeViewerBroadcastSelection(const YouTubeBroadcastSelection &selection, const QString &viewerId)
{
	return !viewerId.isEmpty() && selection.state == YouTubeBroadcastSelectionState::Selected &&
	       selection.candidates.size() == 1 && youtubeBroadcastIsPrivate(selection.broadcast) &&
	       selection.broadcast.value(QStringLiteral("id")).toString() == viewerId;
}

bool YouTubeBroadcastReview::rememberAutomaticSelection(const YouTubeBroadcastSelection &selection)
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

bool youtubeAutoStartInputIdle(const QJsonObject &broadcast, const QHash<QString, QJsonObject> &streamsById)
{
	const auto id = broadcast.value("contentDetails").toObject().value("boundStreamId").toString();
	const auto state = streamsById.value(id).value("status").toObject().value("streamStatus").toString();
	return !id.isEmpty() && (state == "inactive" || state == "ready");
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
		if (!isTransitionableLifecycle(lifecycle) && mode != YouTubeBroadcastSelectionMode::Preflight)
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
				const auto lifecycle = broadcast.value("status").toObject().value("lifeCycleStatus").toString();
				if (broadcast.value(QStringLiteral("id")).toString() == cleanPreferredId &&
				    isTransitionableLifecycle(lifecycle) &&
				    !streamKeyForBroadcast(broadcast, streamsById).isEmpty())
					return selectedBroadcastResult(broadcast, activeBroadcasts, streamsById);
			}
			return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, activeBroadcasts, {}};
		}
		if (activeBroadcasts.size() == 1) {
			// A lone result is not consent to switch keys or to start a public event.
			// Use the existing explicit-choice flow, and do not expose a key until confirmed.
			const auto &only = activeBroadcasts.first();
			const auto lifecycle = only.value("status").toObject().value("lifeCycleStatus").toString();
			if (requireSelection || !isTransitionableLifecycle(lifecycle) ||
			    matchingBroadcasts.isEmpty() || !youtubeBroadcastIsPrivate(only))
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

QByteArray youtubeBroadcastFingerprint(const YouTubeBroadcastSelection &selection)
{
	if (selection.state != YouTubeBroadcastSelectionState::Selected)
		return {};
	return approvalDigest(selection.broadcast, selection.streamKey);
}

YouTubeStreamConflict youtubeStartConflict(const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streams,
					   const YouTubeBroadcastSelection &selection, const QString &targetStreamKey,
					   const YouTubeStartPolicy &policy)
{
	if (policy.verticalOnly) {
		// A vertical-only event may expose the vertical input directly, or
		// expose the paired primary input while Studio manages the second one.
		if (policy.verticalKey.isEmpty() ||
		    (selection.streamKey != policy.verticalKey && selection.streamKey != targetStreamKey.trimmed()))
			return YouTubeStreamConflict::WrongVertical;
	} else {
		if ((policy.studioManaged || policy.fixedHorizontal) && selection.streamKey != targetStreamKey.trimmed())
			return YouTubeStreamConflict::WrongHorizontal;
		const auto horizontal = youtubeStreamConflict(broadcasts, streams, selection);
		if (horizontal != YouTubeStreamConflict::None || policy.verticalKey.isEmpty())
			return horizontal;
		if (policy.verticalKey == selection.streamKey)
			return YouTubeStreamConflict::WrongHorizontal;
	}

	// Studio owns the secondary binding. Check other API-visible broadcasts on that input too.
	auto vertical = selection;
	vertical.streamKey = policy.verticalKey;
	const auto conflict = youtubeStreamConflict(broadcasts, streams, vertical);
	if (conflict == YouTubeStreamConflict::AutoStart)
		return YouTubeStreamConflict::VerticalAutoStart;
	if (conflict == YouTubeStreamConflict::Live)
		return YouTubeStreamConflict::VerticalLive;
	if (conflict == YouTubeStreamConflict::Unverified)
		return YouTubeStreamConflict::VerticalUnverified;
	return conflict;
}

YouTubeStreamConflict youtubeSendingConflict(const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streams,
					    const QString &approvedId, const QString &sendingKey,
					    const YouTubeStartPolicy &policy)
{
	// The approved event can temporarily disappear from the API. Check the
	// actual ingest keys without choosing a replacement from the listing.
	YouTubeBroadcastSelection sending;
	sending.broadcast.insert(QStringLiteral("id"), approvedId);
	sending.streamKey = policy.verticalOnly ? policy.verticalKey : sendingKey.trimmed();
	return youtubeStartConflict(broadcasts, streams, sending, sendingKey, policy);
}

YouTubeBroadcastSelection selectYouTubeStartCandidate(
	const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streamsById,
	const QString &targetStreamKey, const QString &preparedId, const QString &viewerId, bool requireSelection,
	const YouTubeStartPolicy &policy)
{
	auto listing = selectYouTubeBroadcast(broadcasts, streamsById, targetStreamKey, {},
					      YouTubeBroadcastSelectionMode::Preflight, true);
	// Count every distinct event before filtering. A blocked sibling must never turn
	// an explicit choice into automatic consent to the remaining event.
	for (auto &event : listing.candidates) {
		const auto key = streamKeyForBroadcast(event, streamsById);
		const auto lifecycle = event.value(QStringLiteral("status")).toObject()
					       .value(QStringLiteral("lifeCycleStatus")).toString();
		const YouTubeBroadcastSelection candidate{YouTubeBroadcastSelectionState::Selected, event, {}, key};
		const auto reason = !isTransitionableLifecycle(lifecycle) || approvalDigest(event, key).isEmpty()
					    ? YouTubeStreamConflict::Unverified
					    : youtubeStartConflict(broadcasts, streamsById, candidate, targetStreamKey, policy);
		if (reason != YouTubeStreamConflict::None)
			event.insert(QStringLiteral("dskBlockReason"), static_cast<int>(reason));
	}
	if (listing.candidates.size() != 1 || listing.candidates.first().contains(QStringLiteral("dskBlockReason")))
		return listing;

	const auto &event = listing.candidates.first();
	const auto id = event.value(QStringLiteral("id")).toString();
	const bool prepared = id == preparedId;
	const bool viewer = id == viewerId;
	// Never silently follow an unrelated event during API propagation, or
	// switch credentials based on the local Viewer hint alone.
	const bool missingViewer = !viewerId.isEmpty() && !viewer;
	const bool unrelated = !preparedId.isEmpty() && !prepared && !viewer;
	const auto expectedKey = policy.verticalOnly ? policy.verticalKey : targetStreamKey.trimmed();
	const bool changedKey = streamKeyForBroadcast(event, streamsById) != expectedKey;
	if (requireSelection || missingViewer || unrelated || changedKey || (!prepared && !youtubeBroadcastIsPrivate(event)))
		return {YouTubeBroadcastSelectionState::PreferredBroadcastUnavailable, {}, listing.candidates, {}};
	return selectedBroadcastResult(event, listing.candidates, streamsById);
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
		if (lifecycle == QStringLiteral("complete") || lifecycle == QStringLiteral("revoked"))
			continue;
		const auto details = other.value(QStringLiteral("contentDetails")).toObject();
		const auto automatic = details.value(QStringLiteral("enableAutoStart"));
		const auto key = streamKeyForBroadcast(other, streamsById);
		const bool live = lifecycle == QStringLiteral("live") || lifecycle == QStringLiteral("liveStarting");
		if (key.isEmpty()) {
			// An unbound draft cannot receive video. A missing lookup for a bound
			// automatic event does not establish that its input is different.
			const bool bound = !details.value(QStringLiteral("boundStreamId")).toString().isEmpty();
			if (live || (bound && automatic.toBool(true)))
				conflict = YouTubeStreamConflict::Unverified;
			continue;
		}
		if (key != selection.streamKey)
			continue;
		// A live event can receive the next frame even with Auto-start disabled.
		if (live)
			return YouTubeStreamConflict::Live;
		if ((!isTransitionableLifecycle(lifecycle) && lifecycle != QStringLiteral("created")) || !automatic.isBool())
			conflict = YouTubeStreamConflict::Unverified;
		else if (automatic.toBool() && conflict == YouTubeStreamConflict::None)
			conflict = YouTubeStreamConflict::AutoStart;
	}
	return conflict;
}

} // namespace dsk
