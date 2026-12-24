// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A newer Arietta, said where the listener has asked for that: on Windows, and where Arietta was
// installed from a .deb of its releases, nothing else tells of one; elsewhere it is a word in passing.
//
// - **Nothing is asked unless the listener switches it on** (Settings, General, "New releases";
//   the setting `releases`, off by default) **or presses "Look now"**. Switched on, Arietta asks
//   a minute after it starts and then once a day at most (`releasesLooked`); after a question
//   that got no answer, an hour later.
// - What is asked: GitHub's address of the public repository's newest release
//   (api.github.com/repos/ariettaplayer/arietta/releases/latest; drafts and pre-releases are
//   not among them), with nothing but "Arietta/<version>". Nothing about the listener or the
//   computer, and nothing else of Arietta's.
// - Of the answer only the release's tag is read, and only where it is a version ("v0.4.0"); the
//   page offered is made from the project's own address and that version, never taken from the
//   answer, so nothing of what comes back can lead elsewhere or be shown. Nothing is downloaded
//   or installed: the listener goes to the page.
// - A newer release is said once in the bar (`releasesSaid`), and stays said under the setting
//   until this Arietta is that release or newer (`releasesNewest`, kept between starts).
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>               // whole: QPointer of an incomplete class does not build with Qt 6.8
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <vector>

class Playback;

// The numbers of a version ("0.4.0", "v0.4.0", "1.2"), two to four of them; none where it is not
// one (a pre-release's "-rc1", words, more than four numbers or numbers of more than four figures).
std::vector<int> release_numbers(const QString& version);
// Whether `version` is a later release than `than` (both as above; false where either is none).
bool later_release(const QString& version, const QString& than);

// Whether this Arietta was installed from the Microsoft Store (or runs from such a package): the Store
// brings newer ones by itself, so Arietta neither asks nor looks.
bool from_store();

class ReleaseWatch : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool on READ on WRITE setOn NOTIFY changed)
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	// The newer release's version ("0.4.0"), empty while there is none known.
	Q_PROPERTY(QString newer READ newer NOTIFY changed)
	// Its page, which says what is new and has the files.
	Q_PROPERTY(QString page READ page NOTIFY changed)
	// This Arietta's version.
	Q_PROPERTY(QString own READ own CONSTANT)
	// Installed as a Flatpak: a release from Arietta's repository comes with the others' updates.
	Q_PROPERTY(bool flatpak READ flatpak CONSTANT)
	Q_PROPERTY(bool store READ store CONSTANT)
	// What it is doing or found, or what went wrong (`failed`), in a sentence.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
	// Whether to ask the listener at this start if Arietta may look (packages of which nothing else
	// tells of a newer one: ARIETTA_ASK_RELEASES in CMakeLists.txt): asked once, never where it is
	// on already or was answered.
	Q_PROPERTY(bool askFirst READ askFirst NOTIFY changed)

public:
	// `start_delay_ms`: how long after Arietta starts it first looks, where it is switched on.
	explicit ReleaseWatch(Playback* playback, int start_delay_ms = 60000, QObject* parent = nullptr);
	~ReleaseWatch() override;

	// Another address than GitHub's API: for tests and pictures, which ask a server of their own.
	void setAddress(const QString& address) { address_ = address; }

	bool on() const;
	void setOn(bool on);
	bool busy() const { return reply_ != nullptr; }
	QString newer() const;
	QString page() const;
	QString own() const;
	bool flatpak() const;
	bool store() const { return from_store(); }
	QString said() const { return said_; }
	bool failed() const { return failed_; }

	// Asks now, whether switched on or not (the listener's press).
	Q_INVOKABLE void lookNow();
	// Asks if switched on and a day has passed since the last answer (an hour since a question
	// that got none). The hourly timer calls it; so may a test.
	void lookIfDue();

	// Whether this start may ask (main.cpp: where built with ARIETTA_ASK_RELEASES, never for a picture); off unless set.
	void setMayAsk(bool may) { may_ask_ = may; emit changed(); }
	bool askFirst() const;
	// The listener's answer to that question: kept as asked, and the setting as answered.
	Q_INVOKABLE void answerFirst(bool on);

signals:
	void changed();

private:
	void say(const QString& words, bool failed);
	void take(const QString& tag);
	bool due() const;                     // a day since the last answer, or none yet

	Playback* playback_;
	QNetworkAccessManager net_;
	QString address_;
	QPointer<QNetworkReply> reply_;
	QString said_;
	bool failed_ = false;
	bool may_ask_ = false;
	QTimer every_hour_, first_look_;
	QElapsedTimer since_try_;             // since a question that got no answer
};
