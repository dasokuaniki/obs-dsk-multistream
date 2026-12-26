#pragma once

#include "core/http-client.hpp"
#include "core/output-target.hpp"
#include <QDialog>
#include <QPointer>
#include <QJsonObject>
#include <QMap>
#include <QTimer>
#include <QSet>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QGridLayout;

namespace dsk {

class TitleAccess;
class TitleSession;
class StreamTitleDialog final : public QDialog {
public:
	using Send = std::function<void(HttpRequest, HttpClient::Completion)>;
	using Targets = std::function<QVector<OutputTarget>()>;
	// The accounts come from the streaming destinations. This dialog never signs in.
	StreamTitleDialog(QWidget *parent, Targets targets, TitleAccess *access, Send send = {},
			  std::function<bool()> current = {});

private:
	void reject() override;
	bool event(QEvent *event) override;
	void load();
	enum class Link { None, Unselected, NoToken, Reconnect, Retry, Ready };
	void connectSaved(const QString &key, QVector<OutputTarget> candidates, bool retry, quint64 load,
			  std::function<void()> done);
	void displayAccounts(QJsonObject connections);
	QString stateText(const QString &key) const;
	TitleSession *session_ = nullptr;
	Targets targets_;
	std::function<bool()> current_;
	QStringList registrations_;
	bool contextValid() const;
	void discardContext();
	void clearContext();
	QPointer<TitleAccess> access_;
	QMap<QString, QComboBox *> pickers_;
	QMap<QString, Link> links_;
	QMap<QString, OutputTarget> used_;
	quint64 loads_ = 0;
	QMap<QString, QLabel *> names_, states_;
	QMap<QString, QString> registeredNames_;
	QString connectionIssue(const QString &key) const;
	void showConnectionIssues(const QString &broadcastMessage = {});
	void loadBroadcasts();
	void refresh();
	void review();
	void apply();
	void verifyBroadcast();
	void submit();
	void invalidateReview(const QString &message);
	void showResults(const QJsonObject &reply);
	QJsonObject selection() const;
	QTimer confirmDelay_;
	QTimer deadline_{this};
	HttpClient *client_ = nullptr;
	QString writing_;
	void startDeadline();
	void stopDeadline();
	void stopOperation(bool timeout);
	QPushButton *resetGenres_ = nullptr;
	int fitted_ = 0, extra_ = 0;
	QMap<QString, QComboBox *> genres_;
	QMap<QString, QLineEdit *> searches_;
	QMap<QString, QTimer *> delays_;
	QMap<QString, quint64> searchesStarted_;
	QSet<QString> manual_, automatic_;
	QSet<QString> activeLookups_;
	QMap<QString, std::function<void()>> latestLookup_;
	bool game_ = false;
	void initGenres(QWidget *page, QGridLayout *grid);
	void resetGenre(const QString &key);
	void searchGenre(const QString &key, const QString &query, bool linked);
	void linkGenres();
	void suggestGame();
	void finishLookup(const QString &key);
	QLineEdit *title_;
	QLabel *count_, *status_;
	QScrollArea *messages_;
	void setMessage(const QString &text);
	QPushButton *apply_, *reload_;
	QComboBox *broadcast_;
	QMap<QString, QCheckBox *> choices_;
	QJsonObject accounts_, pending_;
	bool loading_ = false;
	bool sending_ = false;
};

} // namespace dsk
