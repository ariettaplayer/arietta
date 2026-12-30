// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An audio CD in a drive, for the window: the QML object `discs`. The drives are looked at every
// two seconds in a thread of their own (a drive can take seconds to answer while a disc spins up);
// when a disc with music comes in, its table of contents and texts are read, and its names are
// looked up on MusicBrainz at once (agreed for CDs: a disc has nothing else to
// show), unless they were found for that disc before. Its tracks play like any others: a queue
// entry is TrackRef{cd_path(...), index} (cd_toc.h), and the names and the picture follow when
// the lookup answers after the disc was put in the queue.
//
// What is sent: the disc's name and table of contents, which are the same for every copy of the
// pressing. What is kept: the names and the picture found, per disc, in a folder for passing
// files (`kept`; none for a picture of the app).
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "engine/cd_drive.h"
#include "library/rip_job.h"

class Lookup;
class Playback;

class Discs : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool supported READ supported CONSTANT)                      // reading CDs was built in
	Q_PROPERTY(bool present READ present NOTIFY changed)                    // a disc with music is in a drive
	Q_PROPERTY(QString device READ device NOTIFY changed)
	Q_PROPERTY(QString discId READ discId NOTIFY changed)                   // the disc's own (MusicBrainz's id of it); "" none
	// What keeps a disc from being shown, in a sentence ("The disc is being read", "Arietta may not
	// open the drive ..."); "" when there is a disc or no drive has anything to say.
	Q_PROPERTY(QString state READ state NOTIFY changed)
	Q_PROPERTY(QString title READ title NOTIFY changed)
	Q_PROPERTY(QString artist READ artist NOTIFY changed)
	Q_PROPERTY(QString year READ year NOTIFY changed)
	Q_PROPERTY(QString picture READ picture NOTIFY changed)                 // an address for an Image; "" if none
	Q_PROPERTY(QString pictureFile READ pictureFile NOTIFY changed)         // the same as a file
	// One for each track: "index", "number", "title", "artist", "seconds".
	Q_PROPERTY(QVariantList tracks READ tracks NOTIFY changed)
	Q_PROPERTY(double seconds READ seconds NOTIFY changed)
	Q_PROPERTY(QString namesFrom READ namesFrom NOTIFY changed)             // "MusicBrainz", "the disc", "you" (typed), ""
	Q_PROPERTY(int heard READ heard NOTIFY heardChanged)                    // the track being heard, -1: none of this disc
	// The lookup: what it is doing or found, in a sentence; whether it is at work or failed; the
	// editions found (as Lookup::editions) when there is more than one to choose from.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool lookingUp READ lookingUp NOTIFY changed)
	Q_PROPERTY(bool lookupFailed READ lookupFailed NOTIFY changed)
	Q_PROPERTY(QVariantList editions READ editions NOTIFY changed)
	// The disc is being ripped (ripper.h): nothing else may read the drive meanwhile.
	Q_PROPERTY(bool ripping READ ripping NOTIFY changed)

public:
	// `ask`: names may be looked up on the internet (not for a picture of the app).
	Discs(Playback* playback, Lookup* lookup, const QString& kept, bool ask, QObject* parent = nullptr);
	~Discs() override;

	bool supported() const;
	bool present() const { return !disc_.tracks.empty(); }
	QString discId() const;
	QString device() const { return QString::fromStdString(disc_.device); }
	QString state() const { return state_; }
	QString title() const { return title_; }
	QString artist() const { return artist_; }
	QString year() const { return year_; }
	QString picture() const;
	QString pictureFile() const { return picture_; }
	QVariantList tracks() const;
	double seconds() const { return disc_.seconds(); }
	QString namesFrom() const { return names_from_; }
	int heard() const { return heard_; }
	QString said() const;
	bool lookingUp() const;
	bool lookupFailed() const;
	QVariantList editions() const;
	bool ripping() const { return ripping_; }

	// For the ripper: the disc's names as they stand, the drive held for it (no look at it, no
	// playing from it), and what plays from the disc stopped.
	arietta::RipNames ripNames() const;
	const arietta::CdDisc& disc() const { return disc_; }
	void setRipping(bool ripping);
	void stopWhatPlaysFromIt();

	Q_INVOKABLE void play(int index = 0);
	Q_INVOKABLE void queue(bool next = false);
	Q_INVOKABLE void queueTrack(int index, bool next = false);
	Q_INVOKABLE void eject();
	Q_INVOKABLE void lookUp();                  // again (after a failure, or to see other editions)
	Q_INVOKABLE void choose(const QString& edition);
	// The names MusicBrainz gave are not this disc's: they are forgotten (also those kept from
	// before), and what MusicBrainz has is listed again, none of it taken, for the listener to choose.
	Q_INVOKABLE void otherNames();
	// None of what MusicBrainz has is this disc: its own names (or none) stay, and so it is kept for
	// it, so that the same disc put in again asks nobody.
	Q_INVOKABLE void noneOfThese();
	// The names as they stand, for typing them: "title", "artist", "year", "genre", and "tracks",
	// one {"title", "artist"} each ("" where there is none, never "Track 1"; a track's artist ""
	// where it is the album's, and typed so it is the album's).
	Q_INVOKABLE QVariantMap names() const;
	// Names the listener typed, in the same form: they are the disc's from now on (the queue's
	// entries of it and a rip get them), kept for it as MusicBrainz's are, so the disc put in again
	// has them and asks nobody. A picture that came with MusicBrainz's names goes with them.
	// `forDisc`: the discId() they were typed for; for another (the disc changed meanwhile), nothing.
	Q_INVOKABLE bool setNames(const QVariantMap& names, const QString& forDisc);

	// For tests: look at the drives now instead of in two seconds, and wait for the answer.
	void lookNow();

signals:
	void changed();
	void heardChanged();
	void arrived(const QString& title);          // a disc with music came in

private:
	struct Found {
		bool ok = false;               // a disc with music, in `disc`
		std::string device;            // "-": nothing changed since the last look
		arietta::CdDisc disc;
		arietta::DiscState state = arietta::DiscState::Gone;
		quint64 look = 0;              // which look saw it, counted from 1
	};
	// What the watching thread works with. It is shared with the thread, so that a Discs that
	// goes while a drive takes seconds to answer need not wait for it (the thread is let go and
	// ends after that answer, touching nothing but this).
	struct Watcher {
		Discs* owner = nullptr;       // results go to it, while `stop` is not set
		std::mutex mutex;
		std::condition_variable wake;
		bool stop = false, done = false;
		std::atomic<bool> hold{false};    // the drive is being ripped: not looked at
		std::string eject;            // a drive to open
		std::mutex look_mutex;
		std::string said_device, said_id, said_why;
		arietta::DiscState said_state = arietta::DiscState::Gone;
		bool said_once = false;
		quint64 looks = 0;
		Found look(bool fresh);       // one look at every drive; `fresh`: say what is there even if it was said
		void run();                   // the thread
	};
	void take(const Found& found);                // in the window's thread
	void namesFromDisc();
	void namesFromLookup();
	void rename();                                // the queue's entries of this disc get its names
	bool keepNames() const;
	bool takeKeptNames();
	void forgetKeptNames();
	void lookUpFor(bool take);
	void followHeard();
	QString trackPath() const;                    // the path of this disc's tracks (cd_path)

	Playback* playback_;
	Lookup* lookup_;
	QString kept_;
	bool ask_;
	arietta::CdDisc disc_;
	QString state_, title_, artist_, year_, picture_, names_from_;
	QString genre_, release_;                     // from MusicBrainz: a genre, and the edition's id
	int set_place_ = 0, set_size_ = 0;           // from MusicBrainz: which disc of its edition this is, of how many (0: not known)
	bool ripping_ = false;
	std::vector<std::pair<QString, QString>> track_names_;   // title, artist, for each track
	int heard_ = -1;
	bool asked_ = false;                          // the lookup was asked about this disc
	bool refused_ = false;                        // the listener said none of MusicBrainz's albums is this disc
	quint64 taken_ = 0;                           // the look that what is shown was seen in

	// The thread's own: what it last said to the window (it says nothing new while nothing changes).
	std::shared_ptr<Watcher> watcher_;
	std::thread thread_;
};
