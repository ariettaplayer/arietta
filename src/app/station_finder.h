// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Stations of internet radio looked for in the directory of radio-browser.info (a free and open
// directory that anybody can add stations to, run by volunteers on several servers).
//
// - **Nothing goes there unless the listener searches**: the words typed and whether they are a
//   name or a genre, nothing else. Playing a station found there tells the directory that it was
//   played (`/json/url/<id>`, which the directory asks of every program, for its counts of what
//   is liked); a station kept and played later from the radio page does not.
// - The directory's servers are found as it asks: by the DNS record `_api._tcp.radio-browser.info`,
//   in an order drawn at random, the next one where one does not answer; where that record cannot
//   be read, `all.api.radio-browser.info`, the name that leads to all of them.
// - What comes back is anybody's words: read as data of any shape, at most 4 MiB, only stations
//   with an address of http or https, names shown as plain text. Station logos are not fetched
//   (each would be a request to a server of the station's choosing).
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QStringList>

#include "app/row_model.h"

class LibraryStore;
class Playback;
class QNetworkReply;

class StationFinder : public QObject {
	Q_OBJECT
	// Rows: key (the directory's id), name, url, homepage, genre, country, codec, kbps, kept.
	Q_PROPERTY(RowModel* found READ found CONSTANT)
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	Q_PROPERTY(QString said READ said NOTIFY changed)       // what was found, or what went wrong
	Q_PROPERTY(bool failed READ failed NOTIFY changed)
public:
	static constexpr int kMost = 60;                         // stations asked for at a time

	StationFinder(LibraryStore* library, Playback* playback, QObject* parent = nullptr);

	// For tests and pictures: one server of the test's own instead of the directory's.
	void setAddress(const QString& api);

	RowModel* found() { return &found_; }
	bool busy() const { return reply_ != nullptr || looking_up_; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }

	// Looks for stations whose name (or genre, with `by_genre`) holds the words; the most
	// listened to first. A new search gives up the one before.
	Q_INVOKABLE void search(const QString& words, bool by_genre = false);
	Q_INVOKABLE void play(int row);
	Q_INVOKABLE void queue(int row, bool next);
	Q_INVOKABLE void keep(int row);                          // into the library's stations
	// What the directory gave for its stations, read (public for tests).
	static QVector<QVariantList> stations_from(const QByteArray& json);

signals:
	void changed();

private:
	void say(const QString& words, bool failed);
	void ask();                                              // the search, at the server in turn
	void tookAnswer(QNetworkReply* reply);
	void servers_then_ask();
	void clicked(const QString& key);
	QString server() const;
	void markKept();

	LibraryStore* library_;
	Playback* playback_;
	QNetworkAccessManager net_;
	RowModel found_{{"key", "name", "url", "homepage", "genre", "country", "codec", "kbps", "kept"}};
	QString fixed_;                                          // a test's server
	QStringList servers_;                                    // the directory's, in the order drawn
	int server_at_ = 0;
	bool looking_up_ = false;
	QNetworkReply* reply_ = nullptr;
	QString words_;
	bool by_genre_ = false;
	QString said_;
	bool failed_ = false;
	int generation_ = 0;
};
