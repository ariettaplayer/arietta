// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Music on servers of the listener's own that speak the Subsonic API (Navidrome, Gonic, Airsonic,
// Ampache and others; OpenSubsonic is the same API with additions), or Jellyfin's: the albums,
// artists and songs of such a server shown and searched, played and queued as the library's are.
//
// - Which of the two a server is, it says itself: Jellyfin answers anybody who asks for its
//   public information (`/System/Info/Public`), so that is asked first, before any name or
//   password goes to it; a server that does not answer so is asked the Subsonic way.
// - **Nothing is asked of a server the listener has not added**, and of one that was added only
//   what the page in front of them shows and what plays: the lists, an album's songs, the
//   pictures in view, the song being played, and that a song was heard (`scrobble`, Jellyfin's
//   `UserPlayedItems`, so that the server counts the plays as it counts those of its own
//   players). A `--shot` asks nobody.
// - What lets Arietta in is the listener's name and, the API's way, a token made from their
//   password and a salt (`t`, `s`): the password itself is not kept. A server that takes no
//   tokens (its error 41: those that check passwords elsewhere, as with LDAP) is given the
//   password the API's older way ("enc:" and its bytes in hex, which is no secret on the way:
//   such a server is best reached by https), and then that is what is kept. Kept in the state
//   file, which is written for its owner alone. A Jellyfin server is signed in to with the name
//   and password once (`/Users/AuthenticateByName`), and what it gives back, a token for this
//   Arietta as a device of its own, is kept instead; forgetting the server signs that out.
// - A song plays as the file it is on the server, untranscoded (server_track.h): bit-perfect
//   where the file is. What it is called in the queue is what the server said.
// - Whatever a server answers is read as data of any shape, 64 MiB at most; names are shown as
//   plain text.
#include <QHash>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QNetworkReply>               // whole: QPointer of an incomplete class does not build with Qt 6.8
#include <QObject>
#include <QPointer>
#include <QQuickAsyncImageProvider>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <atomic>
#include <memory>
#include <QVector>
#include <functional>
#include <string>
#include <vector>

#include "app/row_model.h"

namespace arietta {
struct Listened;
struct QueueItem;
}
class Playback;
class QNetworkRequest;
class QJsonObject;

class Servers : public QObject {
	Q_OBJECT
	Q_PROPERTY(RowModel* kept READ kept CONSTANT)                    // key, name, address, user
	Q_PROPERTY(QString shown READ shown NOTIFY changed)              // the key of the server shown ("" none)
	Q_PROPERTY(QString shownName READ shownName NOTIFY changed)
	// What is shown of it: "albums", "artists", "artist" (an artist's albums), "album" (its songs),
	// "search" (artists, albums and songs found).
	Q_PROPERTY(QString view READ view NOTIFY changed)
	Q_PROPERTY(QString heading READ heading NOTIFY changed)          // the artist's or album's name, the words looked for
	Q_PROPERTY(QString headingBy READ headingBy NOTIFY changed)      // an album's artist and year
	Q_PROPERTY(QString headingPicture READ headingPicture NOTIFY changed)
	Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY changed)
	// The server's own ids are `key` (and a song's album's `albumKey`).
	Q_PROPERTY(RowModel* albums READ albums CONSTANT)                // key, name, artist, year, songs, seconds, picture
	Q_PROPERTY(RowModel* artists READ artists CONSTANT)              // key, name, albums, picture
	Q_PROPERTY(RowModel* tracks READ tracks CONSTANT)                // key, title, artist, album, albumKey, number, disc, seconds, kind, picture
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	Q_PROPERTY(QString said READ said NOTIFY changed)                // what it did last, or what went wrong (`failed`)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
public:
	static constexpr qint64 kLargestAnswer = 64ll << 20;
	static constexpr int kAlbumsAtOnce = 500;                        // the API's most for a list of albums

	// `pictures`: a folder for the pictures fetched (none: they are fetched every time). Tells
	// the engine where the songs of the servers kept are to be fetched from.
	Servers(Playback* playback, const QString& pictures, QObject* parent = nullptr);
	~Servers() override;

	RowModel* kept() { return &kept_; }
	QString shown() const { return shown_; }
	QString shownName() const;
	QString view() const { return view_; }
	QString heading() const { return heading_; }
	QString headingBy() const { return heading_by_; }
	QString headingPicture() const { return heading_picture_; }
	bool canGoBack() const { return !history_.isEmpty(); }
	RowModel* albums() { return &albums_; }
	RowModel* artists() { return &artists_; }
	RowModel* tracks() { return &tracks_; }
	bool busy() const { return !asking_.isEmpty() || adding_; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }

	// A server is asked whether it lets the listener in, and kept if it does; its albums are shown.
	Q_INVOKABLE void add(const QString& address, const QString& user, const QString& password);
	Q_INVOKABLE void forget(const QString& key);
	Q_INVOKABLE void rename(const QString& key, const QString& name);   // "" gives it back the name Arietta gives it
	Q_INVOKABLE void show(const QString& key);                     // its albums
	Q_INVOKABLE void showAlbums();
	Q_INVOKABLE void showArtists();
	Q_INVOKABLE void openArtist(const QString& id);
	Q_INVOKABLE void openAlbum(const QString& id);
	Q_INVOKABLE void search(const QString& words);
	Q_INVOKABLE void goBack();                                     // to what was shown before an artist or an album
	// The songs shown, from `row` on; queued: all of them (`row` -1) or the one.
	Q_INVOKABLE void playTracks(int row);
	Q_INVOKABLE void queueTracks(int row, bool next);
	// An album of a list, asked for its songs first.
	Q_INVOKABLE void playAlbum(const QString& id);
	Q_INVOKABLE void queueAlbum(const QString& id, bool next);
	// "image://server/..." for a picture of the server shown, at about `size` pixels ("" if none).
	Q_INVOKABLE QString picture(const QString& id) const;

	// For the player (any thread): where a song is fetched from; "" for a server not kept.
	std::string stream_address(const std::string& key, const std::string& item) const;
	// For the pictures (any thread): where one is fetched from, and where it is kept.
	QString picture_address(const QString& key, const QString& id, int size) const;
	QString picture_file(const QString& key, const QString& id, int size) const;
	void tidy_pictures() const;

	// An entry of the queue was left: a song of a server heard (by the rule plays are counted
	// by) is said to that server. Public for tests.
	void listened(const arietta::Listened& what);

	// For tests: the salt given to the next server added (a fresh random one otherwise).
	void setSalt(const QString& salt) { fixed_salt_ = salt; }
	// For tests: how long an answer is waited for while a server is added, in ms.
	void setWait(int ms) { wait_ = ms; }

signals:
	void changed();

private:
	struct Server {
		QString key, name, address, user;
		QString own_name;              // the listener's name for it, if any; `name` is what is shown
		QString product;               // what the server says it is ("Navidrome", "Jellyfin"), if it says
		QString server_name;           // what a Jellyfin server is called there
		QString server_id;             // and the id it gives itself, which stays its own at any address
		QString kind;                  // "" for the Subsonic API, "jellyfin"
		QString salt, token;           // the API's token way (Jellyfin: its access token, no salt)
		QString password;              // "enc:..." for a server that takes no tokens
		QString user_id, device;       // Jellyfin's: who signed in, and the id this Arietta has there
	};
	struct Shown {                     // a place to go back to
		QString view, id, heading;
	};

	void load();
	void keep();
	const Server* find(const QString& key) const;
	static QString name_of(const Server& s);   // the listener's name, else one that says what and where it is
	void learn_product(const QString& key, const QJsonObject& answer);
	static QString query_of(const Server& s);              // what lets Arietta in, and what it is, as a query
	QString address_of(const Server& s, const QString& method, const QList<std::pair<QString, QString>>& more = {}) const;
	// Asks the server shown; `then` is given the answer's "subsonic-response" when it says "ok".
	// `order`: carried out whatever the window shows by the time the answer is there.
	void ask(const QString& method, const QList<std::pair<QString, QString>>& more, std::function<void(const QJsonObject&)> then, bool order = false);
	// The same of a Jellyfin server (`path` from the server's address; the user's id goes along).
	void ask_jellyfin(const QString& path, QList<std::pair<QString, QString>> more, std::function<void(const QJsonObject&)> then, bool order = false);
	void send(const QNetworkRequest& request, bool jellyfin, std::function<void(const QJsonObject&)> then, bool order = false);
	bool jellyfin_shown() const;
	static QString jellyfin_address(const Server& s, const QString& path, const QList<std::pair<QString, QString>>& more = {});
	static QNetworkRequest jellyfin_request(const Server& s, const QString& address);
	enum class Way { AsTyped, HttpsFirst, LookOnly };      // how it was typed: with http:// or https://; with neither; only whether anything answers in the clear
	void probe(Server s, const QString& password, Way way);
	void ping_subsonic(Server s, const QString& password);
	void sign_in_jellyfin(Server s, const QString& password);
	void sign_out(const Server& s);                         // a Jellyfin server's token given up
	void see_out(QNetworkReply* reply);                     // nothing is done with its answer, but it is to get there
	void kept_now(Server s);                                // a server added, or added again
	// An album's songs in order, with what it is called (in the Subsonic API's form: name,
	// artist, year, coverArt), of either kind of server.
	void album_songs(const QString& id, std::function<void(const QJsonObject& album, const QVector<QVariantList>& songs)> then, bool order = false);
	void jellyfin_artist_albums(const QString& id, bool contributing);
	void say(const QString& words, bool failed);
	void place(const QString& view, const QString& id, const QString& heading);   // what is shown now, the old one kept to go back to
	void loadAlbums(int offset, QVector<QVariantList> rows, int generation);
	void tookAlbums(int offset, QVector<QVariantList> rows, const QVector<QVariantList>& more, qsizetype said, int generation);
	QSet<QString> listed_;                 // the albums on the page so far
	QVector<QVariantList> album_rows(const QJsonValue& list) const;
	QVector<QVariantList> track_rows(const QJsonValue& list) const;
	static QVector<QVariantList> jellyfin_albums(const QJsonValue& items);
	static QVector<QVariantList> jellyfin_tracks(const QJsonValue& items);
	static QVector<QVariantList> jellyfin_artists(const QJsonValue& items);
	// The songs of `songs` from `from` to before `to` as entries of the queue, and their pictures.
	std::vector<arietta::QueueItem> items_of(const QString& key, const RowModel& songs, int from, int to, QStringList& pictures) const;
	void picturesFor(const QString& key, const std::vector<arietta::QueueItem>& items, const QStringList& pictures);
	void play(const QString& key, const RowModel& songs, int row);
	void queue(const QString& key, const RowModel& songs, int row, bool next);

	Playback* playback_;
	QString pictures_;
	QNetworkAccessManager net_;
	int wait_ = 30000;                 // for each answer while a server is added, in ms
	mutable QMutex mutex_;             // `servers_` is read by the player's thread too
	QVector<Server> servers_;
	quint64 play_asked_ = 0;           // the last album asked for to be played
	RowModel kept_{{"key", "name", "address", "user"}};
	RowModel albums_{{"key", "name", "artist", "year", "songs", "seconds", "picture"}};
	RowModel artists_{{"key", "name", "albums", "picture"}};
	RowModel tracks_{{"key", "title", "artist", "album", "albumKey", "number", "disc", "seconds", "kind", "picture"}};
	QString shown_, view_, view_id_, heading_, heading_by_, heading_picture_;
	QVector<Shown> history_;
	QList<QPointer<QNetworkReply>> asking_;
	QList<QPointer<QNetworkReply>> leaving_;   // plays and Jellyfin sign-outs on their way, waited for when this goes
	int generation_ = 0;               // one more whenever something else is shown: late answers are dropped
	bool adding_ = false;
	QString said_;
	bool failed_ = false;
	QString fixed_salt_;
};

// "image://server/<key>/<id>": a picture of a server (an album's, an artist's), fetched in a
// thread of its own and kept in the folder for pictures.
class ServerPictures : public QQuickAsyncImageProvider {
public:
	explicit ServerPictures(Servers* servers);
	~ServerPictures() override;
	QQuickImageResponse* requestImageResponse(const QString& id, const QSize& requested) override;

private:
	Servers* servers_;
	std::shared_ptr<std::atomic<bool>> closing_;   // the window goes: nothing more is fetched or waited for
	QThreadPool pool_;                             // (last: its end waits for what runs)
};
