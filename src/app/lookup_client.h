// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Looking an album up in the catalogue of the world's records (MusicBrainz) and fetching its
// front cover (from the Cover Art Archive beside it): the part that goes out on the network.
// What an answer means for the listener's album is decided in library/lookup.h.
//
// - **Nothing is asked unless the listener asks**, for one album or a batch of missing covers. What is sent then: the
//   album's title and artist, as a question of the catalogue's search; after that only the
//   catalogue's own name for the edition that is looked at. Nothing about the listener, the
//   library or the files. Every request says that it comes from Arietta and which version.
// - **The catalogue's rules are kept**: one question a second at most, and when it says it is
//   busy (it often does) the question is put again after the time it names, a few times.
// - Whatever comes back is somebody else's text: it is read as data and never trusted to
//   have the shape it should.
#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <vector>

#include "library/lookup.h"

class LibraryStore;
class QNetworkReply;

// An edition from an entry of the catalogue's search, or from its page of one edition (which
// has the tracks as well).
arietta::LookupRelease release_from(const QJsonObject& entry);

class Lookup : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	Q_PROPERTY(bool fetchingPictures READ fetchingPictures NOTIFY picturesChanged)
	Q_PROPERTY(QString pictureProgress READ pictureProgress NOTIFY picturesChanged)
	// What it is doing, what it found, or what went wrong (`failed`), in a sentence.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
	// The editions found, the one that fits best first: "id", "title", "artist", "line" (year,
	// country, kind of disc, label), "fit" (0 to 100), "words" (what speaks for it), "chosen".
	Q_PROPERTY(QVariantList editions READ editions NOTIFY changed)
	// What the edition looked at says the album is: "id", "title", "artist", "year", "genre",
	// "tracks" (one for each of the listener's: "trackId", "found", "number", "title",
	// "artist"), and "picture": the file its front cover was fetched to, "" if it has none,
	// and "pictureUrl", its address
	// (`pictureComing` while it is on its way).
	Q_PROPERTY(QVariantMap chosen READ chosen NOTIFY changed)
	Q_PROPERTY(bool pictureComing READ pictureComing NOTIFY changed)

public:
	// How long to wait before asking again after "busy": what the catalogue's Retry-After names (in
	// seconds, ten minutes at most) or the pause between questions, whichever is longer, a little
	// longer at each try.
	static qint64 retry_after_ms(const QByteArray& named, int pause_ms, int tries);
	// `kept`: where fetched pictures are put for the time being (a folder for the app's own passing files).
	explicit Lookup(LibraryStore* library, const QString& kept, QObject* parent = nullptr);
	~Lookup() override;

	// Other addresses than the real ones, and another pause between questions: for tests,
	// which ask a catalogue of their own making.
	void setAddresses(const QString& catalogue, const QString& covers);
	void setPause(int ms);

	// The batch owns a separate lookup. Opening an album or leaving Settings cannot
	// replace its current question or take the picture of a different album.
	bool fetchingPictures() const { return batch_ != nullptr; }
	QString pictureProgress() const { return progress_; }
	Q_INVOKABLE void fetchMissingPictures();
	Q_INVOKABLE void stopPictures();

	bool busy() const { return waiting_ > 0; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }
	QVariantList editions() const;
	QVariantMap chosen() const { return chosen_; }
	bool pictureComing() const { return picture_coming_; }

	// Asks for an album of the library, by the title and artist given (as typed on the page) or
	// else by those the library has. The best edition found is looked at right away.
	Q_INVOKABLE void find(qint64 album, const QString& title = {}, const QString& artist = {});
	// Asks for a CD in a drive by the disc's name and table of contents (cd_toc.h): nothing else
	// is sent. `disc`: its tracks with their lengths, and the names it carries, if any.
	// A disc by its name and table of contents. An edition that has this very disc is taken by itself
	// (`take` false: only listed). Where MusicBrainz does not know the disc, it answers with albums of
	// as many tracks of about the same lengths, which may be anything: those are only listed, for
	// the listener to choose one or none.
	void findDisc(const QString& discId, const QString& toc, const arietta::LookupAlbum& disc, bool take = true);
	// Looks at another of the editions found.
	Q_INVOKABLE void choose(const QString& id);
	Q_INVOKABLE void clear();
	// The picture of the edition looked at becomes the album's: it is copied to where the
	// library's own pictures are kept (beside the library file) and the library is told.
	// False if there is none. Like a correction it shows after the scan that must follow.
	Q_INVOKABLE bool keepPicture(qint64 album);

signals:
	void changed();
	void picturesChanged();

private:
	static QString fit_words(const arietta::LookupFit& fit, bool this_disc);
	// `needed`: without an answer the lookup has failed (false: the asker makes do without).
	void ask(const QUrl& url, std::function<void(int status, const QByteArray& body)> answered, int tries = 0, bool needed = true);
	void fail(const QString& what);
	void fetchPicture(const QString& id, bool own, const QString& group);
	void tryPicture(const QString& id, QStringList places);
	void lookAt(const QString& id, std::function<void(bool known)> then);
	void lookAtNext(int index, int of);
	void show(size_t index);
	void settle();

	void nextPicture();
	void finishPictures(const QString& outcome);
	Lookup* batch_ = nullptr;
	std::vector<qint64> albums_;
	size_t started_ = 0, saved_ = 0, failures_ = 0;
	QString progress_;
	bool missing_only_ = false;

	LibraryStore* library_;
	QString kept_;
	QNetworkAccessManager net_;
	QString catalogue_, covers_;
	int pause_ms_ = 1100;
	int waiting_ = 0;                  // questions on their way or waiting their turn
	quint64 generation_ = 0;           // of what is being looked for: an answer to an older question is nobody's any more
	QString said_;
	bool failed_ = false;
	arietta::LookupAlbum mine_;
	std::vector<qint64> track_ids_;
	std::vector<arietta::LookupRelease> found_;
	std::vector<arietta::LookupFit> fits_;
	QString chosen_id_;
	QVariantMap chosen_;
	bool picture_coming_ = false;
};
