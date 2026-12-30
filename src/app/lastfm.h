// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What was listened to, scrobbled to the listener's own Last.fm account (last.fm).
//
// - **Only in a build that carries the project's key** (an API key and its shared secret,
//   given at build time: ARIETTA_LASTFM_FILE in CMakeLists.txt; never in the sources, so a build
//   of the public sources has none). Without one, `available` is false and nothing is asked.
// - **Nothing is sent until the listener connects**: Arietta asks Last.fm for a token, the
//   browser opens Last.fm's page where the listener allows Arietta, and Arietta then asks for
//   the session that allowing gave (asked every few seconds while that page is open, ten minutes
//   at most). The session's key and the account's name are kept; a session does not expire.
// - What is scrobbled is Last.fm's own rule: a track longer than 30 seconds, heard half through or
//   for four minutes; with its title, artist, album, album artist, length, number, its recording's
//   id from the catalogue and when it began. A few seconds into a track that plays: "now playing".
//   Not sent: stations of internet radio and whatever has no title or no artist.
// - **A scrobble waits in the library** (`outbox`, as ListenBrainz's listens) until Last.fm has
//   taken it: fifty at a time, in the order heard; offline or busy, later, waiting longer each time.
//   A session Last.fm no longer takes stops the sending and says so; what waits stays, and goes once
//   the same account is connected again (`connectAgain`: the settings page offers it beside
//   "Disconnect"). Another account is never sent what waited for the one before.
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>
#include <map>
#include <vector>

namespace arietta {
struct Listened;
}
class LibraryStore;
class Playback;
class QNetworkReply;
struct WebBody;
class QUrl;

class LastFm : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool available READ available CONSTANT)        // this build carries the project's key
	Q_PROPERTY(bool on READ on NOTIFY changed)                 // a session is kept
	Q_PROPERTY(bool connectAgain READ connectAgain NOTIFY changed)   // ... and Last.fm no longer takes it: connecting again mends that
	Q_PROPERTY(QString user READ user NOTIFY changed)          // whose account it is
	Q_PROPERTY(bool waitingForYou READ waitingForYou NOTIFY changed)  // Last.fm's page is open for the listener to allow Arietta
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
	Q_PROPERTY(int waiting READ waiting NOTIFY changed)        // scrobbles not taken yet
public:
	static constexpr const char* kService = "lastfm";

	LastFm(Playback* playback, LibraryStore* library, QObject* parent = nullptr);
	~LastFm() override;

	// For tests and pictures: another key, other addresses (the service, and the page where the
	// listener allows Arietta), what opens that page, how often the session is asked for, and how
	// long the first wait after a failure is (it doubles from there, to half an hour at most).
	void setKey(const QString& key, const QString& secret);
	void setAddresses(const QString& api, const QString& allow_page);
	void setOpenPage(std::function<bool(const QUrl&)> open) { open_page_ = std::move(open); }
	void setAskEvery(int ms) { ask_session_.setInterval(ms); }
	void setRetry(int first_ms);
	void setPlayingNowAfter(int ms) { playing_now_.setInterval(ms); }

	bool available() const { return !key_.isEmpty() && !secret_.isEmpty(); }
	bool on() const { return !session_.isEmpty(); }
	bool connectAgain() const { return on() && session_refused_; }
	QString user() const { return user_; }
	bool waitingForYou() const { return !token_.isEmpty(); }
	QString said() const { return said_; }
	bool failed() const { return failed_; }
	int waiting() const { return waiting_; }

	// Asks Last.fm for a token and opens its page for the listener to allow Arietta. What waits goes
	// once that is done, if it is the account connected before; if not, it is forgotten.
	Q_INVOKABLE void connectAccount();
	// Gives up waiting for the listener on Last.fm's page.
	Q_INVOKABLE void stopWaiting();
	// The session is forgotten, and with it what was waiting to be sent.
	Q_INVOKABLE void forget();
	// An entry of the queue was left (Playback hands over every one). Public for tests.
	void listened(const arietta::Listened& what);

	// The signature Last.fm asks for: the parameters but `format` and `callback` by name, each name
	// and value one after the other, the shared secret behind them, MD5 in hex. Public for tests.
	static QString signature(const std::map<QString, QString>& params, const QString& secret);

signals:
	void changed();

private:
	using Params = std::map<QString, QString>;
	QNetworkReply* call(Params params, bool with_session);
	void say(const QString& words, bool failed);
	void askSession();
	bool noteSent(const std::vector<int64_t>& ids);
	void pump();
	int letGoOfWhatWaits();           // the account it was heard for is gone: how many scrobbles that were
	bool forgetWhatWaited();          // what a disconnected account left waiting; false: not yet
	QString refusedWords() const;     // the session is no longer taken, and what waits
	void tookBatch(QNetworkReply* reply, const WebBody& body, const std::vector<int64_t>& ids);
	void later(int ms);
	void later_today();
	void countWaiting();
	void trackChanged();
	void sayPlayingNow();
	QString nowKey() const;

	Playback* playback_;
	LibraryStore* library_;
	QNetworkAccessManager net_;
	QString key_, secret_;
	QString api_ = QStringLiteral("https://ws.audioscrobbler.com/2.0/");
	QString allow_page_ = QStringLiteral("https://www.last.fm/api/auth/");
	std::function<bool(const QUrl&)> open_page_;
	QString session_, user_, said_, token_;
	bool failed_ = false;
	bool refused_ = false;             // Last.fm said the session (or the key) is not good
	bool session_refused_ = false;     // ... the session: allowing Arietta anew gives another
	int waiting_ = 0;
	QNetworkReply* asking_ = nullptr;  // for a token or the session
	QNetworkReply* sending_ = nullptr;
	QTimer ask_session_;               // asks for the session while the listener is on Last.fm's page
	qint64 asked_since_ = 0;
	QTimer again_;
	int retry_ms_ = 60000;
	int left_out_ = 0;                 // scrobbles Last.fm ignored since the start
	int failures_ = 0;
	size_t singles_ = 0;
	QTimer playing_now_;
	QString said_key_, pending_key_;
};
