// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The words of a song looked up on the internet, in LRCLIB (lrclib.net: a free collection of song
// words, most of them with the times they are sung at; no account, no key), for a song whose
// files have none.
//
// - **Nothing is asked unless the listener asks**, for the song that plays. What is sent then:
//   its title, artist, album and length, and that the question comes from Arietta. Nothing about
//   the listener, the library or the files.
// - **LRCLIB's rules are kept**: one question at a time, and when it says to wait (429 with
//   Retry-After) nothing is asked again before that time.
// - What comes back is anybody's text: read as data of any shape, a mebibyte at most, shown as
//   plain text.
// - What is found is kept in a folder of the app's own (`Playback::lyricsFolder()`, beside the
//   library), a file per track named after a hash of the file's path and the track, and never
//   written into the music's folders or files. The words of the files themselves come first
//   (library/lyrics.h): kept words are shown where those have none.
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>               // whole: QPointer of an incomplete class does not build with Qt 6.8
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

#include "engine/source.h"

class Playback;

// The name of the file the looked-up words of a track are kept in.
QString kept_lyrics_name(const arietta::TrackRef& ref);

// Of LRCLIB's records found by a search, the one that is this song: its title and artist the same
// (capitals, accents and signs aside); of those, one within two seconds of `seconds` with times,
// else one within two seconds without, else (`seconds` not known, or no such one) the words alone
// of any (`timed` false then: the times of another recording would be wrong). An empty object:
// none fits. `timed` says whether the times are to be taken.
QJsonObject pick_lyrics_record(const QJsonArray& records, const QString& title, const QString& artist, double seconds, bool& timed);

class LyricsLookup : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	// What it is doing, what it found, or what went wrong (`failed`), in a sentence.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)

public:
	explicit LyricsLookup(Playback* playback, QObject* parent = nullptr);
	~LyricsLookup() override;

	// Another address than the real one: for tests and pictures, which ask a collection of their own.
	void setAddress(const QString& address) { address_ = address; }

	bool busy() const { return reply_ != nullptr; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }

	// The words of the song that plays.
	Q_INVOKABLE void lookUp();
	// The kept words of the song that plays are thrown away.
	Q_INVOKABLE void forget();

signals:
	void changed();

private:
	void say(const QString& words, bool failed);
	void ask(const QString& path, const QList<std::pair<QString, QString>>& query, std::function<void(int, const QByteArray&)> then);
	void take(const QJsonObject& record, bool timed);

	Playback* playback_;
	QNetworkAccessManager net_;
	QString address_ = QStringLiteral("https://lrclib.net");
	QPointer<QNetworkReply> reply_;
	QString said_;
	bool failed_ = false;
	QElapsedTimer since_told_to_wait_;
	qint64 wait_ms_ = 0;                // how long LRCLIB said to wait, from `since_told_to_wait_`
	// What is asked about: the track and its names, so that an answer goes to it whatever plays by then.
	arietta::TrackRef ref_;
	QString title_, artist_, album_;
	double seconds_ = 0;
};
