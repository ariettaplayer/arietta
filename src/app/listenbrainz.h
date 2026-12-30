// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What was listened to, sent to the listener's own ListenBrainz account (listenbrainz.org: an
// open record of listening kept by the MetaBrainz Foundation, the people of the catalogue that
// albums are looked up in), for the statistics and recommendations the listener sees there.
//
// - **Nothing is sent unless the listener gives a token** (their own, from the site's settings),
//   which is checked with the service first. Without one this object does nothing at all.
// - What is sent, for a track heard half through or for four minutes (the service's own rule,
//   and the one plays are counted by): its title, artist, album, length, number, the catalogue's
//   ids its tags hold, when it began, and that Arietta played it; and a few seconds into a track
//   that plays, the same without the time ("playing now"). Not sent: stations of internet radio
//   (the listener did not choose the song) and whatever has no title or no artist.
// - **A listen waits in the library** (`outbox`) until the service has taken it: offline, busy
//   or down, it goes later, in the order it was heard, a hundred at a time. What the service
//   says of its limits is kept to (`X-RateLimit-Remaining`, `X-RateLimit-Reset-In`, 429).
// - A token the service no longer takes stops the sending and says so; what waits stays, and
//   goes once a token of the same account is given in its place (`connectAgain`: the settings page
//   asks for one beside "Disconnect"). Another account is never sent what waited for the one before,
//   and forgetting the token forgets what waits as well.
#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <vector>

namespace arietta {
struct Listened;
}
class LibraryStore;
class Playback;
class QNetworkReply;
struct WebBody;

class ListenBrainz : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool on READ on NOTIFY changed)                 // a token is kept
	Q_PROPERTY(bool connectAgain READ connectAgain NOTIFY changed)   // ... and the service no longer takes it: another is asked for
	Q_PROPERTY(QString user READ user NOTIFY changed)          // whose account it is, as the service said
	Q_PROPERTY(bool busy READ busy NOTIFY changed)             // a token is being checked
	// What it did last or is doing, or what went wrong (`failed`), in a sentence.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
	Q_PROPERTY(int waiting READ waiting NOTIFY changed)        // listens not taken yet
public:
	static constexpr const char* kService = "listenbrainz";

	// Told by `playback` of what was listened to from then on (it must outlive this object).
	ListenBrainz(Playback* playback, LibraryStore* library, QObject* parent = nullptr);
	~ListenBrainz() override;

	// For tests and pictures: another address than the real service, and how long the first
	// wait after a failure is (it doubles from there, to half an hour at most).
	void setAddress(const QString& api);
	void setRetry(int first_ms);
	// For tests: how long into a track "playing now" is said.
	void setPlayingNowAfter(int ms) { playing_now_.setInterval(ms); }

	bool on() const { return !token_.isEmpty(); }
	bool connectAgain() const { return on() && refused_; }
	QString user() const { return user_; }
	bool busy() const { return checking_ != nullptr; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }
	int waiting() const { return waiting_; }

	// The token is checked with the service and kept if it takes it. What waits goes with it, if it
	// is of the account connected before (its token was made anew there); if not, it is forgotten.
	Q_INVOKABLE void connectWith(const QString& token);
	// The token is forgotten, and with it what was waiting to be sent.
	Q_INVOKABLE void forget();
	// An entry of the queue was left (Playback hands over every one; what is not to be sent is
	// left out here). Public for tests.
	void listened(const arietta::Listened& what);

signals:
	void changed();

private:
	QNetworkRequest request(const QString& path) const;
	void say(const QString& words, bool failed);
	bool noteSent(const std::vector<int64_t>& ids);
	void pump();                       // sends what waits, if it may now
	int letGoOfWhatWaits();           // the account it was heard for is gone: how many listens that were
	bool forgetWhatWaited();          // what a disconnected account left waiting; false: not yet
	void tookBatch(QNetworkReply* reply, const WebBody& body, const std::vector<int64_t>& ids);
	void later(int ms);                // pump again after so long
	void countWaiting();
	void trackChanged();
	void sayPlayingNow();
	QString nowKey() const;            // what plays now, or "" while nothing plays (paused, a station)
	QJsonObject metadata(const QString& title, const QString& artist, const QString& album, double seconds, int64_t track) const;

	Playback* playback_;
	LibraryStore* library_;
	QNetworkAccessManager net_;
	QString api_ = QStringLiteral("https://api.listenbrainz.org");
	QString token_, user_, said_;
	bool failed_ = false;
	bool refused_ = false;             // the service said the token is not (any more) good
	int waiting_ = 0;
	QNetworkReply* checking_ = nullptr;
	QNetworkReply* sending_ = nullptr;
	QTimer again_;                     // the next try after a failure or a limit
	int retry_ms_ = 60000;
	int failures_ = 0;
	size_t singles_ = 0;               // after a refused batch: so many are sent one by one, to find the one refused
	QTimer playing_now_;
	QString said_key_, pending_key_;   // what "playing now" was said of, and what it is about to be said of
};
