#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace dsk {

enum class YouTubeBroadcastSelectionState {
	NoActiveBroadcast,
	Selected,
	MultipleActiveBroadcasts,
	NoStreamKeyMatch,
	MultipleStreamKeyMatches,
	PreferredBroadcastUnavailable,
};

enum class YouTubeBroadcastSelectionMode {
	ActiveSignal,
	Preflight,
};

struct YouTubeBroadcastSelection {
	YouTubeBroadcastSelectionState state = YouTubeBroadcastSelectionState::NoActiveBroadcast;
	QJsonObject broadcast;
	QVector<QJsonObject> candidates;
	QString streamKey;
};

// A contradictory stream ID makes the whole lookup unusable for a start.
QHash<QString, QJsonObject> youtubeBroadcastStreamsById(const QJsonArray &streams);

bool canSkipYouTubeViewerBroadcastSelection(const YouTubeBroadcastSelection &selection, const QString &viewerId);

// Session-local consent. Keep only a digest of the fields that determine the
// destination, so a second lookup cannot authorize a different key or visibility.
class YouTubeBroadcastReview {
public:
	QJsonArray offer(const QVector<QJsonObject> &candidates, const QHash<QString, QJsonObject> &streams,
			 const QString &targetStreamKey);
	bool approve(const QString &id);
	void rememberUpdatedSelection(const YouTubeBroadcastSelection &selection);
	bool rememberAutomaticSelection(const YouTubeBroadcastSelection &selection);
	bool automaticallySelected() const { return !automatic_.isEmpty(); }
	bool confirmed() const { return !approved_.isEmpty(); }
	bool matches(const YouTubeBroadcastSelection &selection) const;

private:
	QHash<QString, QByteArray> offered_;
	QByteArray approved_;
	QByteArray automatic_;
};

YouTubeBroadcastSelection selectYouTubeBroadcast(const QJsonArray &broadcasts,
						  const QHash<QString, QJsonObject> &streamsById,
						  const QString &targetStreamKey,
						  const QString &preferredBroadcastId = {},
						  YouTubeBroadcastSelectionMode mode =
							  YouTubeBroadcastSelectionMode::ActiveSignal,
						  bool requireSelection = false);

struct YouTubeStartPolicy {
	bool studioManaged = false;
	QString verticalKey;
	bool verticalOnly = false;
	bool fixedHorizontal = false;

	bool conflictsWithObsKey(const QString &obsKey, const QString &selectedKey) const
	{
		return !obsKey.isEmpty() && (obsKey == selectedKey || obsKey == verticalKey);
	}
};

// Initial preflight only. A reviewed choice and an active signal stay bound to their exact ID.
YouTubeBroadcastSelection selectYouTubeStartCandidate(
	const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streamsById,
	const QString &targetStreamKey, const QString &preparedId, const QString &viewerId, bool requireSelection,
	const YouTubeStartPolicy &policy = {});

bool youtubeAutoStartInputIdle(const QJsonObject &broadcast, const QHash<QString, QJsonObject> &streamsById);

bool youtubeBroadcastIsPrivate(const QJsonObject &broadcast);

enum class YouTubeStreamConflict { None, AutoStart, Live, Unverified, WrongHorizontal, VerticalAutoStart, VerticalLive, WrongVertical, VerticalUnverified };

// Only non-secret fields, so a partial reply can still prove a specific change.
struct YouTubeApprovedSettings {
	QString id;
	QString streamId;
	QString privacy;
	bool automatic = false;
};

enum class YouTubeApprovalCheck { Incomplete, Verified, Changed, Ended };

YouTubeApprovedSettings youtubeApprovedSettingsFor(const QJsonObject &event);
YouTubeApprovalCheck checkYouTubeApproval(const QJsonArray &events, const YouTubeApprovedSettings &approved);

QByteArray youtubeBroadcastFingerprint(const YouTubeBroadcastSelection &selection);

YouTubeStreamConflict youtubeStartConflict(const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streams,
					   const YouTubeBroadcastSelection &selection, const QString &targetStreamKey,
					   const YouTubeStartPolicy &policy);

YouTubeStreamConflict youtubeSendingConflict(const QJsonArray &broadcasts, const QHash<QString, QJsonObject> &streams,
					    const QString &approvedId, const QString &sendingKey,
					    const YouTubeStartPolicy &policy);

// Inspect the original listing, including events that cannot be selected.
YouTubeStreamConflict youtubeStreamConflict(const QJsonArray &broadcasts,
					    const QHash<QString, QJsonObject> &streamsById,
					    const YouTubeBroadcastSelection &selection);

} // namespace dsk
