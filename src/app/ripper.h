// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The audio CD in the drive ripped, for the window: the QML object `ripper`. The work is
// rip_disc (library/rip_job.h) on a thread of its own, with the names the disc has on the CD
// page (MusicBrainz's or the disc's own) and what the drive was found to do before (kept beside
// the library, library/rip_drives.h). While it rips, nothing else reads the drive: what plays
// from the disc is stopped, the disc does not play, and the drives are not looked at.
//
// What is sent: AccurateRip and the CUETools database are asked by the disc's table of contents
// (and AccurateRip's list of drives fetched as long as the drive's offset is not known), only when the listener
// rips and has not switched the check off; nothing that tells one listener from another.
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <condition_variable>
#include <memory>
#include <mutex>

class Discs;
class Playback;

// What a rip's page and the note at its end say of music hidden before track 1 that the drive could not
// give (sectors there; the rest of that stretch is silent); nothing where there is none.
QString pregap_warning(int unread);

class Ripper : public QObject {
	Q_OBJECT
	// "state": "" (nothing yet), "working", "done", "failed", "stopped"; "stage" (table,
	// accuraterip, ctdb, offset, reading, checking, again, settling), "track", "tracks", "part"
	// (0 to 1), "pace" (of the first readings, in times the music's pace; 0 not known), "left"
	// (seconds, worked out; -1 not known), "once" (read once from now on); when done: "folder", "folderUrl", "log", "problem", "drive", "offset",
	// "results" ([{"number", "title", "verdict": accurate|agreed|once|doubtful|stopped|repaired|unproven, "ar", "ctdb",
	// "mended"}]), "accurate", "doubtful", "discInCtdb", "pregap" (pregap_warning(), or nothing).
	Q_PROPERTY(QVariantMap state READ state NOTIFY changed)

public:
	// `memory`: the file of drives beside the library; `ask`: the databases may be asked (not
	// for a picture of the app).
	Ripper(Discs* discs, Playback* playback, const QString& memory, bool ask, QObject* parent = nullptr);
	~Ripper() override;

	QVariantMap state() const { return state_; }

	// Options: "folder" (an address or a path), "kind" (as convert's), "kbps", "oneFile",
	// "testAll", "hiddenTrack", "check" (ask the databases).
	Q_INVOKABLE void start(const QVariantMap& options);
	Q_INVOKABLE void stop();
	// Tracks the databases do not prove are read once from their next one on (RipOptions::read_once),
	// or again as chosen at the start.
	Q_INVOKABLE void readOnce(bool once);
	Q_INVOKABLE QString usualFolder() const;      // the system's music folder

	// For tests: other addresses for the databases (AccurateRip's base, the CUETools database's
	// lookup), and wait for the rip to end.
	void setAddresses(const QString& accuraterip, const QString& ctdb);
	bool waitDone(int ms);

signals:
	void changed();

private:
	struct Job {
		std::mutex mutex;
		std::condition_variable ended;
		Ripper* owner = nullptr;
		bool stop = false, done = false;
		bool once = false;
	};
	void put(const QVariantMap& changes);
	void ended();                                 // in the window's thread, when the rip is over

	Discs* discs_;
	Playback* playback_;
	QString memory_;
	bool ask_;
	QString ar_base_, ctdb_base_;
	QVariantMap state_;
	std::shared_ptr<Job> job_;
};
