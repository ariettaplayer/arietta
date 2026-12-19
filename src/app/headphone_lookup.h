// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Equaliser profiles for headphones, looked up by name in the results of the AutoEq project
// (github.com/jaakkopasanen/AutoEq, MIT licence), when the listener asks for one.
//
// - **Nothing is asked until the listener looks** (Settings, Sound, "Look up your headphones").
// - What is asked: the project's list of every headphone it has profiles for (`results/INDEX.md`
//   at raw.githubusercontent.com, some 850 kB, 8,850 lines in December 2026), with nothing but
//   "Arietta/<version>". It is kept in the cache and asked for again a day later at the earliest.
//   **The words typed are looked for here, in that list: they go nowhere.** Then the one profile
//   the listener chooses (`<measurer>/<rig and kind>/<name>/<name> ParametricEQ.txt`), whose
//   address names that headphone.
// - Of the list only lines of its form are taken ("- [Name](./measurer/rig/Name) by measurer",
//   with " on rig" for some), and only where the place is three names of folders, the last the
//   headphone's own name and the first the measurer's, none "." or "..", none with a control
//   character or a backslash. So nothing in the list can lead anywhere but to a profile there.
// - A profile is read by the equaliser's own reader, must hold a filter, and is kept as a profile
//   loaded from a file is (`Playback::keepEqText`: never in the place of one that is kept), under
//   "<name> (<measurer>)", and chosen.
// - Answers are read as they come, the list to 8 MiB and a profile to 64 KiB at most, and let go
//   of beyond that. One question at a time.
#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>               // whole: QPointer of an incomplete class does not build with Qt 6.8
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>

#include <functional>
#include <vector>

class Playback;

// One profile in the project's list: the headphone's name, who measured it, the folder of the
// rig and kind ("over-ear", "711 in-ear"), and its place under `results`
// ("oratory1990/over-ear/Sennheiser HD 650").
struct HeadphoneProfile {
	QString name, measurer, rig, place;
};

// The profiles of the list, in its order; lines of any other form are passed over.
std::vector<HeadphoneProfile> parse_headphone_index(const QByteArray& index);
// Those whose name holds every word typed, capitals, accents, spaces and signs aside ("hd650"
// finds "HD 650"), the best first: the name as typed, then names that begin or end so (a model
// typed without its maker), then words that begin so, then the rest, each in the order of their
// names with numbers as numbers; within each, by the measurers AutoEq's own page names first
// (oratory1990, crinacle, Innerfidelity, Rtings), then the others, then by name. At most `most`.
std::vector<int> find_headphones(const std::vector<HeadphoneProfile>& profiles, const QString& words, int most, int* found = nullptr);
// Where a profile's file is, under `base` (the address of the project's `results`).
QString headphone_profile_address(const QString& base, const HeadphoneProfile& profile);

class HeadphoneLookup : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool busy READ busy NOTIFY changed)
	// What was found for the words last looked for: maps of `name`, `measurer`, `rig` and `index`
	// (for `take`), the best first.
	Q_PROPERTY(QVariantList results READ results NOTIFY changed)
	// How many more were found than are shown (type more of the name).
	Q_PROPERTY(int more READ more NOTIFY changed)
	// What it is doing or found, or what went wrong (`failed`), in a sentence.
	Q_PROPERTY(QString said READ said NOTIFY changed)
	Q_PROPERTY(bool failed READ failed NOTIFY changed)

public:
	// `cache`: the folder the list is kept in between starts ("": kept only while Arietta runs).
	HeadphoneLookup(Playback* playback, const QString& cache, QObject* parent = nullptr);
	~HeadphoneLookup() override;

	// Another address than the project's `results` on GitHub: for tests and pictures.
	void setAddress(const QString& base) { base_ = base; }

	bool busy() const { return reply_ != nullptr; }
	QVariantList results() const { return results_; }
	int more() const { return more_; }
	QString said() const { return said_; }
	bool failed() const { return failed_; }

	// Looks for the words in the list, asking for the list first where it is not here or a day old.
	Q_INVOKABLE void search(const QString& words);
	// Fetches the profile of `results[index]`'s index, keeps it among the profiles and chooses it.
	Q_INVOKABLE void take(int index);

signals:
	void changed();

private:
	void say(const QString& words, bool failed);
	void ask(const QString& address, qint64 largest, std::function<void(int status, const QByteArray& body, bool cut, const QString& error)> done);
	bool load_kept();                     // the list in the cache, if a day has not passed
	void show(const QString& words);

	Playback* playback_;
	QString cache_, base_;
	QNetworkAccessManager net_;
	QPointer<QNetworkReply> reply_;
	std::vector<HeadphoneProfile> profiles_;
	qint64 loaded_at_ = 0;                // seconds since the epoch the list was fetched
	QString words_;                       // what is looked for once the list is here
	QVariantList results_;
	int more_ = 0;
	QString said_;
	bool failed_ = false;
};
