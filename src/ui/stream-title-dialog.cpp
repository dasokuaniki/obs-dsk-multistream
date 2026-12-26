#include "ui/stream-title-dialog.hpp"
#include "core/title-session.hpp"
#include "core/title-access.hpp"
#include "ui/localized-text.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QGroupBox>
#include <QEvent>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QVBoxLayout>
#include <QTimer>
#include <QApplication>

#include <memory>

namespace dsk {
namespace {
const QMap<QString, QString> platforms{{"twitch", "Twitch"}, {"youtube", "YouTube"}, {"kick", "Kick"}};

QString quotaMessage()
{
	return localizedText("Titles.Quota", "YouTube API limit reached. Wait before retrying. YouTube requests are paused for one minute.");
}

QJsonObject identity(const QJsonObject &connections, const QString &key)
{
	const auto row = connections.value(key).toObject();
	const auto account = row.value("accountId").toString();
	const auto channel = row.value("channelId").toString();
	if (row.value("status") != QStringLiteral("connected") || row.value("platform") != key ||
	    !row.value("capabilities").toObject().value("broadcastManage").toBool() ||
	    (account.trimmed().isEmpty() && channel.trimmed().isEmpty()))
		return {};
	return {{"accountId", account}, {"channelId", channel}};
}

QStringList registrations(const QVector<OutputTarget> &targets)
{
	QStringList ids;
	for (const auto &target : targets) {
		if (target.authMode == TargetAuthMode::ManualRtmp)
			continue;
		ids << target.id << target.platformId << targetAuthModeToString(target.authMode) << target.authAccountName
		    << target.authCredentialRef << target.oauthRefreshTokenRef << target.oauthClientId << target.oauthClientSecretRef;
	}
	return ids;
}

QString eventLabel(const QJsonObject &event)
{
	const auto date = QDateTime::fromString(event.value("scheduledStartTime").toString(), Qt::ISODate);
	const auto privacy = event.value("privacyStatus").toString();
	const auto state = event.value("lifeCycleStatus").toString().toLower();
	QStringList parts;
	if (state == "live")
		parts << localizedText("Status.Live", "Live");
	else if (state == "teststarting")
		parts << localizedText("Titles.PreviewStarting", "Starting preview");
	else if (state == "testing")
		parts << localizedText("Titles.Preview", "Preview");
	else if (state == "livestarting")
		parts << localizedText("Status.Starting", "Starting");
	else if (state == "ready" || state == "created")
		parts << localizedText("Titles.Scheduled", "Scheduled");
	if (privacy == "private")
		parts << localizedText("Controls.Private", "Private");
	else if (privacy == "unlisted")
		parts << localizedText("Controls.Unlisted", "Unlisted");
	else if (privacy == "public")
		parts << localizedText("Controls.Public", "Public");
	if (date.isValid())
		parts << date.toLocalTime().toString("yyyy/MM/dd HH:mm");
	parts << event.value("title").toString().simplified().left(100) << event.value("id").toString();
	return parts.join(QStringLiteral(" · "));
}

TargetAuthMode authMode(const QString &key)
{
	return key == "youtube" ? TargetAuthMode::YouTubeOAuth
	     : key == "kick" ? TargetAuthMode::KickOAuth : TargetAuthMode::TwitchOAuth;
}

QString expiredMessage()
{
	return localizedText("Titles.Expired", "Connection expired. Reconnect in destination settings.");
}

QString unavailableMessage()
{
	return localizedText("Titles.Unavailable", "Could not verify the connection. Refresh accounts to retry.");
}

QString permissionMessage()
{
	return localizedText("Titles.Permission", "Permission required. Reconnect in destination settings and grant access.");
}

} // namespace

StreamTitleDialog::StreamTitleDialog(QWidget *parent, Targets targets, TitleAccess *access, Send send,
				     std::function<bool()> current)
	: QDialog(parent), targets_(std::move(targets)), current_(std::move(current)), access_(access)
{
	if (!send) {
		client_ = new HttpClient(this);
		send = [client = client_](HttpRequest req, HttpClient::Completion done) { client->send(std::move(req), std::move(done)); };
	}
	session_ = new TitleSession(this, std::move(send));
	session_->onWrite([this](const QString &key) {
		writing_ = key;
		setMessage(localizedText("Titles.Sending", "Updating…"));
		refresh();
	});
	deadline_.setObjectName("title-deadline");
	deadline_.setSingleShot(true);
	deadline_.setInterval(45000);
	deadline_.setTimerType(Qt::PreciseTimer);
	connect(&deadline_, &QTimer::timeout, this, [this] { stopOperation(true); });
	session_->setWriteGuard([this] { return contextValid(); });
	session_->onRenew([this](const QString &key, const QString &token, TitleSession::Renewed done) {
		if (!access_ || !used_.contains(key)) {
			done({}, {}, true);
			return;
		}
		const auto target = used_.value(key);
		access_->reject(target, token);
		access_->request(target, [done = std::move(done)](TitleToken result) {
			done(result.token, result.client, result.state == TitleToken::State::Reconnect);
		});
	});
	setWindowTitle(localizedText("Titles.Menu", "Stream titles and categories"));
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(16, 16, 16, 16);
	layout->setSpacing(10);

	auto *entry = new QHBoxLayout;
	auto *caption = new QLabel(localizedText("Titles.Caption", "Stream title"), this);
	auto font = caption->font();
	font.setBold(true);
	caption->setFont(font);
	entry->addWidget(caption);
	entry->addStretch();
	count_ = new QLabel(this);
	count_->setTextFormat(Qt::PlainText);
	entry->addWidget(count_);
	layout->addLayout(entry);

	title_ = new QLineEdit(this);
	title_->setObjectName("title-input");
	title_->setPlaceholderText(localizedText("Titles.Input", "New title (leave blank to keep)"));
	title_->setAccessibleName(title_->placeholderText());
	caption->setBuddy(title_);
	layout->addWidget(title_);
	connect(title_, &QLineEdit::textChanged, this, [this] { refresh(); });

	auto *destinations = new QGroupBox(localizedText("Titles.Destinations", "Update on"), this);
	auto *rows = new QVBoxLayout(destinations);
	rows->setSpacing(8);
	rows->setSizeConstraint(QLayout::SetMinimumSize);
	layout->addWidget(destinations);
	auto *grid = new QGridLayout;
	grid->setColumnStretch(1, 1);
	grid->setHorizontalSpacing(12);
	grid->setVerticalSpacing(8);
	rows->addLayout(grid);
	int row = 0;
	const QStringList order{"twitch", "kick", "youtube"};
	for (const QString &key : order) {
		auto *box = new QCheckBox(platforms.value(key), destinations);
		box->setObjectName("title-" + key);
		choices_.insert(key, box);
		grid->addWidget(box, row, 0);
		auto *name = new QLabel(destinations);
		name->setTextFormat(Qt::PlainText);
		name->setObjectName("title-name-" + key);
		name->setWordWrap(true);
		names_.insert(key, name);
		grid->addWidget(name, row, 1);
		auto *state = new QLabel(destinations);
		state->setTextFormat(Qt::PlainText);
		state->setObjectName("title-state-" + key);
		states_.insert(key, state);
		grid->addWidget(state, row++, 4, Qt::AlignCenter);
		connect(box, &QCheckBox::toggled, this, [this, key](bool checked) {
			if (key == "youtube") {
				broadcast_->setVisible(checked);
				if (!checked && broadcast_->count() == 1)
					broadcast_->clear();
				if (checked && !broadcast_->count())
					loadBroadcasts();
			}
			refresh();
		});
	}
	initGenres(destinations, grid);
	for (const QString &key : order) {
		auto *picker = new QComboBox(destinations);
		picker->setObjectName(key == "youtube" ? QStringLiteral("title-account") : "title-account-" + key);
		picker->setAccessibleName(localizedText("Titles.Account", "%1 account").arg(platforms.value(key)));
		picker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		pickers_.insert(key, picker);
		rows->addWidget(picker);
		connect(picker, &QComboBox::currentIndexChanged, this, [this] {
			if (!loading_)
				load();
		});
	}
	broadcast_ = new QComboBox(this);
	broadcast_->setObjectName("title-broadcast");
	broadcast_->setAccessibleName(localizedText("Titles.Event", "Select a YouTube broadcast"));
	broadcast_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	broadcast_->hide();
	rows->addWidget(broadcast_);
	connect(broadcast_, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
	status_ = new QLabel(this);
	status_->setTextFormat(Qt::PlainText);
	status_->setWordWrap(true);
	status_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	messages_ = new QScrollArea(this);
	messages_->setFrameShape(QFrame::NoFrame);
	messages_->setWidgetResizable(true);
	messages_->setWidget(status_);
	messages_->viewport()->setAutoFillBackground(false);
	status_->setAutoFillBackground(false);
	layout->addWidget(messages_, 1);
	layout->addStretch();
	auto *buttons = new QHBoxLayout;
	reload_ = new QPushButton(localizedText("Titles.Refresh", "Refresh accounts"), this);
	apply_ = new QPushButton(this);
	apply_->setObjectName("title-apply");
	reload_->setObjectName("title-refresh");
	status_->setObjectName("title-status");
	reload_->setAutoDefault(false);
	apply_->setAutoDefault(false);
	buttons->addWidget(reload_);
	buttons->addStretch();
	buttons->addWidget(apply_);
	layout->addLayout(buttons);
	confirmDelay_.setSingleShot(true);
	confirmDelay_.setTimerType(Qt::PreciseTimer);
	connect(&confirmDelay_, &QTimer::timeout, this, [this] { refresh(); });
	connect(reload_, &QPushButton::clicked, this, [this] {
		if (sending_)
			stopOperation(false);
		else if (pending_.isEmpty())
			load();
		else {
			confirmDelay_.stop();
			pending_ = {};
			setMessage({});
			refresh();
		}
	});
	connect(apply_, &QPushButton::clicked, this, [this] {
		if (pending_.isEmpty())
			review();
		else
			apply();
	});
	load();
	resize(qMax(640, minimumSizeHint().width()), minimumSizeHint().height());
	fitted_ = height();
}

// Follows the content in both directions and keeps any extra height the user added.
bool StreamTitleDialog::event(QEvent *event)
{
	const bool handled = QDialog::event(event);
	if (!fitted_ || isMaximized() || isFullScreen())
		return handled;
	if (event->type() == QEvent::Resize) {
		// Qt grows the window to a new minimum by itself. That is not the user's choice.
		if (height() == fitted_ || height() != minimumHeight())
			extra_ = qMax(0, height() - fitted_);
	} else if (event->type() == QEvent::LayoutRequest) {
		fitted_ = qMax(minimumSizeHint().height(), layout()->minimumHeightForWidth(width()));
		resize(width(), fitted_ + extra_);
	}
	return handled;
}

// Title and category share one row per destination, so both are changed in one pass.
void StreamTitleDialog::initGenres(QWidget *page, QGridLayout *grid)
{
	grid->setColumnStretch(2, 2);
	grid->setColumnStretch(3, 3);
	int row = 0;
	for (const auto &key : {QStringLiteral("twitch"), QStringLiteral("kick"), QStringLiteral("youtube")}) {
		auto *box = new QComboBox(page);
		genres_[key] = box;
		box->setObjectName("genre-" + key);
		box->setAccessibleName(platforms.value(key) + " " + localizedText("Titles.Genres", "Categories"));
		box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		box->setMinimumContentsLength(12);
		box->setMaxVisibleItems(10);
		if (key != "youtube") {
			auto *query = new QLineEdit(page);
			searches_[key] = query;
			query->setMaxLength(100);
			query->setClearButtonEnabled(true);
			query->setObjectName("genre-query-" + key);
			query->setPlaceholderText(localizedText("Titles.SearchGenre", "Search categories"));
			query->setAccessibleName(platforms.value(key) + " " + query->placeholderText());
			grid->addWidget(query, row, 2);
			auto *timer = new QTimer(this);
			delays_[key] = timer;
			timer->setSingleShot(true);
			timer->setInterval(400);
			connect(timer, &QTimer::timeout, this, [this, key, query] {
				searchGenre(key, query->text().simplified(), false);
			});
			connect(query, &QLineEdit::textChanged, this, [this, query, key, timer] {
				resetGenre(key);
				if (key == "twitch")
					linkGenres();
				if (!query->text().simplified().isEmpty()) {
					manual_.insert(key);
					timer->start();
				}
				refresh();
			});
		}
		grid->addWidget(box, row++, key == "youtube" ? 2 : 3, 1, key == "youtube" ? 2 : 1);
		resetGenre(key);
		connect(box, &QComboBox::activated, this, [this, key] {
			manual_.insert(key);
			automatic_.remove(key);
			if (key == "twitch")
				linkGenres();
			// A picked category means this destination should change.
			if (!genres_[key]->currentData().toString().isEmpty() && accounts_.contains(key))
				choices_[key]->setChecked(true);
			refresh();
		});
	}
	auto *reset = new QPushButton(localizedText("Titles.ResetGenre", "Clear selections"), page);
	resetGenres_ = reset;
	reset->setObjectName("genre-reset");
	reset->setAutoDefault(false);
	auto *hint = new QLabel(localizedText("Titles.LinkHint", "Choose a Twitch category to suggest matches for Kick and YouTube."), page);
	hint->setWordWrap(true);
	grid->addWidget(hint, row, 0, 1, 4);
	grid->addWidget(reset, row, 4, Qt::AlignRight | Qt::AlignTop);
	connect(reset, &QPushButton::clicked, this, [this] {
		for (auto *edit : searches_)
			edit->clear();
		resetGenre("twitch");
		resetGenre("kick");
		manual_.remove("youtube");
		automatic_.remove("youtube");
		genres_["youtube"]->setCurrentIndex(0);
		if (accounts_.contains("youtube") && genres_["youtube"]->count() == 1 &&
		    !activeLookups_.contains("youtube"))
			searchGenre("youtube", {}, false);
		refresh();
	});
}

void StreamTitleDialog::resetGenre(const QString &key)
{
	++searchesStarted_[key];
	if (delays_.contains(key))
		delays_[key]->stop();
	manual_.remove(key);
	automatic_.remove(key);
	auto *box = genres_[key];
	box->clear();
	box->addItem(localizedText("Titles.KeepGenre", "No change"));
	if (key == "twitch") {
		game_ = false;
		if (automatic_.remove("youtube"))
			genres_["youtube"]->setCurrentIndex(0);
		if (genres_.contains("kick") && !manual_.contains("kick"))
			resetGenre("kick");
	}
}

void StreamTitleDialog::finishLookup(const QString &key)
{
	activeLookups_.remove(key);
	auto next = latestLookup_.take(key);
	if (!session_->authorized(key)) {
		resetGenre(key);
		accounts_.remove(key);
		names_[key]->setText(registeredNames_.value(key));
		choices_[key]->setChecked(false);
		showConnectionIssues();
	} else if (next && contextValid()) {
		next();
	}
	refresh();
}

void StreamTitleDialog::searchGenre(const QString &key, const QString &query, bool linked)
{
	if (!accounts_.contains(key) || !contextValid() || loading_ || !pending_.isEmpty()) {
		refresh();
		return;
	}
	auto *box = genres_[key];
	const auto revision = ++searchesStarted_[key];
	// Keep one in-flight request and only the newest waiting search per service.
	if (activeLookups_.contains(key)) {
		latestLookup_[key] = [this, key, query, linked, revision] {
			if (revision == searchesStarted_[key])
				searchGenre(key, query, linked);
		};
		return;
	}
	activeLookups_.insert(key);
	box->setItemText(0, localizedText("Titles.SearchingGenre", "Searching…"));
	refresh();
	session_->categories(key, query, [this, key, query, linked, revision, box](QJsonObject result) {
		if (revision == searchesStarted_[key] && contextValid() && session_->authorized(key)) {
			const auto options = result.value("options").toArray();
			const auto normalize = [](const QString &name) {
				return name.normalized(QString::NormalizationForm_KC).simplified().toCaseFolded();
			};
			int match = 0;
			int matches = 0;
			box->clear();
			box->addItem(!result.contains("options") ? localizedText("Titles.GenreFailed", "Search failed")
				: options.isEmpty() ? localizedText("Titles.NoGenre", "No matches")
				: localizedText("Titles.KeepGenre", "No change"));
			for (const auto &value : options) {
				const auto option = value.toObject();
				const auto name = option.value("name").toString();
				box->addItem(name, option.value("id").toString());
				if (linked && normalize(name) == normalize(query)) {
					match = box->count() - 1;
					++matches;
				}
			}
			if (matches == 1 && !manual_.contains(key)) {
				box->setCurrentIndex(match);
				automatic_.insert(key);
			}
			if (key == "youtube")
				suggestGame();
			if (key != "youtube" && box->count() > 1 && !linked && searches_[key]->hasFocus())
				box->showPopup();
		}
		finishLookup(key);
	});
}

void StreamTitleDialog::suggestGame()
{
	auto *box = genres_["youtube"];
	const int index = box->findData(QStringLiteral("20"));
	if (game_ && index > 0 && !manual_.contains("youtube")) {
		box->setCurrentIndex(index);
		automatic_.insert("youtube");
	}
}

void StreamTitleDialog::linkGenres()
{
	game_ = false;
	if (!manual_.contains("kick"))
		resetGenre("kick");
	if (automatic_.remove("youtube"))
		genres_["youtube"]->setCurrentIndex(0);
	const auto id = genres_["twitch"]->currentData().toString();
	const auto revision = ++searchesStarted_["twitch"];
	if (id.isEmpty())
		return;
	if (activeLookups_.contains("twitch")) {
		latestLookup_["twitch"] = [this, revision] {
			if (revision == searchesStarted_["twitch"])
				linkGenres();
		};
		return;
	}
	if (accounts_.contains("kick") && !manual_.contains("kick"))
		searchGenre("kick", genres_["twitch"]->currentText(), true);
	if (!accounts_.contains("youtube") || manual_.contains("youtube"))
		return;
	activeLookups_.insert("twitch");
	refresh();
	session_->twitchGame(id, [this, revision](QJsonObject result) {
		if (revision == searchesStarted_["twitch"] && contextValid()) {
			game_ = result.value("game").toBool();
			suggestGame();
		}
		finishLookup("twitch");
	});
}

void StreamTitleDialog::setMessage(const QString &text)
{
	status_->setText(text);
	messages_->setVisible(!text.isEmpty());
	if (text.isEmpty())
		return;
	const int available = qMax(1, width() - layout()->contentsMargins().left() - layout()->contentsMargins().right());
	const int height = qMax(status_->fontMetrics().lineSpacing(), status_->heightForWidth(available));
	messages_->setMinimumHeight(qMin(height + 4, screen()->availableGeometry().height() / 3));
	messages_->verticalScrollBar()->setValue(0);
}

// Uses the first destination of the account whose saved connection still works.
void StreamTitleDialog::connectSaved(const QString &key, QVector<OutputTarget> candidates, bool retry, quint64 load,
				     std::function<void()> done)
{
	if (candidates.isEmpty() || !access_) {
		links_[key] = retry || !access_ ? Link::Retry : Link::Reconnect;
		done();
		return;
	}
	const auto target = candidates.takeFirst();
	access_->request(target, [self = QPointer<StreamTitleDialog>(this), key, candidates, retry, load, target,
				  done = std::move(done)](TitleToken result) {
		if (!self || load != self->loads_)
			return;
		if (result.state != TitleToken::State::Ready) {
			self->connectSaved(key, candidates, retry || result.state == TitleToken::State::Retry, load, done);
			return;
		}
		self->links_[key] = Link::Ready;
		self->used_[key] = target;
		self->session_->authorize(key, result.token, result.client);
		done();
	});
}

bool StreamTitleDialog::contextValid() const
{
	return (!current_ || current_()) && targets_ && registrations(targets_()) == registrations_;
}

void StreamTitleDialog::clearContext()
{
	++loads_;
	session_->clear();
	registeredNames_.clear();
	links_.clear();
	used_.clear();
	for (auto *name : names_)
		name->clear();
	for (auto *picker : pickers_) {
		const QSignalBlocker block(picker);
		picker->clear();
		picker->hide();
	}
}

void StreamTitleDialog::discardContext()
{
	clearContext();
	loading_ = false;
	invalidateReview(localizedText("Titles.ContextChanged", "Destinations or profile changed. Reopen this window."));
}

void StreamTitleDialog::load()
{
	if (current_ && !current_()) {
		discardContext();
		return;
	}
	const auto revision = ++loads_;
	loading_ = true;
	accounts_ = {};
	for (auto *box : choices_)
		box->setChecked(false);
	broadcast_->clear();
	setMessage(localizedText("Titles.Check", "Checking accounts…"));
	const auto targets = targets_ ? targets_() : QVector<OutputTarget>{};
	registrations_ = registrations(targets);
	session_->clear();
	links_.clear();
	used_.clear();

	QMap<QString, QVector<OutputTarget>> chosen;
	for (const auto &key : platforms.keys()) {
		// Destinations of the same Twitch or Kick account are interchangeable. YouTube
		// registrations do not carry a channel identity, so each one is offered.
		QStringList order;
		QMap<QString, QVector<OutputTarget>> accounts;
		QSet<QString> names;
		bool registered = false;
		for (const auto &target : targets) {
			if (target.authMode != authMode(key) || target.id.isEmpty())
				continue;
			const auto account = target.authAccountName.simplified();
			if (key != "youtube" && !account.isEmpty())
				names.insert(account);
			registered = registered || !account.isEmpty();
			if (!TitleAccess::connected(target))
				continue;
			const auto group = key == "youtube" || account.isEmpty() ? "id:" + target.id : "name:" + account.toCaseFolded();
			if (!accounts.contains(group))
				order.append(group);
			accounts[group].append(target);
		}
		registeredNames_[key] = names.size() == 1 ? names.constBegin()->left(100) : QString();
		names_[key]->setText(registeredNames_.value(key));

		auto *picker = pickers_.value(key);
		const auto previous = picker->currentData().toString();
		picker->clear();
		for (const auto &group : std::as_const(order)) {
			const auto &target = accounts[group].constFirst();
			const auto account = target.authAccountName.simplified();
			auto label = target.name.simplified();
			if (!account.isEmpty() && account != label)
				label += QStringLiteral(" · ") + account;
			// The number is for display only. Always select by the stored target ID.
			picker->addItem(QString::number(picker->count() + 1) + QStringLiteral(". ") + label, target.id);
		}
		if (picker->count() > 1) {
			picker->insertItem(0, localizedText("Titles.ChooseAccount", "Choose a %1 account").arg(platforms.value(key)), QString());
			picker->setCurrentIndex(qMax(0, picker->findData(previous)));
		}
		picker->setVisible(picker->count() > 1);

		const auto selected = picker->currentData().toString();
		if (order.isEmpty())
			links_[key] = registered ? Link::NoToken : Link::None;
		else if (selected.isEmpty())
			links_[key] = Link::Unselected;
		else if (key == "youtube" && session_->quotaLimited())
			links_[key] = Link::Retry;
		else
			for (const auto &group : std::as_const(order))
				if (accounts[group].constFirst().id == selected)
					chosen.insert(key, accounts[group]);
	}
	refresh();

	auto waiting = std::make_shared<int>(chosen.size() + 1);
	auto done = [this, waiting] {
		if (--*waiting)
			return;
		if (!contextValid()) {
			discardContext();
			return;
		}
		session_->connections([this](QJsonObject rows) { displayAccounts(rows); });
	};
	for (auto it = chosen.cbegin(); it != chosen.cend(); ++it)
		connectSaved(it.key(), it.value(), false, revision, done);
	done();
}

void StreamTitleDialog::displayAccounts(QJsonObject connections)
{
	if (!contextValid()) {
		discardContext();
		return;
	}
	for (auto it = choices_.begin(); it != choices_.end(); ++it) {
		const auto key = it.key();
		const auto account = identity(connections, key);
		if (account.isEmpty() || accounts_.value(key).toObject() != account) {
			resetGenre(key);
			if (searches_.contains(key)) {
				const QSignalBlocker blocker(searches_[key]);
				searches_[key]->clear();
			}
			it.value()->setChecked(false);
			if (key == "youtube")
				broadcast_->clear();
		}
		if (account.isEmpty()) {
			accounts_.remove(key);
			names_[key]->setText(registeredNames_.value(key));
		} else {
			accounts_.insert(key, account);
			names_[key]->setText(connections.value(key).toObject().value("displayName").toString().simplified().left(100));
		}
	}
	loading_ = false;
	showConnectionIssues();
	if (accounts_.contains("youtube") && genres_["youtube"]->count() == 1)
		searchGenre("youtube", {}, false);
	linkGenres();
	refresh();
}

QString StreamTitleDialog::connectionIssue(const QString &key) const
{
	if (key == "youtube" && session_->quotaLimited())
		return links_.value(key) == Link::None ? QString() : quotaMessage();
	const auto link = links_.value(key, Link::None);
	QString issue;
	if (session_->permissionDenied(key))
		issue = permissionMessage();
	else if (session_->sessionExpired(key) || link == Link::Reconnect)
		issue = expiredMessage();
	else if (link == Link::NoToken)
		issue = localizedText("Titles.ReconnectOnce", "Reconnect once in destination settings to change titles.");
	else if (session_->identityIncomplete(key))
		issue = localizedText("Titles.Identity", "Account details are incomplete. Refresh accounts to retry.");
	else if (session_->authorized(key) || link == Link::Retry)
		issue = unavailableMessage();
	return issue.isEmpty() ? QString() : platforms.value(key) + "  ·  " + issue;
}

QString StreamTitleDialog::stateText(const QString &key) const
{
	if (accounts_.contains(key))
		return localizedText("Titles.Connected", "Connected");
	const auto link = links_.value(key, Link::None);
	if (loading_ || link == Link::Unselected)
		return {};
	if (session_->permissionDenied(key) || session_->sessionExpired(key) || link == Link::Reconnect || link == Link::NoToken)
		return localizedText("Titles.NeedsReconnect", "Reconnect needed");
	return link == Link::None ? localizedText("Titles.NotConnected", "Not connected")
				  : localizedText("Titles.NotVerified", "Not verified");
}

void StreamTitleDialog::showConnectionIssues(const QString &broadcastMessage)
{
	QStringList issues;
	bool any = !accounts_.isEmpty();
	for (const auto &key : platforms.keys()) {
		any = any || links_.value(key, Link::None) != Link::None;
		if (key == "youtube" && !session_->quotaLimited() && !broadcastMessage.isEmpty()) {
			issues << broadcastMessage;
			continue;
		}
		if (!accounts_.contains(key) || (key == "youtube" && session_->quotaLimited())) {
			const auto issue = connectionIssue(key);
			if (!issue.isEmpty())
				issues << issue;
		}
	}
	if (!any)
		issues << localizedText("Titles.NoAccounts", "Connect Twitch, Kick or YouTube in destination settings to change titles here.");
	setMessage(issues.join('\n'));
}

void StreamTitleDialog::loadBroadcasts()
{
	if (!contextValid()) {
		discardContext();
		return;
	}
	loading_ = true;
	startDeadline();
	setMessage(localizedText("Titles.Loading", "Loading YouTube broadcasts…"));
	refresh();
	session_->broadcasts([this](QJsonObject reply) {
		stopDeadline();
		if (!contextValid()) {
			discardContext();
			return;
		}
		if (!reply.value("exactTitleTarget").toBool()) {
			loading_ = false;
			choices_.value("youtube")->setChecked(false);
			showConnectionIssues(session_->permissionDenied("youtube") ? permissionMessage()
				   : session_->authorized("youtube")
					   ? localizedText("Titles.ListFailed", "Could not load YouTube broadcasts. Try again later.")
					   : expiredMessage());
			refresh();
			return;
		}
		broadcast_->addItem(broadcast_->accessibleName());
		auto *model = qobject_cast<QStandardItemModel *>(broadcast_->model());
		QMap<QString, int> rows;
		bool starting = false;
		for (const auto &item : reply.value("broadcasts").toArray()) {
			const auto event = item.toObject();
			const auto id = event.value("id").toString();
			if (!TitleSession::validBroadcastId(id))
				continue;
			const bool editable = TitleSession::editableBroadcast(event.value("lifeCycleStatus").toString());
			// The same ID may change state between upcoming and active pages.
			// A transitional state takes precedence over an earlier editable row.
			if (!rows.contains(id)) {
				rows.insert(id, broadcast_->count());
				broadcast_->addItem(eventLabel(event), id);
			} else if (editable) {
				continue;
			}
			const int row = rows.value(id);
			broadcast_->setItemData(row, event, Qt::UserRole + 1);
			if (!editable) {
				starting = true;
				broadcast_->setItemText(row, eventLabel(event));
				if (model && model->item(row))
					model->item(row)->setFlags(Qt::NoItemFlags);
			}
		}
		loading_ = false;
		QString message;
		if (rows.isEmpty())
			message = localizedText("Titles.NoEvent", "No scheduled or active broadcasts found.");
		else if (starting)
			message = localizedText("Titles.StartingHint", "Starting broadcasts cannot be edited yet. Refresh accounts after startup.");
		showConnectionIssues(message);
		refresh();
	});
}

QJsonObject StreamTitleDialog::selection() const
{
	const auto title = title_->text().simplified();
	if (title.toUcs4().size() > 100)
		return {};
	for (const auto ch : title)
		if (ch.category() == QChar::Other_Control)
			return {};
	QJsonArray selected;
	QJsonObject expected, categories;
	for (auto it = choices_.begin(); it != choices_.end(); ++it) {
		if (!it.value()->isChecked() || !accounts_.contains(it.key()))
			continue;
		const auto id = genres_.value(it.key())->currentData().toString();
		if (!id.isEmpty())
			categories.insert(it.key(), id);
		else if (title.isEmpty())
			return {};
		selected.append(it.key());
		expected.insert(it.key(), accounts_.value(it.key()));
	}
	if (selected.isEmpty())
		return {};
	QJsonObject payload{{"title", title}, {"platforms", selected}, {"expectedAccounts", expected}, {"categories", categories}};
	if (expected.contains("youtube")) {
		const auto event = broadcast_->currentData(Qt::UserRole + 1).toJsonObject();
		if (!TitleSession::editableBroadcast(event.value("lifeCycleStatus").toString()) ||
		    broadcast_->currentIndex() <= 0 || title.contains('<') || title.contains('>'))
			return {};
		payload.insert("youtubeBroadcastId", broadcast_->currentData().toString());
	}
	return payload;
}

void StreamTitleDialog::refresh()
{
	const bool reviewing = !pending_.isEmpty();
	const bool searching = !activeLookups_.isEmpty() || delays_["twitch"]->isActive() || delays_["kick"]->isActive();
	const bool editable = !loading_ && !reviewing && !searching;
	for (const auto &key : genres_.keys()) {
		const bool connected = accounts_.contains(key) && session_->authorized(key);
		genres_[key]->setEnabled(connected && !loading_ && !reviewing);
		if (searches_.contains(key))
			searches_[key]->setEnabled(connected && !loading_ && !reviewing);
	}
	for (auto *picker : pickers_)
		picker->setEnabled(editable);
	for (auto it = states_.begin(); it != states_.end(); ++it) {
		const auto key = it.key();
		if (!session_->authorized(key) && accounts_.contains(key)) {
			resetGenre(key);
			accounts_.remove(key);
			names_[key]->setText(registeredNames_.value(key));
			choices_[key]->setChecked(false);
			if (key == "youtube")
				broadcast_->clear();
		}
		const auto text = stateText(key);
		it.value()->setText(text);
		it.value()->setVisible(!text.isEmpty());
	}
	title_->setEnabled(!loading_ && !reviewing);
	resetGenres_->setEnabled(!loading_ && !reviewing);
	for (auto it = choices_.begin(); it != choices_.end(); ++it)
		it.value()->setEnabled(editable && accounts_.contains(it.key()));
	broadcast_->setEnabled(editable && broadcast_->count() > 1);
	const auto text = title_->text().simplified();
	const bool invalid = choices_.value("youtube")->isChecked() && (text.contains('<') || text.contains('>'));
	count_->setText(invalid ? localizedText("Titles.Angles", "Remove < and > for YouTube")
				: QString::number(text.toUcs4().size()) + "/100");
	apply_->setEnabled(!searching && !loading_ && !sending_ && !confirmDelay_.isActive() && (reviewing || !selection().isEmpty()));
	apply_->setText(reviewing ? localizedText("Titles.Apply", "Apply changes") : localizedText("Titles.Review", "Review changes"));
	if (sending_) {
		reload_->setEnabled(writing_.isEmpty());
		reload_->setText(localizedText("Titles.Cancel", "Cancel"));
		return;
	}
	reload_->setEnabled(!loading_ && !searching);
	reload_->setText(reviewing ? localizedText("Titles.Back", "Back") : localizedText("Titles.Refresh", "Refresh accounts"));
}

void StreamTitleDialog::review()
{
	if (!contextValid()) {
		discardContext();
		return;
	}
	pending_ = selection();
	if (pending_.isEmpty())
		return;
	QStringList lines{localizedText("Titles.Confirm", "Apply these changes?")};
	if (!pending_.value("title").toString().isEmpty())
		lines << pending_.value("title").toString();
	for (const auto &value : pending_.value("platforms").toArray()) {
		const auto key = value.toString();
		lines << platforms.value(key) + "  ·  " + names_.value(key)->text() + "  (" +
			 accounts_.value(key).toObject().value("channelId").toString() + ")";
		if (pending_.value("categories").toObject().contains(key))
			lines.last() += "  →  " + genres_.value(key)->currentText();
	}
	if (pending_.contains("youtubeBroadcastId"))
		lines << broadcast_->currentText();
	setMessage(lines.join('\n'));
	// Back and a second review must invalidate the first review's timer.
	confirmDelay_.start(QApplication::doubleClickInterval());
	refresh();
}

void StreamTitleDialog::invalidateReview(const QString &message)
{
	stopDeadline();
	writing_.clear();
	sending_ = false;
	pending_ = {};
	for (auto *box : choices_)
		box->setChecked(false);
	broadcast_->clear();
	setMessage(message);
	refresh();
}

void StreamTitleDialog::apply()
{
	if (sending_ || pending_.isEmpty() || confirmDelay_.isActive())
		return;
	if (!contextValid()) {
		discardContext();
		return;
	}
	sending_ = true;
	startDeadline();
	setMessage(localizedText("Titles.Checking", "Verifying destinations before sending…"));
	refresh();
	session_->verify(pending_.value("expectedAccounts").toObject().keys(), [this](QJsonObject connections) {
		if (!contextValid()) {
			discardContext();
			return;
		}
		const auto expected = pending_.value("expectedAccounts").toObject();
		QStringList issues;
		for (auto it = expected.begin(); it != expected.end(); ++it) {
			const auto key = it.key();
			const auto account = identity(connections, key);
			if (account == it.value().toObject())
				continue;
			resetGenre(key);
			accounts_.remove(key);
			names_[key]->setText(registeredNames_.value(key));
			if (!account.isEmpty()) {
				session_->authorize(key, {}, {});
				issues << platforms.value(key) + "  ·  " +
					localizedText("Titles.AccountChanged", "Account changed. Refresh accounts.");
			} else {
				const auto issue = connectionIssue(key);
				issues << (issue.isEmpty() ? platforms.value(key) + "  ·  " + unavailableMessage() : issue);
			}
		}
		if (!issues.isEmpty()) {
			issues.prepend(localizedText("Titles.NoneSent", "Nothing sent."));
			invalidateReview(issues.join('\n'));
			return;
		}
		if (pending_.contains("youtubeBroadcastId"))
			verifyBroadcast();
		else
			submit();
	});
}

void StreamTitleDialog::verifyBroadcast()
{
	const auto selected = broadcast_->currentData(Qt::UserRole + 1).toJsonObject();
	session_->broadcasts([this, selected](QJsonObject reply) {
		if (!contextValid()) {
			discardContext();
			return;
		}
		if (session_->quotaLimited()) {
			invalidateReview(quotaMessage() + " " + localizedText("Titles.NotSent", "Not sent"));
			return;
		}
		if (session_->permissionDenied("youtube")) {
			invalidateReview(localizedText("Titles.PermissionUnsent", "Permission required. Nothing sent. Reconnect in destination settings."));
			return;
		}
		if (!session_->authorized("youtube")) {
			invalidateReview(localizedText("Titles.ExpiredUnsent", "Connection expired. Nothing sent. Reconnect in destination settings."));
			return;
		}
		const auto id = pending_.value("youtubeBroadcastId");
		int matches = 0;
		for (const auto &row : reply.value("broadcasts").toArray()) {
			const auto event = row.toObject();
			if (event.value("id") != id)
				continue;
			if (!TitleSession::editableBroadcast(event.value("lifeCycleStatus").toString())) {
				matches = -1;
				break;
			}
			++matches;
			for (const auto *field : {"title", "privacyStatus", "lifeCycleStatus", "scheduledStartTime"}) {
				if (event.value(field) != selected.value(field)) {
					matches = -1;
					break;
				}
			}
			if (matches < 0)
				break;
		}
		if (!reply.value("exactTitleTarget").toBool() || matches != 1 || selected.value("id") != id) {
			invalidateReview(localizedText("Titles.EventChanged", "Broadcast changed or unavailable. Nothing sent. Refresh and select again."));
			return;
		}
		submit();
	});
}

void StreamTitleDialog::submit()
{
	auto input = pending_;
	const auto event = broadcast_->currentData(Qt::UserRole + 1).toJsonObject();
	input.insert("previousTitle", event.value("title"));
	input.insert("previousPrivacy", event.value("privacyStatus"));
	session_->update(input, [this](QJsonObject reply) { showResults(reply); });
}

void StreamTitleDialog::showResults(const QJsonObject &reply)
{
	if (reply.value("conflict").toBool()) {
		invalidateReview(localizedText("Titles.Conflict", "YouTube video changed or its version could not be verified. No titles updated. Refresh and try again."));
		return;
	}
	if (reply.isEmpty()) {
		invalidateReview(localizedText("Titles.Changed", "Account verification failed. Nothing sent. Refresh and select again."));
		return;
	}
	if (reply.value("notSent").toBool()) {
		invalidateReview(session_->quotaLimited() ? quotaMessage() + " " + localizedText("Titles.NotSent", "Not sent")
				 : session_->permissionDenied("youtube") ? localizedText("Titles.PermissionUnsent", "Permission required. Nothing sent. Reconnect in destination settings.")
				 : session_->authorized("youtube")
				 ? localizedText("Titles.EventChanged", "Broadcast changed or unavailable. Nothing sent. Refresh and select again.")
				 : localizedText("Titles.ExpiredUnsent", "Connection expired. Nothing sent. Reconnect in destination settings."));
		return;
	}
	QStringList lines;
	for (const auto &entry : pending_.value("platforms").toArray()) {
		const auto key = entry.toString();
		QJsonObject result;
		for (const auto &item : reply.value("results").toArray()) {
			if (item.toObject().value("platform") != entry)
				continue;
			if (!result.isEmpty()) {
				result = {};
				break;
			}
			result = item.toObject();
		}
		QString message = localizedText("Titles.Unknown", "Unconfirmed. Check before retrying.");
		if (result.value("notSent").toBool())
			message = localizedText("Titles.NotSent", "Not sent");
		else if (key == "youtube" && session_->quotaLimited())
			message = quotaMessage();
		else if (session_->permissionDenied(key))
			message = permissionMessage();
		else if (!session_->authorized(key))
			message = expiredMessage();
		else if (reply.value("title") == pending_.value("title") && result.value("accepted").toBool())
			message = localizedText("Titles.Accepted", "Updated (accepted by Kick)");
		else if (reply.value("title") == pending_.value("title") && result.value("ok").isBool()) {
			if (!result.value("ok").toBool())
				message = localizedText("Titles.Failed", "Update failed. Check the account and permissions.");
			else if (result.value("changed").isBool())
				message = result.value("changed").toBool() ? localizedText("Titles.Done", "Updated") : localizedText("Titles.Same", "Already set");
		}
		lines << platforms.value(key) + "  ·  " + message;
	}
	// A later title-only edit must not replay a previous category change.
	if (!pending_.value("categories").toObject().isEmpty()) {
		for (auto *search : searches_) {
			const QSignalBlocker blocker(search);
			search->clear();
		}
		resetGenre("twitch");
		resetGenre("kick");
		manual_.clear();
		automatic_.clear();
		genres_["youtube"]->setCurrentIndex(0);
	}
	if (reply.value("contextChanged").toBool() || !contextValid()) {
		clearContext();
		lines << localizedText("Titles.ContextChanged", "Destinations or profile changed. Reopen this window.");
	}
	stopDeadline();
	writing_.clear();
	sending_ = false;
	pending_ = {};
	for (auto *box : choices_)
		box->setChecked(false);
	broadcast_->clear();
	setMessage(lines.join('\n'));
	refresh();
}

void StreamTitleDialog::startDeadline()
{
	session_->setDeadline(QDeadlineTimer(deadline_.interval(), Qt::PreciseTimer), [this] { stopOperation(true); });
	deadline_.start();
}

void StreamTitleDialog::stopDeadline()
{
	deadline_.stop();
	session_->setDeadline(QDeadlineTimer(QDeadlineTimer::Forever));
}

void StreamTitleDialog::stopOperation(bool timeout)
{
	if (!timeout && (!sending_ || !writing_.isEmpty()))
		return;
	session_->cancelRequests();
	if (client_)
		client_->abortAll();
	loading_ = false;
	if (!writing_.isEmpty()) {
		// Retain confirmed results. Only the in-flight write is uncertain.
		auto results = session_->completedWrites();
		QSet<QString> attempted{writing_};
		for (const auto &item : std::as_const(results))
			attempted.insert(item.toObject().value("platform").toString());
		for (const auto &key : pending_.value("platforms").toArray())
			if (!attempted.contains(key.toString()))
				results.append(QJsonObject{{"platform", key}, {"notSent", true}});
		showResults({{"title", pending_.value("title")}, {"results", results}});
		return;
	}
	if (!contextValid()) {
		discardContext();
		return;
	}
	invalidateReview(timeout ? localizedText("Titles.Timeout", "Verification timed out. Nothing sent.")
				 : localizedText("Titles.Cancelled", "Cancelled. Nothing sent."));
}

void StreamTitleDialog::reject()
{
	if (sending_ && writing_.isEmpty())
		stopOperation(false);
	if (!sending_)
		QDialog::reject();
}

} // namespace dsk
