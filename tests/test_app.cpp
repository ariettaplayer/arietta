// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The app without its window: the library and what plays as the window sees them, on the output
// that plays into nothing. No sound is made and no screen is needed.
#include "app/profiles.h"
#include <gtest/gtest.h>

#include <QApplication>
#include <QColor>
#include <QDateTime>
#include <QFileInfo>
#include <QSet>
#include <QTest>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QEvent>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QBuffer>
#include <QHostInfo>
#include <QImage>
#include <QTcpServer>
#include <QCryptographicHash>
#include <QtNetwork/qtnetworkglobal.h>
#if QT_CONFIG(ssl)
#include <QSslConfiguration>
#endif
#include <QScopeGuard>
#include <QSignalSpy>
#include <QUrlQuery>
#include <QTcpSocket>
#include <QSysInfo>
#include <QThread>
#include <QTemporaryDir>
#include <QUrl>

#include <chrono>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <clocale>
#include <cstring>
#include <cmath>
#include <random>
#include <filesystem>
#include <thread>
#include <QRegularExpression>
#include <functional>
#include <tuple>

#include "app/languages.h"
#include "app/cover_provider.h"
#include "app/discs.h"
#include "app/file_manager.h"
#include "app/ripper.h"
#include "engine/loudness.h"
#include "engine/qr_code.h"
#include "engine/dither.h"
#include "engine/pcm_to_dsd.h"
#include "engine/accuraterip.h"
#include "engine/rip_drive.h"
#include "app/instance.h"
#include "app/library_store.h"
#include "app/lastfm.h"
#include "app/listenbrainz.h"
#include "app/station_finder.h"
#include "app/stay_awake.h"
#include "app/system_media.h"
#include "app/app_folders.h"
#include "app/window_place.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include "app/lookup_client.h"
#include "app/lyrics_lookup.h"
#include "app/headphone_lookup.h"
#include "app/release_watch.h"
#include "app/tools.h"
#include "app/servers.h"
#include "fake_catalogue.h"
#include "engine/server_track.h"
#include "app/playback.h"
#include "app/spectral_history.h"
#include "app/vectorscope.h"
#include "app/city_light.h"
#include "flash_check.h"
#include "app/sound_art.h"
#include "app/stereo_art.h"
#include <QPainter>
#include "engine/encoder.h"
#include "engine/radio.h"
#include "fake_station.h"
#ifdef ARIETTA_FAKE_ALSA_PLUGIN
#include "fake_alsa_device.h"
#endif
#if ARIETTA_HAVE_QTDBUS
#include <QDBusConnection>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVirtualObject>
#include <QProcess>
#include <QStandardPaths>

#include "app/awake_bus.h"
#include "app/notes.h"
#endif
#include "library/profile_backup.h"
#include "library/names_job.h"
#include "library/scanner.h"
#include "library/tags.h"
#include "app/remote.h"
#include "app/typeface.h"
#include "engine/http_lite.h"
#include "engine/net.h"
#include "library/db.h"
#include "engine/tls_stream.h"
#include "engine/null_output.h"
#include "engine/session.h"
#include "engine/speed.h"
#include "engine/endpoint_server.h"
#include "fake_airplay.h"
#include "fake_output.h"
#include "fake_cast.h"
#include "fake_renderer.h"
#include "tag_test_files.h"
#include "mp2_tone.h"
#include "test_files.h"
#include "cd_test_image.h"
#include "engine/cd_drive.h"
#include "engine/system_audio.h"

namespace fs = std::filesystem;
using test_files::Bytes;

namespace {

// Lets the app's own events happen until something is so, or time is up.
bool until(const std::function<bool()>& what, int ms = 6000) {
	QElapsedTimer clock;
	clock.start();
	while (!what()) {
		if (clock.elapsed() > ms) return false;
		QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
		QCoreApplication::sendPostedEvents();
	}
	return true;
}

// A library file over a folder with one album of two tracks (one and a half seconds and one second).
struct Shelf {
	fs::path dir;
	QString db, state;
	const bool sounds;                     // its tracks are noise, each its own; else silence, which no signature is sure of
	explicit Shelf(const std::string& name, bool with_sound = false) : sounds(with_sound) {
		dir = test_files::temp_dir() / name;
		fs::remove_all(dir);
		put("App Band - App Album (2020)/01 - First.wav", 1.5);
		put("App Band - App Album (2020)/02 - Second.wav", 1.0);
		db = QString::fromStdString((dir / "library.db").generic_string());
		state = QString::fromStdString((dir / "state.json").generic_string());
		arietta::Library library(db.toStdString());
		library.add_root((dir / "music").generic_string());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	// A track of that length, in the music folder.
	void put(const std::string& inside, double seconds, unsigned channels = 1) {
		const fs::path path = dir / "music" / inside;
		fs::create_directories(path.parent_path());
		Bytes pcm((size_t)(seconds * 8000) * 2 * channels, 0);
		if (sounds) {
			uint32_t noise = (uint32_t)std::hash<std::string>{}(inside) | 1;
			for (uint8_t& b : pcm) b = (uint8_t)((noise = noise * 1664525u + 1013904223u) >> 24);
		}
		const Bytes wav = test_files::wav(channels, 8000, 16, pcm);
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
	}
};

OutputChoice nowhere() {
	OutputChoice o;
	o.kind = QStringLiteral("none");
	o.given = true;
	return o;
}

}  // namespace

// Songs still in the queue when their folder is taken out are no longer the library's. The number they
// had in it was given to the next folder's music: plays, ratings and the level went there.
TEST(App, MusicOfAFolderTakenOutIsNotTakenForAnothers) {
	using namespace arietta;
	Shelf shelf("taken-out");
	const std::string other = (shelf.dir / "other").generic_string();
	for (const char* name : {"Quiet Trio - Quiet Album (1999)/01 - Quiet One.wav", "Quiet Trio - Quiet Album (1999)/02 - Quiet Two.wav"}) {
		shelf.put(name, 1.0);
		fs::create_directories((fs::path(other) / name).parent_path());
		fs::rename(shelf.dir / "music" / name, fs::path(other) / name);
	}
	const auto measured = [&] {
		Library library(shelf.db.toStdString());
		std::vector<Library::TrackLoudness> rows;
		for (const TrackRow& t : library.tracks_of_albums()) rows.push_back({t.id, -40.0, 0.02});
		library.store_loudness(rows, -40.0, 0.02);
	};
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		const QString first = library.folders().at(0);
		library.removeFolder(first);
		library.addFolder(QUrl::fromLocalFile(QString::fromStdString(other)));
		library.waitForScan();
		ASSERT_EQ(library.albums()->count(), 1);
		playback.playEntry(playback.queue()->value(0, "entryId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		playback.rateWhatPlays(4);
		EXPECT_TRUE(playback.message().contains("Only a track of the library")) << playback.message().toStdString();
		ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));         // "First" was heard to its end
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		for (const TrackRow& t : library.own().tracks_of_albums()) {
			EXPECT_EQ(t.rating, 0) << t.title;
			EXPECT_EQ(t.play_count, 0) << t.title;
		}
		playback.setLevelMode(1);
		library.stopMeasuring();
		library.waitForMeasuring();
	}
	measured();
	const std::string state = shelf.state.toStdString();
	for (const char* file : {"", ".queue"}) fs::copy_file(state + file, state + file + ".then");
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		ASSERT_TRUE(until([&] { return playback.waiting(); }));
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().isEmpty(); }));
		EXPECT_FALSE(playback.pathText().contains("by Arietta (")) << playback.pathText().toStdString();
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
	}
	// A library begun anew beside the same state file counts from one again: an entry is what lies in its place.
	for (const char* file : {"", ".queue"}) fs::copy_file(state + file + ".then", state + file, fs::copy_options::overwrite_existing);
	fs::remove(shelf.db.toStdString());
	{
		Library anew(shelf.db.toStdString());
		ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		anew.add_root(other);
		scan(anew, options);
		anew.add_root((shelf.dir / "music").generic_string());
		scan(anew, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return playback.waiting(); }));
	for (int i = 0; i < playback.queue()->count(); ++i) {
		TrackRow t;
		ASSERT_TRUE(library.own().track(playback.queue()->value(i, "trackId").toLongLong(), t)) << i;
		EXPECT_EQ(QString::fromStdString(t.title), playback.queue()->value(i, "title").toString());
	}
}

TEST(App, NewSearchReplacesOlderResults) {
	Shelf shelf("search-again");
	LibraryStore library(shelf.db);
	int answers = 0;
	QObject::connect(library.foundTracks(), &RowModel::countChanged, [&] { ++answers; });
	library.search("First");
	library.cancelSearch();
	library.search("Second");
	ASSERT_TRUE(until([&] { return answers != 0; }));
	EXPECT_EQ(library.foundTracks()->value(0, "title").toString(), "Second");
	EXPECT_EQ(answers, 1);
	library.search("First");
	library.search("missing");
	ASSERT_TRUE(until([&] { return answers > 1; }));
	EXPECT_EQ(library.foundTracks()->count(), 0);
	EXPECT_EQ(answers, 2);
}

TEST(App, ShowsTheLibraryAndPlaysFromIt) {
	Shelf shelf("app-plays");
	LibraryStore library(shelf.db);
	ASSERT_EQ(library.albums()->count(), 1);
	EXPECT_EQ(library.albums()->value(0, "title").toString(), "App Album");
	EXPECT_EQ(library.albums()->value(0, "artist").toString(), "App Band");
	EXPECT_EQ(library.albums()->value(0, "year").toInt(), 2020);
	EXPECT_FALSE(library.empty());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	library.openAlbum(album);
	ASSERT_EQ(library.albumTracks()->count(), 2);
	EXPECT_EQ(library.albumTracks()->value(1, "title").toString(), "Second");
	library.search("sec");
	EXPECT_TRUE(until([&] { return library.foundTracks()->count() == 1; }));
	EXPECT_EQ(LibraryStore::timeText(75), "1:15");
	EXPECT_EQ(LibraryStore::timeText(3725), "1:02:05");

	Playback playback(&library, {}, nowhere());
	EXPECT_FALSE(playback.playing());
	EXPECT_FALSE(playback.waiting());
	playback.playAlbum(album, 1);                                 // from the second track
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	EXPECT_EQ(playback.title(), "Second");
	EXPECT_EQ(playback.artist(), "App Band");
	EXPECT_EQ(playback.albumTitle(), "App Album");
	EXPECT_EQ(playback.albumId(), album);
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.currentIndex(), 1);
	EXPECT_TRUE(playback.queue()->value(1, "current").toBool());
	EXPECT_EQ(playback.pathText(), "no sound: playing into nothing");
	EXPECT_FALSE(playback.bitPerfect());
	// It plays out; then "play" would begin the queue again, and the play was counted.
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	EXPECT_TRUE(playback.waiting());
	EXPECT_EQ(playback.currentIndex(), 0);
	EXPECT_EQ(playback.title(), "First");
	ASSERT_TRUE(until([&] {
		arietta::Library check(shelf.db.toStdString());
		arietta::TrackRow t;
		return check.track(library.albumTracks()->value(1, "trackId").toLongLong(), t) && t.play_count == 1;
	}));
}

TEST(App, MonoReachesTheNewSessionEvenWhenItsSettingIsUnchanged) {
	Shelf shelf("app-mono");
	shelf.put("App Band - App Album (2020)/01 - First.wav", 8, 2);
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	Playback playback(&library, shelf.state, nowhere());
	playback.setMono(true);
	playback.setMixLevels(-6, -6, true);
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	const auto mixed = [&] { return playback.playing() && playback.pathText().contains("stereo mixed to mono"); };
	ASSERT_TRUE(until(mixed)) << playback.pathText().toStdString();
	playback.setDop(true);  // Reopen the same silent output, with all the same sound settings.
	ASSERT_TRUE(until([&] { return playback.position() > 0.3 && mixed(); })) << playback.pathText().toStdString();
	playback.chooseOutput("none", "second");
	EXPECT_FALSE(playback.mono());
	ASSERT_TRUE(until([&] { return playback.playing() && !mixed(); }));
	playback.setMono(true);
	ASSERT_TRUE(until(mixed));
	playback.chooseOutput("none", "");
	ASSERT_TRUE(until([&] { return playback.position() > 0.6 && mixed(); })) << playback.pathText().toStdString();
	playback.setMono(false);
	ASSERT_TRUE(until([&] { return playback.playing() && !mixed(); }));
}

// Another output while music plays: it goes on there, from where it was, with the queue as it was.
TEST(App, AnotherOutputTakesOverWhatPlays) {
	Shelf shelf("app-output");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.setVolumeDb(-10);
	playback.setRepeat(1);
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.4; }));
	const double before = playback.position();
	playback.setDop(true);                                        // a change of the output's settings is a new output
	EXPECT_TRUE(playback.dop());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > before; }));
	EXPECT_LT(playback.position(), before + 1.0);                 // from where it was, not from the start and not from somewhere else
	EXPECT_EQ(playback.title(), "First");
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_DOUBLE_EQ(playback.volumeDb(), -10);
	EXPECT_EQ(playback.repeat(), 1);
	// Paused when the output changes: it stays where it is and waits.
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.paused(); }));
	playback.setDop(false);
	ASSERT_TRUE(until([&] { return playback.waiting(); }));
	EXPECT_FALSE(playback.playing());
	EXPECT_EQ(playback.title(), "First");
	EXPECT_GT(playback.position(), 0.3);
}

// The queue, the place in it and the settings are there again at the next start.
TEST(App, RemembersBetweenStarts) {
	Shelf shelf("app-remembers");
	double left_at = 0;
	{
		LibraryStore library(shelf.db);
		OutputChoice first = nowhere();
		first.given = false;                                      // as if chosen in the app, so it is kept
		Playback playback(&library, shelf.state, first);
		playback.setVolumeDb(-20);
		playback.setRepeat(2);
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.5; }));
		left_at = playback.position();
	}
	const QJsonObject kept = [&] {
		QFile file(shelf.state);
		EXPECT_TRUE(file.open(QIODevice::ReadOnly));
		return QJsonDocument::fromJson(file.readAll()).object();
	}();
	EXPECT_EQ(kept.value("output").toObject().value("kind").toString(), "none");
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});             // no output named: the one that was kept
		ASSERT_TRUE(until([&] { return playback.waiting(); }));
		EXPECT_EQ(playback.outputKind(), "none");
		EXPECT_FALSE(playback.playing());
		EXPECT_EQ(playback.title(), "First");
		EXPECT_EQ(playback.queue()->count(), 2);
		EXPECT_GE(playback.position(), left_at - 0.01);
		EXPECT_LT(playback.position(), left_at + 0.6);
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -20.0 && playback.repeat() == 2; }));
		playback.togglePause();                                   // "play"
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() >= left_at; }));
		EXPECT_EQ(playback.title(), "First");
	}
	// The buttons go by the track that waits, before anything has played, and nothing begins by itself.
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		ASSERT_TRUE(until([&] { return playback.waiting() && playback.title() == "First"; }));
		playback.next();
		ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));
		EXPECT_DOUBLE_EQ(playback.position(), 0);
		playback.seek(0.4);
		until([] { return false; }, 100);
		EXPECT_NEAR(playback.position(), 0.4, 0.01);
		playback.previous();
		ASSERT_TRUE(until([&] { return playback.title() == "First"; }));
		EXPECT_FALSE(playback.playing());
		EXPECT_TRUE(playback.queue()->value(0, "current").toBool());
		EXPECT_FALSE(playback.queue()->value(1, "current").toBool());
		playback.next();
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.playing(); }));
		EXPECT_EQ(playback.title(), "Second");
	}
	// A state file that is no state file is passed over.
	{
		QFile file(shelf.state);
		ASSERT_TRUE(file.open(QIODevice::WriteOnly));
		file.write("{ this is not");
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	EXPECT_FALSE(playback.waiting());
	EXPECT_EQ(playback.queue()->count(), 0);
}

// A list that changes tells its views what differs, not "everything is new": a view stays where it is.
TEST(App, AListThatChangesSaysOnlyWhatDiffers) {
	RowModel model({"id", "name"});
	int resets = 0, inserted = 0, removed = 0, changed = 0;
	QObject::connect(&model, &QAbstractItemModel::modelReset, [&] { ++resets; });
	QObject::connect(&model, &QAbstractItemModel::rowsInserted, [&](const QModelIndex&, int first, int last) { inserted += last - first + 1; });
	QObject::connect(&model, &QAbstractItemModel::rowsRemoved, [&](const QModelIndex&, int first, int last) { removed += last - first + 1; });
	QObject::connect(&model, &QAbstractItemModel::dataChanged, [&](const QModelIndex& first, const QModelIndex& last) { changed += last.row() - first.row() + 1; });
	const auto rows = [](std::initializer_list<std::pair<int, const char*>> list) {
		QVector<QVariantList> out;
		for (const auto& [id, name] : list) out.push_back({id, QString::fromLatin1(name)});
		return out;
	};
	const auto names = [&] {
		QString all;
		for (int i = 0; i < model.count(); ++i) all += model.value(i, "name").toString();
		return all;
	};
	model.update(rows({{1, "a"}, {2, "b"}, {3, "c"}}));          // from nothing: there is nothing to keep
	EXPECT_EQ(resets, 1);
	model.update(rows({{1, "a"}, {2, "b"}, {3, "c"}}));
	EXPECT_EQ(resets + inserted + removed + changed, 1);          // the same again: not a word
	model.update(rows({{1, "a"}, {2, "B"}, {3, "c"}}));
	EXPECT_EQ(changed, 1);
	EXPECT_EQ(names(), "aBc");
	model.update(rows({{0, "z"}, {1, "a"}, {3, "C"}, {4, "d"}, {5, "e"}}));
	EXPECT_EQ(resets, 1);
	EXPECT_EQ(inserted, 3);
	EXPECT_EQ(removed, 1);
	EXPECT_EQ(changed, 2);
	EXPECT_EQ(names(), "zaCde");
	model.update(rows({{5, "e"}}));
	EXPECT_EQ(removed, 5);
	EXPECT_EQ(names(), "e");
	model.update(rows({{4, "d"}, {5, "e"}, {6, "f"}}));
	EXPECT_EQ(inserted, 5);
	EXPECT_EQ(names(), "def");
	EXPECT_EQ(resets, 1);
	model.update(rows({{6, "f"}, {4, "d"}}));                     // another order: that is a new list
	EXPECT_EQ(resets, 2);
	EXPECT_EQ(names(), "fd");
	model.update(rows({{7, "g"}, {7, "h"}}));                     // rows that cannot be told apart
	EXPECT_EQ(resets, 3);
	EXPECT_EQ(names(), "gh");
	model.update({});
	EXPECT_EQ(resets, 4);
	EXPECT_EQ(model.count(), 0);
}

// Music put into a watched folder is in the lists a moment later, and what is deleted is gone from them.
TEST(App, WhatChangesInTheFoldersIsTakenIn) {
	if (!arietta::FolderWatch::available()) GTEST_SKIP() << "this system has no folder watch";
	Shelf shelf("app-watch");
	LibraryStore library(shelf.db);
	arietta::FolderWatch::Options quick;
	quick.quiet = std::chrono::milliseconds(100);
	library.watchFolders(quick);
	library.waitForScan();
	ASSERT_EQ(library.albums()->count(), 1);
	EXPECT_FALSE(library.watchText().isEmpty());
	int resets = 0;
	QObject::connect(library.albums(), &QAbstractItemModel::modelReset, [&] { ++resets; });
	// A second album.
	shelf.put("Other Band - Other Album (2021)/01 - Elsewhere.wav", 0.5);
	ASSERT_TRUE(until([&] { return library.albums()->count() == 2; }));
	EXPECT_EQ(library.albums()->value(1, "title").toString(), "Other Album");
	EXPECT_EQ(resets, 0);                                         // the list was added to, not made anew
	// A track more in the album that is open.
	library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_EQ(library.albumTracks()->count(), 2);
	shelf.put("App Band - App Album (2020)/03 - Third.wav", 0.5);
	ASSERT_TRUE(until([&] { return library.albumTracks()->count() == 3; }));
	EXPECT_EQ(library.albumTracks()->value(2, "title").toString(), "Third");
	// And an album less.
	fs::remove_all(shelf.dir / "music" / "Other Band - Other Album (2021)");
	ASSERT_TRUE(until([&] { return library.albums()->count() == 1; }));
	EXPECT_EQ(resets, 0);
	library.waitForScan();
}

// What needs a look (Settings, Library), in four kinds, each counted and listed with its places and
// reasons: library folders the last scan could not reach, files gone, files that cannot be read,
// albums without a picture. A folder that cannot be reached is left as it was: none of its music
// counts as gone. Nothing of it asks the internet.
TEST(App, WhatNeedsALookIsListed) {
	Shelf shelf("app-issues");
	const fs::path away = shelf.dir / "away";
	{
		const Bytes wav = test_files::wav(1, 8000, 16, Bytes(8000 * 2, 0));
		fs::create_directories(away / "Away Band - Away Album (2019)");
		std::ofstream(away / "Away Band - Away Album (2019)" / "01 - Far.wav", std::ios::binary).write((const char*)wav.data(), (std::streamsize)wav.size());
		arietta::Library lib(shelf.db.toStdString());
		lib.add_root(away.generic_string());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	QVariantMap issues = library.issues();
	EXPECT_EQ(issues["noPicture"].toInt(), 2);
	EXPECT_EQ(issues["gone"].toInt() + issues["unreadable"].toInt() + issues["unreachable"].toInt(), 0);
	EXPECT_TRUE(issues["any"].toBool());
	const QVariantList pictures = library.issueList("noPicture");
	ASSERT_EQ(pictures.size(), 2);
	EXPECT_EQ(pictures[0].toMap()["place"].toString(), "App Album by App Band");
	EXPECT_NE(pictures[0].toMap()["albumId"].toLongLong(), 0);

	fs::remove_all(away);
	fs::remove(shelf.dir / "music" / "App Band - App Album (2020)" / "02 - Second.wav");
	std::ofstream(shelf.dir / "music" / "App Band - App Album (2020)" / "03 - Broken.flac", std::ios::binary) << std::string(4096, 'x');
	std::ofstream(shelf.dir / "music" / "App Band - App Album (2020)" / "cover.jpg", std::ios::binary) << "a picture";
	int told = 0;
	QObject::connect(&library, &LibraryStore::issuesChanged, [&] { ++told; });
	library.rescan();
	library.waitForScan();
	EXPECT_GT(told, 0);
	issues = library.issues();
	EXPECT_EQ(issues["unreachable"].toInt(), 1);
	EXPECT_EQ(issues["gone"].toInt(), 1);
	EXPECT_EQ(issues["unreadable"].toInt(), 1);
	EXPECT_EQ(issues["noPicture"].toInt(), 1);                     // the picture put beside the album counts
	const QVariantList unreachable = library.issueList("unreachable");
	ASSERT_EQ(unreachable.size(), 1);
	EXPECT_EQ(unreachable[0].toMap()["place"].toString().toStdString(), away.generic_string());
	EXPECT_TRUE(unreachable[0].toMap()["why"].toString().contains("cannot be reached"));
	const QVariantList gone = library.issueList("gone");
	ASSERT_EQ(gone.size(), 1);
	EXPECT_TRUE(gone[0].toMap()["place"].toString().endsWith("/02 - Second.wav"));
	EXPECT_TRUE(gone[0].toMap()["why"].toString().startsWith("gone since "));
	const QVariantList unreadable = library.issueList("unreadable");
	ASSERT_EQ(unreadable.size(), 1);
	EXPECT_TRUE(unreadable[0].toMap()["place"].toString().endsWith("/03 - Broken.flac"));
	EXPECT_FALSE(unreadable[0].toMap()["why"].toString().isEmpty());
	EXPECT_TRUE(unreadable[0].toMap()["file"].toBool());
	EXPECT_EQ(library.issueList("noPicture")[0].toMap()["place"].toString(), "Away Album by Away Band");
	// The album of the folder that cannot be reached is still there, its track with it.
	bool kept = false;
	for (int i = 0; i < library.albums()->count(); ++i) kept = kept || library.albums()->value(i, "title").toString() == "Away Album";
	EXPECT_TRUE(kept);
	EXPECT_TRUE(library.issueList("nonsense").isEmpty());
}

// A library folder the last scan could not reach, found again elsewhere through Settings: what is
// there is said before anything changes; then the folder is looked for there, the queue and the
// words kept for its tracks follow it, and the scan after it finds every track where it was.
TEST(App, ALibraryFolderFoundElsewhere) {
	Shelf shelf("app-relocate", true);
	const fs::path old_place = shelf.dir / "music", new_place = shelf.dir / "moved";
	const QString old_folder = QString::fromStdString(old_place.generic_string()), new_folder = QString::fromStdString(new_place.generic_string());
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		playback.queueAlbum(album);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
		arietta::TrackRef first;
		first.path = (old_place / "App Band - App Album (2020)" / "01 - First.wav").generic_string();
		QDir().mkpath(playback.lyricsFolder());
		arietta::TrackRef second;
		second.path = (old_place / "App Band - App Album (2020)" / "02 - Second.wav").generic_string();
		const QVariantMap shifts{{kept_lyrics_name(first), 0.25}, {kept_lyrics_name(second), -0.5}, {"unrelated", 1.0}};
		playback.setSetting("lyricsShifts", shifts);
		QFile words(playback.lyricsFolder() + "/" + kept_lyrics_name(first));
		ASSERT_TRUE(words.open(QIODevice::WriteOnly));
		words.write("[00:00.50]Words\n");
		words.close();

		fs::rename(old_place, new_place);
		library.rescan();
		library.waitForScan();
		EXPECT_EQ(library.issues()["unreachable"].toInt(), 1);
		EXPECT_EQ(library.issues()["unreachableFolders"].toStringList(), QStringList{old_folder});
		EXPECT_EQ(library.albums()->count(), 1);                  // nothing of it is gone

		library.lookAtRelocation(old_folder, QUrl::fromLocalFile(new_folder));
		ASSERT_TRUE(until([&] { return library.relocation().value("state").toString() == "ready"; }));
		QVariantMap found = library.relocation();
		EXPECT_EQ(found["folder"].toString(), old_folder);
		EXPECT_EQ(found["to"].toString(), new_folder);
		EXPECT_EQ(found["known"].toInt(), 2);
		EXPECT_EQ(found["there"].toInt(), 2);
		EXPECT_EQ(found["notThere"].toInt(), 0);
		EXPECT_EQ(library.folders(), QStringList{old_folder});      // looking changes nothing
		library.forgetRelocation();
		EXPECT_TRUE(library.relocation().isEmpty());
		library.relocate();                                       // nothing to carry out
		EXPECT_EQ(playback.setting("lyricsShifts").toMap(), shifts);
		EXPECT_EQ(library.folders(), QStringList{old_folder});

		library.lookAtRelocation(old_folder, QUrl::fromLocalFile(new_folder));
		ASSERT_TRUE(until([&] { return library.relocation().value("state").toString() == "ready"; }));
		fs::rename(new_place, shelf.dir / "disconnected");
		library.relocate();
		EXPECT_TRUE(library.relocation().isEmpty());
		EXPECT_EQ(library.folders(), QStringList{old_folder});
		EXPECT_EQ(playback.setting("lyricsShifts").toMap(), shifts);
		EXPECT_TRUE(QFile::exists(words.fileName()));
		fs::rename(shelf.dir / "disconnected", new_place);
		library.lookAtRelocation(old_folder, QUrl::fromLocalFile(new_folder));
		ASSERT_TRUE(until([&] { return library.relocation().value("state").toString() == "ready"; }));
		QString from, to;
		QObject::connect(&library, &LibraryStore::relocated, [&](const QString& f, const QString& t) {
			from = f;
			to = t;
		});
		library.relocate();
		EXPECT_EQ(from, old_folder);
		EXPECT_EQ(to, new_folder);
		EXPECT_EQ(library.folders(), QStringList{new_folder});
		library.waitForScan();
		EXPECT_EQ(library.issues()["unreachable"].toInt(), 0);
		EXPECT_EQ(library.issues()["gone"].toInt(), 0);
		EXPECT_EQ(library.albums()->count(), 1);
		arietta::TrackRef moved = first;
		moved.path = (new_place / "App Band - App Album (2020)" / "01 - First.wav").generic_string();
		EXPECT_TRUE(QFile::exists(playback.lyricsFolder() + "/" + kept_lyrics_name(moved)));
		EXPECT_FALSE(QFile::exists(playback.lyricsFolder() + "/" + kept_lyrics_name(first)));
		second.path = (new_place / "App Band - App Album (2020)" / "02 - Second.wav").generic_string();
		const QVariantMap expected{{kept_lyrics_name(moved), 0.25}, {kept_lyrics_name(second), -0.5}, {"unrelated", 1.0}};
		EXPECT_EQ(playback.setting("lyricsShifts").toMap(), expected);
		// Another library folder is no place to move one to.
		const fs::path more = shelf.dir / "more";
		fs::create_directories(more);
		library.addFolder(QUrl::fromLocalFile(QString::fromStdString(more.generic_string())));
		library.waitForScan();
		library.lookAtRelocation(new_folder, QUrl::fromLocalFile(QString::fromStdString(more.generic_string())));
		EXPECT_EQ(library.relocation().value("state").toString(), "taken");
	}
	// The queue that was kept names the files where they are now.
	QFile queue(shelf.state + ".queue");
	ASSERT_TRUE(queue.open(QIODevice::ReadOnly));
	const QByteArray kept = queue.readAll();
	EXPECT_TRUE(kept.contains(QFile::encodeName(new_folder + "/App Band - App Album (2020)/01 - First.wav"))) << kept.toStdString();
	EXPECT_FALSE(kept.contains(QFile::encodeName(old_folder + "/"))) << kept.toStdString();
}

// What another computer changes in a library folder on a network share, no watch of this one
// sees: such a folder is looked through again a while after each scan. Here the watch is made to
// wait an hour before it says anything, so only the second look can find the album put there.
TEST(App, AFolderOnANetworkShareIsLookedThroughAgain) {
	Shelf share("app-share"), disk("app-not-a-share");
	qputenv("ARIETTA_TEST_NETWORK_SHARES", QByteArray::fromStdString((share.dir / "music").generic_string()));
	arietta::FolderWatch::Options slow;
	slow.quiet = std::chrono::hours(1);
	slow.at_most = std::chrono::hours(1);
	slow.look_at_shares = std::chrono::milliseconds(300);
	{
		LibraryStore library(share.db);
		library.watchFolders(slow);
		library.waitForScan();
		ASSERT_EQ(library.albums()->count(), 1);
		EXPECT_TRUE(library.watchText().contains("network share")) << library.watchText().toStdString();
		share.put("Other Band - Other Album (2021)/01 - Elsewhere.wav", 0.5);
		ASSERT_TRUE(until([&] { return library.albums()->count() == 2; }));
		library.waitForScan();
	}
	{
		LibraryStore library(disk.db);
		library.watchFolders(slow);
		library.waitForScan();
		EXPECT_FALSE(library.watchText().contains("network share"));
		disk.put("Other Band - Other Album (2021)/01 - Elsewhere.wav", 0.5);
		const auto until_then = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
		while (std::chrono::steady_clock::now() < until_then) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
		EXPECT_EQ(library.albums()->count(), 1);                  // a folder of this computer is left to its watch
		library.waitForScan();
	}
	qunsetenv("ARIETTA_TEST_NETWORK_SHARES");
}

// Playlists as the window uses them: made, filled, put in order, played, written out and taken in.
TEST(App, Playlists) {
	Shelf shelf("app-playlists");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	library.openAlbum(album);
	const qint64 second = library.albumTracks()->value(1, "trackId").toLongLong();
	const auto titles = [&] {
		QStringList all;
		for (int i = 0; i < library.playlistEntries()->count(); ++i) all.push_back(library.playlistEntries()->value(i, "title").toString());
		return all.join(", ");
	};

	const qint64 mine = library.newPlaylist("Mine");
	ASSERT_NE(mine, 0);
	ASSERT_EQ(library.playlists()->count(), 1);
	EXPECT_EQ(library.playlists()->value(0, "name").toString(), "Mine");
	library.openPlaylist(mine);
	EXPECT_EQ(library.playlistEntries()->count(), 0);
	library.addAlbumToPlaylist(mine, album);
	EXPECT_EQ(titles(), "First, Second");                         // the open playlist follows what is done to it
	EXPECT_EQ(library.playlists()->value(0, "entries").toInt(), 2);
	EXPECT_EQ(library.playlist().value("entries").toInt(), 2);
	library.addTracksToPlaylist(mine, {second});
	library.moveInPlaylist(mine, 2, 0);
	EXPECT_EQ(titles(), "Second, First, Second");
	library.removeFromPlaylist(mine, 1);
	EXPECT_EQ(titles(), "Second, Second");
	library.addTracksToPlaylist(mine, {library.albumTracks()->value(0, "trackId")});
	EXPECT_EQ(titles(), "Second, Second, First");
	EXPECT_FALSE(library.playlistEntries()->value(0, "missing").toBool());
	EXPECT_EQ(library.playlistEntries()->value(0, "artist").toString(), "App Band");

	// Played from its third entry.
	playback.playPlaylist(mine, 2);
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	EXPECT_EQ(playback.title(), "First");
	EXPECT_EQ(playback.queue()->count(), 3);
	EXPECT_EQ(playback.currentIndex(), 2);

	// The queue, kept as a playlist of its own and added to another.
	const qint64 kept = playback.saveQueueAsPlaylist("From the queue");
	ASSERT_NE(kept, 0);
	library.openPlaylist(kept);
	EXPECT_EQ(titles(), "Second, Second, First");
	playback.addQueueToPlaylist(kept);
	EXPECT_EQ(library.playlistEntries()->count(), 6);
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));

	// Out as a file and in again.
	const QString file = QString::fromStdString((shelf.dir / "mine.m3u8").generic_string());
	ASSERT_TRUE(library.exportPlaylist(mine, QUrl::fromLocalFile(file)));
	{
		QFile written(file);
		ASSERT_TRUE(written.open(QIODevice::ReadOnly));
		const QString text = QString::fromUtf8(written.readAll());
		EXPECT_TRUE(text.startsWith("#EXTM3U\n#PLAYLIST:Mine\n#EXTINF:1,App Band - Second\nmusic/App Band - App Album (2020)/02 - Second.wav\n")) << text.toStdString();
	}
	const qint64 again = library.importPlaylist(QUrl::fromLocalFile(file));
	ASSERT_NE(again, 0);
	EXPECT_TRUE(library.notice().isEmpty()) << library.notice().toStdString();
	library.openPlaylist(again);
	EXPECT_EQ(library.playlist().value("name").toString(), "Mine 2");
	EXPECT_EQ(titles(), "Second, Second, First");
	EXPECT_FALSE(library.exportPlaylist(mine, QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "no such folder" / "x.m3u").generic_string()))));
	EXPECT_FALSE(library.notice().isEmpty());
	library.dismissNotice();

	// A list from elsewhere that names a file that is not there: said, shown, and passed over when it plays.
	const QString other = QString::fromStdString((shelf.dir / "music" / "other.m3u").generic_string());
	{
		QFile list(other);
		ASSERT_TRUE(list.open(QIODevice::WriteOnly));
		list.write("gone.wav\nApp Band - App Album (2020)/01 - First.wav\n");
	}
	const qint64 partly = library.importPlaylist(QUrl::fromLocalFile(other));
	ASSERT_NE(partly, 0);
	EXPECT_TRUE(library.notice().contains("One file the playlist names is not there")) << library.notice().toStdString();
	library.openPlaylist(partly);
	EXPECT_EQ(titles(), "gone, First");
	EXPECT_TRUE(library.playlistEntries()->value(0, "missing").toBool());
	EXPECT_TRUE(library.playlistEntries()->value(0, "outside").toBool());
	playback.playPlaylist(partly, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.queue()->count() == 1; }));
	EXPECT_EQ(playback.title(), "First");
	EXPECT_EQ(library.importPlaylist(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "nothing.m3u").generic_string()))), 0);

	// Another name, and gone.
	library.renamePlaylist(partly, "Partly there");
	EXPECT_EQ(library.playlist().value("name").toString(), "Partly there");
	const int before = library.playlists()->count();
	library.removePlaylist(partly);
	EXPECT_EQ(library.playlists()->count(), before - 1);
	EXPECT_TRUE(library.playlist().isEmpty());
}

// "Stop after this" from the window, and the ways of shuffling.
// Playlists that keep themselves by a rule: tried out, made, played, and following the library.
// A playlist file in a music folder is on the playlists page by itself after a scan: played like
// any, changed only by its file, copied to be changed here.
TEST(App, PlaylistsFoundInTheMusicFolders) {
	Shelf shelf("app-found-lists");
	{
		const fs::path list = shelf.dir / "music" / "Lists" / "Short.m3u";
		fs::create_directories(list.parent_path());
		std::FILE* f = std::fopen(list.generic_string().c_str(), "wb");
		std::fputs("#EXTM3U\n../App Band - App Album (2020)/02 - Second.wav\n", f);
		std::fclose(f);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	EXPECT_EQ(library.playlists()->count(), 0);
	library.rescan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.playlists()->count() == 1; }, 20000));
	EXPECT_EQ(library.playlists()->value(0, "name").toString(), "Short");
	EXPECT_TRUE(library.playlists()->value(0, "found").toBool());
	EXPECT_EQ(library.playlists()->value(0, "file").toString(), QDir::toNativeSeparators(QString::fromStdString((shelf.dir / "music/Lists/Short.m3u").generic_string())));
	const qint64 found = library.playlists()->value(0, "playlistId").toLongLong();
	library.openPlaylist(found);
	EXPECT_TRUE(library.playlist().value("found").toBool());
	ASSERT_EQ(library.playlistEntries()->count(), 1);
	EXPECT_EQ(library.playlistEntries()->value(0, "title").toString(), "Second");
	// Changed only by its file.
	library.renamePlaylist(found, "Other");
	library.removeFromPlaylist(found, 0);
	library.removePlaylist(found);
	ASSERT_EQ(library.playlists()->count(), 1);
	EXPECT_EQ(library.playlists()->value(0, "name").toString(), "Short");
	EXPECT_EQ(library.playlistEntries()->count(), 1);
	playback.playPlaylist(found, 0);
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	EXPECT_EQ(playback.title(), "Second");
	// A copy of one's own comes first, and can be changed.
	const qint64 copy = library.copyPlaylist(found);
	ASSERT_NE(copy, 0);
	ASSERT_EQ(library.playlists()->count(), 2);
	EXPECT_EQ(library.playlists()->value(0, "playlistId").toLongLong(), copy);
	EXPECT_FALSE(library.playlists()->value(0, "found").toBool());
	library.openPlaylist(copy);
	library.removeFromPlaylist(copy, 0);
	EXPECT_EQ(library.playlistEntries()->count(), 0);
}

// The counts of the lists that keep themselves come from a thread; one asked for before the last of
// those lists was removed does not bring it back.
TEST(App, ARemovedPlaylistDoesNotComeBackWithALateCount) {
	Shelf shelf("app-late-count");
	qint64 id = 0;
	{
		LibraryStore library(shelf.db);
		id = library.newSmartPlaylist("Rated", "rated");
		ASSERT_NE(id, 0);
	}
	LibraryStore library(shelf.db, nullptr, true);     // as the window starts: the counts come later
	ASSERT_EQ(library.playlists()->count(), 1);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));   // counted, and the answer on its way
	library.removePlaylist(id);
	EXPECT_EQ(library.playlists()->count(), 0);
	bool back = false;
	QObject::connect(library.playlists(), &QAbstractItemModel::rowsInserted, &library, [&] { back = true; });
	QObject::connect(library.playlists(), &QAbstractItemModel::modelReset, &library, [&] { back = back || library.playlists()->count() > 0; });
	for (int i = 0; i < 30; ++i) {
		QCoreApplication::processEvents();
		ASSERT_EQ(library.playlists()->count(), 0) << i;
		ASSERT_FALSE(back) << i;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
}

TEST(App, PlaylistsThatKeepThemselves) {
	Shelf shelf("app-smart");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
	const qint64 first = library.albumTracks()->value(0, "trackId").toLongLong();
	const qint64 second = library.albumTracks()->value(1, "trackId").toLongLong();
	const auto titles = [](RowModel* list) {
		QStringList all;
		for (int i = 0; i < list->count(); ++i) all.push_back(list->value(i, "title").toString());
		return all.join(", ");
	};
	// A rule tried out: how much it finds, and what, to look at before it is kept.
	QVariantMap tried = library.tryRule("length > 1.2", true);
	EXPECT_TRUE(tried.value("ok").toBool());
	EXPECT_EQ(tried.value("tracks").toInt(), 1);
	EXPECT_EQ(titles(library.ruleTracks()), "First");
	tried = library.tryRule("", true);
	EXPECT_EQ(tried.value("tracks").toInt(), 2);
	EXPECT_EQ(titles(library.ruleTracks()), "First, Second");
	// A text that is none: why, and where, counted in letters as the window counts them.
	tried = library.tryRule("title has \"é\" and lenght > 1", true);
	EXPECT_FALSE(tried.value("ok").toBool());
	EXPECT_EQ(tried.value("at").toInt(), 18);
	EXPECT_TRUE(tried.value("error").toString().contains("lenght"));
	EXPECT_EQ(library.ruleTracks()->count(), 0);
	EXPECT_EQ(library.newSmartPlaylist("Broken", "lenght > 1"), 0);
	EXPECT_EQ(library.playlists()->count(), 0);

	library.rate(second, 9);
	const qint64 rated = library.newSmartPlaylist("Rated", "rated order by rating down");
	ASSERT_NE(rated, 0);
	const qint64 by_hand = library.newPlaylist("By hand");
	ASSERT_EQ(library.playlists()->count(), 2);
	EXPECT_FALSE(library.playlists()->value(0, "smart").toBool());         // "By hand" comes first by name
	EXPECT_TRUE(library.playlists()->value(1, "smart").toBool());
	EXPECT_EQ(library.playlists()->value(1, "entries").toInt(), 1);
	library.openPlaylist(rated);
	EXPECT_TRUE(library.playlist().value("smart").toBool());
	EXPECT_EQ(library.playlist().value("rule").toString(), "rated order by rating down");
	EXPECT_EQ(titles(library.playlistEntries()), "Second");
	// Nothing is put into it by hand, or taken out.
	library.addTracksToPlaylist(rated, {first});
	library.removeFromPlaylist(rated, 0);
	EXPECT_EQ(titles(library.playlistEntries()), "Second");
	// A rating changes what it holds: the open list and the count follow a moment later, by themselves.
	library.rate(first, 10);
	ASSERT_TRUE(until([&] { return library.playlistEntries()->count() == 2; }, 5000));
	EXPECT_EQ(titles(library.playlistEntries()), "First, Second");
	EXPECT_EQ(library.playlists()->value(1, "entries").toInt(), 2);
	// It plays like any playlist, in its order.
	playback.playPlaylist(rated, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.queue()->value(1, "title").toString(), "Second");
	playback.stop();
	// Another rule.
	EXPECT_FALSE(library.setPlaylistRule(rated, "rated order by"));
	EXPECT_EQ(library.playlist().value("rule").toString(), "rated order by rating down");
	EXPECT_TRUE(library.setPlaylistRule(rated, "rating < 5"));
	EXPECT_EQ(library.playlist().value("rule").toString(), "rating < 5");
	EXPECT_EQ(titles(library.playlistEntries()), "Second");
	EXPECT_FALSE(library.setPlaylistRule(by_hand, "rated"));
	library.openPlaylist(by_hand);
	EXPECT_FALSE(library.playlist().value("smart").toBool());
	// Kept in the library like the rest: there at the next start.
	LibraryStore again(shelf.db);
	ASSERT_EQ(again.playlists()->count(), 2);
	EXPECT_TRUE(again.playlists()->value(1, "smart").toBool());
	EXPECT_EQ(again.playlists()->value(1, "entries").toInt(), 1);
}

TEST(App, StopsAfterThisTrackAndShufflesTwoWays) {
	Shelf shelf("app-stop-after");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.toggleStopAfter();                                   // nothing plays: nothing to stop after
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	EXPECT_FALSE(playback.stopAfter());
	playback.toggleStopAfter();
	ASSERT_TRUE(until([&] { return playback.stopAfter(); }));
	// The first track is a second and a half long; then it is quiet, and "play" would go on with the second.
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	EXPECT_TRUE(playback.waiting());
	EXPECT_FALSE(playback.stopAfter());
	EXPECT_EQ(playback.currentIndex(), 1);
	EXPECT_EQ(playback.title(), "Second");
	EXPECT_DOUBLE_EQ(playback.position(), 0);
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Second"; }));

	EXPECT_EQ(playback.shuffleMode(), 0);
	playback.cycleShuffle();
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 1; }));
	EXPECT_TRUE(playback.shuffle());
	playback.cycleShuffle();
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 2; }));
	EXPECT_TRUE(playback.shuffle());
	playback.cycleShuffle();
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 0; }));
	EXPECT_FALSE(playback.shuffle());
}

// Shuffling stays as it was when the output changes (another session), and at the next start.
// Until 2026-12-06 both began with shuffling off and the queue in its shuffled order.
// A state file that cannot be read (cut short, edited by hand, or written by a later Arietta) is
// set aside as it is, never written over: it holds the servers' and ListenBrainz's tokens, the
// phones let in and every output's settings. The bar says where it went. Until 2026-12-11 the
// app began with its own settings without a word and wrote over the file at the first save.
TEST(App, AStateFileThatCannotBeReadIsSetAside) {
	Shelf shelf("app-state-unread");
	LibraryStore library(shelf.db);
	const auto bytes_of = [](const QString& file) {
		QFile f(file);
		return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
	};
	const auto write = [](const QString& file, const QByteArray& bytes) {
		QFile f(file);
		ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
		f.write(bytes);
	};
	const QString unread = shelf.state + QStringLiteral(".unread");
	for (const QByteArray& kept : {QByteArray(R"({"version": 2, "settings": {"listenbrainz": "a token"}})"), QByteArray("{\"version\": 1, \"settings\": {\"listen")}) {
		QFile::remove(unread);
		write(shelf.state, kept);
		write(shelf.state + QStringLiteral(".queue"), "[]");
		{
			Playback playback(&library, shelf.state, nowhere());
			EXPECT_TRUE(playback.message().contains(unread)) << playback.message().toStdString();
			if (kept.contains("\"version\": 2")) EXPECT_TRUE(playback.message().contains(QStringLiteral("later Arietta"))) << playback.message().toStdString();
			playback.setSetting(QStringLiteral("something"), 1);         // saves
		}
		EXPECT_EQ(bytes_of(unread), kept);
		EXPECT_EQ(bytes_of(shelf.state + QStringLiteral(".queue.unread")), QByteArray("[]"));
		EXPECT_TRUE(QFile::exists(shelf.state));                         // a new one of its own
	}
	// A file it reads is not set aside.
	QFile::remove(unread);
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_TRUE(playback.message().isEmpty()) << playback.message().toStdString();
	}
	EXPECT_FALSE(QFile::exists(unread));
}

// An output named on the command line is for that run: the one chosen in the app stays the choice,
// until another is chosen there.
TEST(App, AnOutputNamedForOneRunIsNotKept) {
	Shelf shelf("app-output-given");
	LibraryStore library(shelf.db);
	const auto kept = [&] {
		QFile file(shelf.state);
		EXPECT_TRUE(file.open(QIODevice::ReadOnly));
		return QJsonDocument::fromJson(file.readAll()).object().value("output").toObject().value("id").toString();
	};
	OutputChoice chosen = nowhere(), named = nowhere();
	chosen.given = false;
	chosen.id = QStringLiteral("chosen");
	named.id = QStringLiteral("named");
	{ Playback playback(&library, shelf.state, chosen); }
	ASSERT_EQ(kept(), "chosen");
	{
		Playback playback(&library, shelf.state, named);
		EXPECT_EQ(playback.outputId(), "named");
	}
	EXPECT_EQ(kept(), "chosen");
	{
		Playback playback(&library, shelf.state, named);
		playback.chooseOutput("none", "third");
	}
	EXPECT_EQ(kept(), "third");
	{
		Playback playback(&library, shelf.state, named);
		playback.chooseOutput("none", "named");                  // the one in use already: chosen now
	}
	EXPECT_EQ(kept(), "named");
}

// "Stop after this track" goes along to another output.
TEST(App, StoppingAfterATrackOutlivesAChangeOfOutput) {
	Shelf shelf("app-stop-after-output");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.2; }));
	playback.toggleStopAfter();
	ASSERT_TRUE(until([&] { return playback.stopAfter(); }));
	const double before = playback.position();
	playback.chooseOutput("none", "another");
	ASSERT_TRUE(until([&] { return playback.playing() && playback.stopAfter() && playback.position() > before + 0.2; }));
	EXPECT_EQ(playback.title(), "First");
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	EXPECT_EQ(playback.title(), "Second");                       // where "play" goes on, unheard
	EXPECT_TRUE(playback.waiting());
	EXPECT_LT(playback.position(), 0.1);
}

// Left past its half (a play by our rule) and gone on with at the next start: one hearing, one play.
TEST(App, ATrackGoneOnWithAtTheNextStartIsOnePlay) {
	Shelf shelf("app-one-hearing");
	qint64 first = 0;
	{
		LibraryStore library(shelf.db);
		library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
		first = library.albumTracks()->value(0, "trackId").toLongLong();
		Playback playback(&library, shelf.state, nowhere());
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.9; }));
	}
	const auto plays = [&] {
		arietta::Library check(shelf.db.toStdString());
		arietta::TrackRow t;
		return check.track(first, t) ? t.play_count : -1;
	};
	EXPECT_EQ(plays(), 1);
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return playback.waiting(); }));
	EXPECT_GT(playback.position(), 0.8);
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.title() == "Second" && playback.playing(); }));
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	EXPECT_EQ(plays(), 1);
}

// A playlist that keeps itself may find another order than its page shows (one at random is another
// every day): the song clicked is the one that is heard, and the rest follows as shown.
TEST(App, TheEntryClickedInAListThatKeepsItselfIsTheOneHeard) {
	Shelf shelf("app-list-moved");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const qint64 list = library.newSmartPlaylist("Ordered", "rating < 5 order by rating down, title");
	ASSERT_NE(list, 0);
	library.openPlaylist(list);
	ASSERT_EQ(library.playlistEntries()->count(), 2);
	EXPECT_EQ(library.playlistEntries()->value(0, "title").toString(), "First");
	const qint64 entry = library.playlistEntries()->value(0, "entryId").toLongLong(), second = library.playlistEntries()->value(1, "trackId").toLongLong();
	arietta::Library(shelf.db.toStdString()).set_rating(second, 8);       // the page does not know of it yet
	playback.playPlaylist(list, 0, entry);
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	EXPECT_EQ(playback.title(), "First");
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.currentIndex(), 0);
	// From elsewhere (a phone, whose list is a stretch of its own): by the entry too, in the order of now.
	library.openPlaylist(0);
	playback.playPlaylist(list, 0, entry);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.currentIndex() == 1; }));
	EXPECT_EQ(playback.title(), "First");
}

// The picture of the album being heard, found or replaced meanwhile, is shown without another track.
TEST(App, ANewPictureOfWhatPlaysIsShownAtOnce) {
	Shelf shelf("app-cover-heard");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	playback.togglePause();
	EXPECT_TRUE(playback.cover().isEmpty());
	int said = 0;
	QObject::connect(&playback, &Playback::trackChanged, &playback, [&] { ++said; });
	QImage picture(600, 600, QImage::Format_RGB32);
	picture.fill(qRgb(200, 30, 30));
	const fs::path cover = shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png";
	ASSERT_TRUE(picture.save(QString::fromStdString(cover.generic_string())));
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !playback.cover().isEmpty(); }));
	EXPECT_GT(said, 0);
	EXPECT_EQ(playback.coverFile(), QString::fromStdString(cover.generic_string()));
}

// A recording that goes on in another kind of audio: the bar's line of what the file holds follows.
TEST(App, TheKindOfAudioShownFollowsARecordingThatChangesIt) {
	const Bytes a = test_files::mp2_tone(44100, 1, 1.0, 440), b = test_files::mp2_tone(48000, 2, 2.0, 1000);
	if (a.empty() || b.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	Shelf shelf("app-changing-kind");
	Bytes both = a;
	both.insert(both.end(), b.begin(), b.end());
	const std::string file = test_files::write_file("app-changes.mp2", both);
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.open({QUrl::fromLocalFile(QString::fromStdString(file))});
	ASSERT_TRUE(until([&] { return playback.playing() && playback.sourceText().contains("44.1"); })) << playback.sourceText().toStdString();
	ASSERT_TRUE(until([&] { return playback.sourceText().contains("48 kHz") || !playback.playing(); }));
	EXPECT_TRUE(playback.sourceText().contains("48 kHz")) << playback.sourceText().toStdString();
}

// What writing the names would do is looked at in a thread, which stops when it is told to.
TEST(App, WhatWritingTheNamesWouldDoIsLookedAtInAThread) {
	Shelf shelf("app-names-looked-at");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	library.correctAlbum(album, {{"album", "The App Album"}}, {});
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->value(0, "title").toString() == "The App Album"; }));
	const qint64 now = library.albums()->value(0, "albumId").toLongLong();
	qint64 about = 0;
	QVariantMap plan;
	QObject::connect(&library, &LibraryStore::namesPlanned, &library, [&](qint64 of, const QVariantMap& p) {
		about = of;
		plan = p;
	});
	library.lookAtNames(now);
	EXPECT_TRUE(library.writingNames());
	EXPECT_EQ(about, 0);
	ASSERT_TRUE(until([&] { return about != 0; }));
	EXPECT_EQ(about, now);
	EXPECT_EQ(plan.value("files").toInt(), 2);
	EXPECT_FALSE(library.writingNames());
	arietta::Library check(shelf.db.toStdString());
	int asked = 0;
	const arietta::NamesResult stopped = arietta::names_plan(check, 0, 0, arietta::Written::Names, [&] { return ++asked > 1; });
	EXPECT_TRUE(stopped.cancelled);
	EXPECT_EQ(stopped.written, 1u);
}

TEST(App, ShufflingIsKeptAcrossOutputsAndStarts) {
	Shelf shelf("app-shuffle-kept");
	LibraryStore library(shelf.db);
	{
		Playback playback(&library, shelf.state, nowhere());
		playback.queueAlbum(library.albums()->value(0, "albumId").toLongLong(), false);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
		playback.cycleShuffle();
		ASSERT_TRUE(until([&] { return playback.shuffleMode() == 1; }));
		playback.cycleShuffle();
		ASSERT_TRUE(until([&] { return playback.shuffleMode() == 2; }));
		playback.chooseOutput("none", "another");
		ASSERT_TRUE(until([&] { return playback.outputId() == "another"; }));
		EXPECT_EQ(playback.shuffleMode(), 2);
		EXPECT_EQ(playback.queue()->count(), 2);
	}
	Playback again(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return again.queue()->count() == 2; }));
	EXPECT_EQ(again.shuffleMode(), 2);
}

// Noise shaping (dither.h): on unless the listener says otherwise, taken at once, kept for the next start.
TEST(App, NoiseShapingIsKept) {
	Shelf shelf("app-shaping");
	LibraryStore library(shelf.db);
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_TRUE(arietta::noise_shaping());
		playback.setSetting("noiseShaping", false);
		EXPECT_FALSE(arietta::noise_shaping());
	}
	arietta::set_noise_shaping(true);
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_FALSE(arietta::noise_shaping());
		EXPECT_FALSE(playback.setting("noiseShaping", true).toBool());
		playback.setSetting("noiseShaping", true);
		EXPECT_TRUE(arietta::noise_shaping());
	}
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_TRUE(arietta::noise_shaping());
	}
}

// Crossfade (crossfade.h): off unless asked for, no longer than twelve seconds, carried to
// another output and kept for the next start.
TEST(App, ACrossfadeIsKept) {
	Shelf shelf("app-crossfade");
	LibraryStore library(shelf.db);
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_EQ(playback.crossfade(), 0.0);
		playback.setCrossfade(4, true);
		ASSERT_TRUE(until([&] { return playback.crossfade() == 4.0; }));
		EXPECT_TRUE(playback.crossfadeWithinAlbums());
		playback.setCrossfade(60, false);
		ASSERT_TRUE(until([&] { return playback.crossfade() == 12.0; }));
		playback.setCrossfade(6, false);
		ASSERT_TRUE(until([&] { return playback.crossfade() == 6.0; }));
		playback.chooseOutput("none", "another");
		ASSERT_TRUE(until([&] { return playback.outputId() == "another"; }));
		ASSERT_TRUE(until([&] { return playback.crossfade() == 6.0; }));
		EXPECT_FALSE(playback.crossfadeWithinAlbums());
	}
	Playback again(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return again.crossfade() == 6.0; }));
	EXPECT_FALSE(again.crossfadeWithinAlbums());
}

// Another speed and pitch from the window: set, stepped, said, switched off and on again, carried
// to another output and kept to the next start; what plays says it.
TEST(App, AnotherSpeedAndPitchAreKept) {
	if (!arietta::speed_available()) GTEST_SKIP() << "this build has no Rubber Band";
	Shelf shelf("app-speed");
	LibraryStore library(shelf.db);
	{
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_TRUE(playback.speedShort().isEmpty());
		playback.setSpeed(1.5);
		ASSERT_TRUE(until([&] { return playback.speed() == 1.5; }));
		EXPECT_EQ(playback.speedShort(), QString::fromUtf8("speed 1.5\u00d7"));
		EXPECT_EQ(playback.speedWords(), "At 1.5 times its speed, at its own pitch.");
		playback.stepSpeed(1);
		ASSERT_TRUE(until([&] { return playback.speed() == 1.6; }));
		playback.stepSpeed(-1);
		ASSERT_TRUE(until([&] { return playback.speed() == 1.5; }));
		playback.setPitch(-2);
		ASSERT_TRUE(until([&] { return playback.pitch() == -2; }));
		EXPECT_EQ(playback.speedWords(), "At 1.5 times its speed, 2 semitones lower.");
		EXPECT_EQ(playback.speedShort(), QString::fromUtf8("speed 1.5\u00d7, pitch \u22122"));
		// Off, and the word stays (unlit) to bring it back, saying that it is off ("pitch −1"
		// by itself was read as the pitch now).
		playback.toggleSpeed();
		ASSERT_TRUE(until([&] { return !playback.speedOn(); }));
		EXPECT_EQ(playback.speed(), 1.0);
		EXPECT_EQ(playback.speedShort(), QString::fromUtf8("speed 1.5\u00d7, pitch \u22122 off"));
		playback.toggleSpeed();
		ASSERT_TRUE(until([&] { return playback.speedOn(); }));
		EXPECT_EQ(playback.speed(), 1.5);
		EXPECT_EQ(playback.pitch(), -2);
		// Audiobooks and podcasts have a speed of their own; music plays, so the keys and the bar
		// are about the music's.
		playback.setTalkSpeed(2.0);
		ASSERT_TRUE(until([&] { return playback.talkSpeed() == 2.0; }));
		EXPECT_EQ(playback.speed(), 1.5);
		EXPECT_EQ(playback.talkWords(), "At 2 times its speed, at its own pitch.");
		playback.stepSpeedOf(true, -1);
		ASSERT_TRUE(until([&] { return playback.talkSpeed() == 1.75; }));
		EXPECT_EQ(playback.speed(), 1.5);

		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.pathStages().join("; ").contains("played at 1.5 times its speed, 2 semitones lower (Rubber Band)"); })) << playback.pathStages().join("; ").toStdString();
		EXPECT_DOUBLE_EQ(playback.pace(), 1.5);
		playback.chooseOutput("none", "another");
		ASSERT_TRUE(until([&] { return playback.outputId() == "another"; }));
		EXPECT_EQ(playback.speed(), 1.5);
		EXPECT_EQ(playback.pitch(), -2);
		EXPECT_EQ(playback.talkSpeed(), 1.75);
		EXPECT_FALSE(playback.talkNow());
		playback.stepSpeed(1);                                   // of what plays: music
		ASSERT_TRUE(until([&] { return playback.speed() == 1.6; }));
		EXPECT_EQ(playback.talkSpeed(), 1.75);
	}
	Playback again(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return again.speed() == 1.6; }));
	EXPECT_EQ(again.pitch(), -2);
	EXPECT_EQ(again.talkSpeed(), 1.75);
}

// The queue changed from outside (arietta --play-entry, --remove, --move, --clear-queue; a program
// on the socket): entries by their place as --list-queue numbers them, or by their ids.
// A change of the queue tells its views what changed, so that a list stays where it is: an entry
// taken out is a row removed, an album added its rows inserted, an entry moved a row moved. Every
// change made the model anew, which sends a list back to its top (or puts the row last clicked at
// its edge), and with a whole library queued made every row again for one taken out.
TEST(App, TheQueueTellsItsViewsOnlyWhatChanged) {
	Shelf shelf("app-queue-rows");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	for (int i = 0; i < 3; ++i) playback.queueAlbum(album, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 6; }));
	int resets = 0, removed = 0, inserted = 0, moved = 0;
	QAbstractItemModel* rows = playback.queue();
	QObject::connect(rows, &QAbstractItemModel::modelReset, [&] { ++resets; });
	QObject::connect(rows, &QAbstractItemModel::rowsRemoved, [&](const QModelIndex&, int first, int last) { removed += last - first + 1; });
	QObject::connect(rows, &QAbstractItemModel::rowsInserted, [&](const QModelIndex&, int first, int last) { inserted += last - first + 1; });
	QObject::connect(rows, &QAbstractItemModel::rowsMoved, [&] { ++moved; });
	const auto id = [&](int row) { return playback.queue()->value(row, "entryId").toLongLong(); };
	const qint64 third = id(2);
	playback.removeEntry(id(1));
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 5; }));
	EXPECT_EQ(removed, 1);
	EXPECT_EQ(id(1), third);
	playback.queueAlbum(album, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 7; }));
	EXPECT_EQ(inserted, 2);
	const qint64 last = id(6), second = id(1);
	playback.moveEntry(last, 1);
	ASSERT_TRUE(until([&] { return id(1) == last; }));
	EXPECT_EQ(id(2), second);
	EXPECT_EQ(moved, 1);
	playback.moveEntry(last, 5);   // and down again
	ASSERT_TRUE(until([&] { return id(5) == last; }));
	EXPECT_EQ(id(1), second);
	EXPECT_EQ(moved, 2);
	EXPECT_EQ(resets, 0);
	EXPECT_EQ(playback.queue()->count(), 7);
}

TEST(App, TheQueueIsChangedFromOutside) {
	Shelf shelf("app-queue-outside");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const RemoteDoors doors;
	const auto ask = [&](QJsonObject request) { return carry_out(playback, request, doors); };
	const auto titles = [&] {
		QStringList all;
		for (const QJsonValue& e : ask({{"do", "queue"}}).value("entries").toArray()) all.push_back(e.toObject().value("title").toString());
		return all.join(",");
	};
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.queueAlbum(album, false);
	playback.queueAlbum(album, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 4; }));
	const QJsonObject queue = ask({{"do", "queue"}});
	EXPECT_EQ(queue.value("version").toInt(), kInterfaceVersion);
	const QJsonArray entries = queue.value("entries").toArray();
	ASSERT_EQ(entries.size(), 4);
	EXPECT_NE(entries[0].toObject().value("id").toVariant().toLongLong(), entries[2].toObject().value("id").toVariant().toLongLong());
	EXPECT_EQ(titles(), "First,Second,First,Second");

	EXPECT_TRUE(ask({{"do", "move"}, {"entry", 2}, {"to", 1}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return titles() == "Second,First,First,Second"; })) << titles().toStdString();
	EXPECT_TRUE(ask({{"do", "remove"}, {"entry", 4}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return titles() == "Second,First,First"; })) << titles().toStdString();
	// By its id, which stays its own while the places around it change.
	const qint64 second = ask({{"do", "queue"}}).value("entries").toArray()[0].toObject().value("id").toVariant().toLongLong();
	EXPECT_TRUE(ask({{"do", "move"}, {"id", second}, {"to", 3}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return titles() == "First,First,Second"; })) << titles().toStdString();
	EXPECT_TRUE(ask({{"do", "remove"}, {"id", second}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return titles() == "First,First"; })) << titles().toStdString();

	// What is not there says what is.
	QJsonObject no = ask({{"do", "remove"}, {"entry", 9}});
	EXPECT_FALSE(no.value("ok").toBool());
	EXPECT_EQ(no.value("error").toString(), "the queue has entries 1 to 2");
	EXPECT_EQ(no.value("version").toInt(), kInterfaceVersion);
	no = ask({{"do", "move"}, {"entry", 1}, {"to", 3}});
	EXPECT_EQ(no.value("error").toString(), "an entry can be moved to a place from 1 to 2");
	no = ask({{"do", "play-entry"}, {"id", second}});
	EXPECT_EQ(no.value("error").toString(), QString("no entry of the queue has the id %1").arg(second));

	EXPECT_TRUE(ask({{"do", "play-entry"}, {"entry", 2}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.currentIndex() == 1; }));
	EXPECT_TRUE(ask({{"do", "clear"}}).value("ok").toBool());
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 0; }));
	EXPECT_EQ(ask({{"do", "remove"}, {"entry", 1}}).value("error").toString(), "the queue is empty");
}

// What --seek says, as a place.
TEST(App, WhereASeekFromTheCommandLineGoes) {
	double at = -1;
	EXPECT_TRUE(place_asked("+10", 5, &at));
	EXPECT_EQ(at, 15);
	EXPECT_TRUE(place_asked("-10", 5, &at));
	EXPECT_EQ(at, 0);
	EXPECT_TRUE(place_asked("83", 5, &at));
	EXPECT_EQ(at, 83);
	EXPECT_TRUE(place_asked("1:23", 5, &at));
	EXPECT_EQ(at, 83);
	EXPECT_TRUE(place_asked("1:02:03.5", 5, &at));
	EXPECT_EQ(at, 3723.5);
	EXPECT_FALSE(place_asked("", 5, &at));
	EXPECT_FALSE(place_asked("soon", 5, &at));
	EXPECT_FALSE(place_asked("1:75", 5, &at));
	EXPECT_FALSE(place_asked("1.5:20", 5, &at));
	EXPECT_FALSE(place_asked("1:2:3:4", 5, &at));
	EXPECT_FALSE(place_asked("+nan", 5, &at));
}

// Everything equally loud, from the window: the library measures, the setting is kept, what plays
// says what is done to it, and music that comes later is measured by itself.
// A track that could not be measured is said once: what the app measures by itself after every
// scan (a share is looked through every quarter of an hour) leaves its album until the listener
// asks ("Measure now") or Arietta starts again, instead of decoding it again and saying so again.
TEST(App, WhatCouldNotBeMeasuredIsLeftUntilAsked) {
	Shelf shelf("app-measure-failed");
	shelf.put("Band - Trouble (2021)/01 - Fine.wav", 1.0);
	shelf.put("Band - Trouble (2021)/02 - The crash.wav", 1.0);
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	// From here on the stand-in helper, which dies on a file with "crash" in its name.
	const QByteArray before = qgetenv("ARIETTA_PROBE");
	qputenv("ARIETTA_PROBE", ARIETTA_FAKE_PROBE_PATH);
	struct Back {
		QByteArray value;
		~Back() {
			if (value.isEmpty()) qunsetenv("ARIETTA_PROBE");
			else qputenv("ARIETTA_PROBE", value);
		}
	} back{before};
	library.measureLoudness();
	library.waitForMeasuring();
	EXPECT_TRUE(library.notice().contains("could not be measured")) << library.notice().toStdString();
	EXPECT_FALSE(library.loudnessText().contains("all")) << library.loudnessText().toStdString();
	library.dismissNotice();
	library.keepMeasured(true);
	library.waitForMeasuring();
	EXPECT_TRUE(library.notice().isEmpty()) << library.notice().toStdString();
	library.measureLoudness();
	library.waitForMeasuring();
	EXPECT_TRUE(library.notice().contains("could not be measured")) << library.notice().toStdString();
	library.keepMeasured(false);
}

// A folder taken out while its music is measured, and another added: what was measured is not given
// to the other's music, and that is measured too, without a scan or a start in between.
TEST(App, AFolderTakenOutWhileItIsMeasured) {
	Shelf shelf("measured-taken-out");
	const auto tones = [&](const char* folder, const char* name, double amplitude, int seconds) {
		Bytes pcm((size_t)seconds * 8000 * 2);
		for (size_t i = 0; i < pcm.size() / 2; ++i) {
			const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)i / 8000.0) * amplitude * 32767.0);
			std::memcpy(pcm.data() + i * 2, &v, 2);
		}
		const std::string first = test_files::write_file(std::string(name) + ".wav", test_files::wav(1, 8000, 16, pcm));
		for (int a = 10; a < 40; ++a) {
			const fs::path path = shelf.dir / folder / (std::string(name) + " Band - " + name + " " + std::to_string(a) + " (2020)") / ("01 - " + std::string(name) + ".wav");
			fs::create_directories(path.parent_path());
			fs::create_hard_link(first, path);
		}
	};
	tones("loud", "Loud", 0.9, 200);
	tones("quiet", "Quiet", 0.02, 5);
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	library.removeFolder(library.folders().at(0));
	library.addFolder(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "loud").generic_string())));
	library.waitForScan();
	ASSERT_EQ(library.albums()->count(), 30);
	playback.setLevelMode(1);
	ASSERT_TRUE(until([&] { return library.loudnessText().startsWith("Measuring the loudness"); }));
	library.removeFolder(library.folders().at(0));
	EXPECT_FALSE(library.measurementStopped());                // (that is for the listener to say)
	library.addFolder(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "quiet").generic_string())));
	library.waitForScan();
	ASSERT_EQ(library.albums()->count(), 30);
	library.waitForMeasuring();
	EXPECT_TRUE(library.loudnessText().contains("all 30 tracks")) << library.loudnessText().toStdString();
	int quiet = 0;
	for (const arietta::TrackRow& t : library.own().tracks_of_albums()) quiet += t.loudness.has_track && t.loudness.track_gain_db > 0;
	EXPECT_EQ(quiet, 30);
}

TEST(App, InterruptedMeasurementResumesWithoutReplayGain) {
	Shelf shelf("app-resume-loudness");
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		ASSERT_FALSE(library.measuring());
		library.measureLoudness();
		ASSERT_TRUE(library.measuring());   // close before processing the completion signal
	}
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_EQ(playback.levelMode(), 0);
		ASSERT_TRUE(library.measuring());
		library.waitForMeasuring();
		EXPECT_TRUE(library.loudnessText().contains("all 2 tracks")) << library.loudnessText().toStdString();
	}
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_FALSE(library.measuring());
		playback.setLevelMode(3);
		library.stopMeasuring();
	}
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_EQ(playback.levelMode(), 3);
		EXPECT_FALSE(library.measuring());
		library.measureLoudness();
		EXPECT_TRUE(library.measuring());
		EXPECT_FALSE(library.measurementStopped());
		library.waitForMeasuring();
	}
}

// A loud lossy file measured by the library is played lower, for its peaks alone, with levelling
// off: whoever asks why the bars are not lit is not told that "everything equally loud" is on.
TEST(App, ALossyFileLoweredForItsPeaksIsNotCalledLevelled) {
	Shelf shelf("app-lossy");
	const fs::path dir = shelf.dir / "music" / "Loud Band - Loud Album (2021)";
	fs::create_directories(dir);
	// Four seconds of noise, driven into full scale as loud masters are.
	std::mt19937 random(1);
	std::normal_distribution<double> noise(0.0, 2.0);
	Bytes audio;
	double low = 0;
	for (size_t i = 0; i < 44100 * 2 * 4; ++i) {
		low += 0.3 * (noise(random) - low);
		const auto v = (int16_t)std::lround(32767 * std::clamp(low, -1.0, 1.0));
		audio.push_back((uint8_t)v);
		audio.push_back((uint8_t)(v >> 8));
	}
	arietta::AudioFormat format;
	format.rate = 44100;
	format.channels = 2;
	format.pcm = arietta::PcmFormat::S16;
	format.bits = 16;
	{
		arietta::Encoder encoder((dir / "01 - Loud.m4a").generic_string(), format, {arietta::EncodeAs::Aac});
		encoder.write(audio.data(), audio.size());
		encoder.finish();
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.rescan();
	library.waitForScan();
	library.measureLoudness();
	library.waitForMeasuring();
	qint64 loud = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "Loud Album") loud = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_NE(loud, 0);
	EXPECT_EQ(playback.levelMode(), 0);
	playback.playAlbum(loud);
	ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().isEmpty(); }));
	ASSERT_TRUE(playback.pathText().contains("lower by Arietta (room for its peaks")) << playback.pathText().toStdString();
	EXPECT_FALSE(playback.exactWhy().contains("everything equally loud")) << playback.exactWhy().toStdString();
	EXPECT_TRUE(playback.exactWhy().contains("dB lower, so that peaks above full scale")) << playback.exactWhy().toStdString();
	// Levelled, it is that again.
	playback.setLevelMode(1);
	ASSERT_TRUE(until([&] { return playback.pathText().contains("the track's loudness"); })) << playback.pathText().toStdString();
	EXPECT_TRUE(playback.exactWhy().contains("everything equally loud")) << playback.exactWhy().toStdString();
}

TEST(App, EverythingEquallyLoud) {
	Shelf shelf("app-loud");
	// A tone of 1 kHz at a quarter of full scale in a new album: -12 LUFS by the definition of the measure.
	const auto tone = [&](const std::string& inside, double amplitude) {
		const fs::path path = shelf.dir / "music" / inside;
		fs::create_directories(path.parent_path());
		Bytes pcm(3 * 8000 * 2);
		for (size_t i = 0; i < pcm.size() / 2; ++i) {
			const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)i / 8000.0) * amplitude * 32767.0);
			std::memcpy(pcm.data() + i * 2, &v, 2);
		}
		const Bytes wav = test_files::wav(1, 8000, 16, pcm);
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
	};
	tone("Tone Band - Loud Tones (2019)/01 - Quarter.wav", 0.25);
	const auto album_called = [](LibraryStore& library, const char* title) {
		for (int i = 0; i < library.albums()->count(); ++i)
			if (library.albums()->value(i, "title").toString() == title) return library.albums()->value(i, "albumId").toLongLong();
		return (qint64)0;
	};
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, [] {
			OutputChoice o = nowhere();
			o.given = false;
			return o;
		}());
		library.rescan();
		library.waitForScan();
		ASSERT_EQ(library.albums()->count(), 2);
		EXPECT_EQ(playback.levelMode(), 0);
		EXPECT_FALSE(library.measuring());
		EXPECT_TRUE(library.loudnessText().contains("0 of 3 tracks")) << library.loudnessText().toStdString();

		// Asked for: measured in the background, and said when done.
		library.measureLoudness();
		EXPECT_TRUE(library.measuring());
		library.waitForMeasuring();
		EXPECT_FALSE(library.measuring());
		EXPECT_TRUE(library.loudnessText().contains("all 3 tracks")) << library.loudnessText().toStdString();

		// Off: the album plays as it is, and nothing is said to be done.
		const qint64 loud = album_called(library, "Loud Tones");
		ASSERT_NE(loud, 0);
		playback.playAlbum(loud);
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().isEmpty(); }));
		EXPECT_FALSE(playback.pathText().contains("by Arietta")) << playback.pathText().toStdString();
		// (The mark is not lit in these tests: they play into nothing, and the sentence for it says so.)
		EXPECT_FALSE(playback.bitPerfect());
		EXPECT_TRUE(playback.exactWhy().contains("because of what happens behind Arietta: no sound")) << playback.exactWhy().toStdString();
		// Switched on while it plays: it goes on, 6 dB lower (from -12 to -18), and says so.
		playback.setLevelMode(2);
		ASSERT_TRUE(until([&] { return playback.levelMode() == 2 && playback.pathText().contains("by Arietta"); }));
		EXPECT_TRUE(playback.pathText().startsWith("6.0 dB lower by Arietta (the album's loudness)")) << playback.pathText().toStdString();
		// The mark is not lit then, and whoever asks why is told which setting does it (it was
		// asked: the line ends with "direct and exclusive", so why no red bars?).
		EXPECT_FALSE(playback.bitPerfect());
		EXPECT_TRUE(playback.exactWhy().contains("everything equally loud") && playback.exactWhy().contains("6.0 dB lower")) << playback.exactWhy().toStdString();
		EXPECT_TRUE(playback.playing());
		EXPECT_EQ(playback.title(), "Quarter");
		// Quieter, as broadcasters make it: 5 dB further down.
		EXPECT_EQ(playback.levelTarget(), -18);
		playback.setLevelTarget(-23);
		ASSERT_TRUE(until([&] { return playback.levelTarget() == -23 && playback.pathText().startsWith("11.0 dB lower"); })) << playback.pathText().toStdString();
		playback.setLevelTarget(-20);                               // not offered: ReplayGain's
		ASSERT_TRUE(until([&] { return playback.levelTarget() == -18 && playback.pathText().startsWith("6.0 dB lower"); })) << playback.pathText().toStdString();
		playback.setLevelTarget(-23);
		ASSERT_TRUE(until([&] { return playback.pathText().startsWith("11.0 dB lower"); }));
	}
	// The setting is there again at the next start, and what the queue of last time plays is levelled.
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	ASSERT_TRUE(until([&] { return playback.levelMode() == 2 && playback.waiting(); }));
	EXPECT_EQ(playback.levelTarget(), -23);
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("by Arietta"); }));
	EXPECT_TRUE(playback.pathText().startsWith("11.0 dB lower")) << playback.pathText().toStdString();
	playback.setLevelTarget(-18);
	playback.stop();
	// While it is on, music that comes into the library is measured without anybody asking.
	library.waitForMeasuring();
	tone("Tone Band - Later Tones (2020)/01 - Eighth.wav", 0.125);
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.measuring() && library.loudnessText().contains("all 4 tracks"); })) << library.loudnessText().toStdString();
	playback.playAlbum(album_called(library, "Later Tones"));
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Eighth" && playback.pathText().contains("by Arietta"); }));
	// It measures -18.1: nothing to speak of is done to it... but what is done is said: a tenth of a dB.
	EXPECT_TRUE(playback.pathText().contains("the album's loudness")) << playback.pathText().toStdString();
	// Off again: untouched.
	playback.setLevelMode(0);
	ASSERT_TRUE(until([&] { return playback.levelMode() == 0 && !playback.pathText().contains("by Arietta"); }));
}

// An equaliser from a profile's file: taken in, in use at once, there again at the next start.
TEST(App, AnEqualiserFromAFile) {
	Shelf shelf("app-eq");
	const fs::path profiles = shelf.dir / "downloads" / "Example HP-1";
	fs::create_directories(profiles);
	const auto write = [&](const char* name, const char* content) {
		QFile file(QString::fromStdString((profiles / name).generic_string()));
		EXPECT_TRUE(file.open(QIODevice::WriteOnly));
		file.write(content);
		return QUrl::fromLocalFile(file.fileName());
	};
	const QUrl good = write("Example HP-1 ParametricEQ.txt", "Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\n"
	                                                         "Filter 3: ON XX Fc 100 Hz Gain 1 dB Q 1\n");
	const QUrl none = write("notes.txt", "this is not a profile\n");
	const OutputChoice kept_output = [] {
		OutputChoice o = nowhere();
		o.given = false;
		return o;
	}();
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		EXPECT_TRUE(playback.eqProfiles().isEmpty());
		EXPECT_EQ(playback.eqName(), "");
		// A file that holds no filters: said, and nothing changes.
		EXPECT_FALSE(playback.importEq(none));
		EXPECT_TRUE(playback.message().contains("no filters")) << playback.message().toStdString();
		playback.dismissMessage();
		EXPECT_TRUE(playback.eqProfiles().isEmpty());
		// A profile: kept beside the library under its name, and in use.
		ASSERT_TRUE(playback.importEq(good));
		EXPECT_EQ(playback.eqName(), "Example HP-1");
		EXPECT_EQ(playback.eqProfiles(), QStringList{"Example HP-1"});
		EXPECT_TRUE(fs::exists(shelf.dir / "equalisers" / "Example HP-1.txt"));
		EXPECT_TRUE(playback.message().contains("One line of the profile")) << playback.message().toStdString();     // the kind "XX"
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("equalised"); }));
		EXPECT_TRUE(playback.pathText().startsWith("equalised by Arietta (\"Example HP-1\", 2 filters, 6.1 dB lower")) << playback.pathText().toStdString();
		// Off and on again while it plays.
		playback.chooseEq("");
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("equalised"); }));
		EXPECT_EQ(playback.eqName(), "");
		playback.chooseEq("Example HP-1");
		ASSERT_TRUE(until([&] { return playback.pathText().contains("equalised"); }));
		// A name that is no profile: none.
		playback.chooseEq("no such profile");
		EXPECT_EQ(playback.eqName(), "");
		playback.chooseEq("Example HP-1");
		// A file called just "ParametricEQ.txt" is named after its folder, which may say nothing:
		// another name can be given, and what plays goes on under it.
		const fs::path desk = shelf.dir / "Desktop";
		fs::create_directories(desk);
		fs::copy_file(profiles / "Example HP-1 ParametricEQ.txt", desk / "ParametricEQ.txt");
		ASSERT_TRUE(playback.importEq(QUrl::fromLocalFile(QString::fromStdString((desk / "ParametricEQ.txt").generic_string()))));
		EXPECT_EQ(playback.eqName(), "Desktop");
		playback.dismissMessage();
		EXPECT_FALSE(playback.renameEq("Desktop", "Example HP-1"));         // taken
		EXPECT_TRUE(playback.message().contains("already")) << playback.message().toStdString();
		playback.dismissMessage();
		EXPECT_FALSE(playback.renameEq("Desktop", "  "));
		EXPECT_FALSE(playback.renameEq("Desktop", ".hidden"));
		playback.dismissMessage();
		EXPECT_EQ(playback.eqName(), "Desktop");
		ASSERT_TRUE(playback.renameEq("Desktop", "My phones / at home"));
		EXPECT_EQ(playback.eqName(), "My phones - at home");
		EXPECT_EQ(playback.eqProfiles(), (QStringList{"Example HP-1", "My phones - at home"}));
		EXPECT_FALSE(fs::exists(shelf.dir / "equalisers" / "Desktop.txt"));
		EXPECT_TRUE(fs::exists(shelf.dir / "equalisers" / "My phones - at home.txt"));
		ASSERT_TRUE(until([&] { return playback.pathText().contains("equalised by Arietta (\"My phones - at home\", 2 filters"); }));
		// One that is not in use can be renamed too, and stays out of use.
		ASSERT_TRUE(playback.renameEq("Example HP-1", "Example HP-2"));
		EXPECT_EQ(playback.eqName(), "My phones - at home");
		ASSERT_TRUE(playback.renameEq("Example HP-2", "Example HP-1"));
		playback.removeEq("My phones - at home");
		EXPECT_EQ(playback.eqName(), "");
		playback.chooseEq("Example HP-1");
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	EXPECT_EQ(playback.eqName(), "Example HP-1");
	ASSERT_TRUE(until([&] { return playback.waiting(); }));
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("equalised by Arietta"); }));
	// Forgotten: its file is gone, and nothing is filtered any more.
	playback.removeEq("Example HP-1");
	EXPECT_EQ(playback.eqName(), "");
	EXPECT_TRUE(playback.eqProfiles().isEmpty());
	EXPECT_FALSE(fs::exists(shelf.dir / "equalisers" / "Example HP-1.txt"));
	ASSERT_TRUE(until([&] { return !playback.pathText().contains("equalised"); }));
}

// What interrupted the sound on the output in use is said in the bar with the way to the report,
// counted there since a time it names, written into the report, and counted again from now on asking.
TEST(App, WhatInterruptedTheSoundIsCounted) {
	Shelf shelf("app-interruptions");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.setNoteTime(60000);
	EXPECT_FALSE(playback.diagnostics().value("any").toBool());
	EXPECT_TRUE(playback.diagnostics().value("sinceText").toString().startsWith("Since ")) << playback.diagnostics().value("sinceText").toString().toStdString();
	playback.interruptionHeard({arietta::Interruption::RanDry, 0.25, 1, {}});
	EXPECT_TRUE(playback.message().contains("0.25 s")) << playback.message().toStdString();
	EXPECT_EQ(playback.messageAction(), "report");
	playback.interruptionHeard({arietta::Interruption::Underruns, 0, 3, {}});
	playback.interruptionHeard({arietta::Interruption::RanDry, 0.5, 1, {}});
	playback.interruptionHeard({arietta::Interruption::CarriedOn, 0, 1, "the device went away"});
	const QVariantMap d = playback.diagnostics();
	EXPECT_TRUE(d.value("any").toBool());
	EXPECT_EQ(d.value("ranDry").toInt(), 2);
	EXPECT_DOUBLE_EQ(d.value("ranDrySeconds").toDouble(), 0.75);
	EXPECT_EQ(d.value("underruns").toULongLong(), 3u);
	EXPECT_EQ(d.value("carriedOn").toInt(), 1);
	EXPECT_EQ(d.value("failed").toInt(), 0);
	ASSERT_EQ(d.value("lines").toStringList().size(), 4);
	EXPECT_TRUE(d.value("lines").toStringList()[0].contains("the device went away"));   // the newest first
	// A message of another kind leads nowhere.
	playback.noteForListener(QStringLiteral("Something else"));
	EXPECT_EQ(playback.messageAction(), "");
	playback.makeReport();
	ASSERT_TRUE(until([&] { return !playback.reporting(); }));
	EXPECT_TRUE(playback.report().contains("ran dry 2 times (0.75 s of silence in all), 3 device underruns recovered, carried on after 1 failures"))
	    << playback.report().toStdString();
	playback.countAgain();
	EXPECT_FALSE(playback.diagnostics().value("any").toBool());
	EXPECT_TRUE(playback.diagnostics().value("lines").toStringList().isEmpty());
}

TEST(App, PlaybackEventsAreBoundedFilteredAndPrivate) {
	Shelf shelf("app-events");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	for (int i = 0; i < 201; ++i)
		playback.interruptionHeard({arietta::Interruption::Underruns, 0, 3, {}});
	playback.interruptionHeard({arietta::Interruption::Failed, 0, 1, "/private/Secret.wav"});
	EXPECT_EQ(playback.eventsText().count('\n'), 199);
	ASSERT_TRUE(playback.setProperty("eventFilter", "FAILED"));
	EXPECT_TRUE(playback.eventsText().contains("failed"));
	EXPECT_FALSE(playback.eventsText().contains("Secret"));
	EXPECT_FALSE(playback.eventsText().contains("underruns"));
	playback.makeReport();
	ASSERT_TRUE(until([&] { return !playback.reporting(); }));
	EXPECT_FALSE(playback.report().contains("Secret"));
	playback.clearEvents();
	EXPECT_TRUE(playback.eventsText().isEmpty());
	EXPECT_TRUE(playback.diagnostics().value("any").toBool());
}

TEST(App, BookletsAndPreviouslyGroupedAlbums) {
	Shelf shelf("app-editions");
	shelf.put("App Band - App Album (2020) SACD/01 - First.wav", 1.5);
	{
		const fs::path booklet = shelf.dir / "music" / "App Band - App Album (2020)" / "Booklet.pdf";
		std::FILE* f = std::fopen(booklet.generic_string().c_str(), "wb");
		std::fputs("%PDF-1.4\n", f);
		std::fclose(f);
	}
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	ASSERT_EQ(library.albums()->count(), 2);
	qint64 first = 0, second = 0;
	for (int i = 0; i < 2; ++i) {
		const qint64 id = library.albums()->value(i, "albumId").toLongLong();
		library.openAlbum(id);
		(library.album().value("booklets").toList().isEmpty() ? second : first) = id;
	}
	ASSERT_TRUE(first && second);
	library.openAlbum(first);
	const QVariantList booklets = library.album().value("booklets").toList();
	ASSERT_EQ(booklets.size(), 1);
	EXPECT_EQ(booklets[0].toMap().value("name").toString(), "Booklet");
	QList<QUrl> opened;
	library.setUrlOpener([&](const QUrl& url) {
		opened << url;
		return true;
	});
	library.openBooklet(booklets[0].toMap().value("path").toString());
	library.openBooklet(QString::fromStdString((shelf.dir / "library.db").generic_string()));   // nothing the page names
	ASSERT_EQ(opened.size(), 1);
	EXPECT_TRUE(opened[0].toLocalFile().endsWith("/Booklet.pdf"));
	// A saved group and the old view preference must never hide an album.
	arietta::Library saved(shelf.db.toStdString());
	saved.group_editions(first, second);
	library.setAlbumsView({{"together", true}});
	EXPECT_EQ(library.albums()->count(), 2);
	EXPECT_EQ(saved.editions_of(first).size(), 1u);
}

TEST(App, PresetsRememberReplayGainModeAndTarget) {
	Shelf shelf("app-presets-level");
	const QUrl file = QUrl::fromLocalFile(shelf.state + ".arietta-preset");
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		playback.setLevelMode(3);
		playback.setLevelTarget(-23);
		ASSERT_TRUE(playback.keepPreset("Speakers"));
		ASSERT_TRUE(playback.exportPreset("Speakers", file));
		playback.setLevelMode(0);
		playback.setLevelTarget(-18);
		EXPECT_TRUE(playback.presetName().isEmpty());
		ASSERT_TRUE(playback.keepPreset("Headphones"));
		playback.usePreset("Speakers");
		EXPECT_EQ(playback.levelMode(), 3);
		EXPECT_EQ(playback.levelTarget(), -23);
		EXPECT_TRUE(playback.message().contains("ReplayGain: off → automatic"));
		playback.usePreset("Headphones");
		EXPECT_EQ(playback.levelMode(), 0);
		EXPECT_EQ(playback.levelTarget(), -18);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	playback.usePreset("Speakers");
	EXPECT_EQ(playback.levelMode(), 3);
	EXPECT_EQ(playback.levelTarget(), -23);
	playback.usePreset("Headphones");
	ASSERT_TRUE(playback.importPreset(file));
	playback.usePreset("Speakers 2");
	EXPECT_EQ(playback.levelMode(), 3);
	EXPECT_EQ(playback.levelTarget(), -23);
	QFile old(file.toLocalFile());
	ASSERT_TRUE(old.open(QIODevice::WriteOnly));
	old.write(R"({"arietta":"preset","version":1,"name":"Old","settings":{"crossfeed":2}})");
	old.close();
	ASSERT_TRUE(playback.importPreset(file));
	playback.usePreset("Old");
	EXPECT_FALSE(playback.presets().last().toMap().value("storesLevel").toBool());
	EXPECT_EQ(playback.crossfeed(), 2);
	EXPECT_EQ(playback.levelMode(), 3);
	EXPECT_EQ(playback.levelTarget(), -23);
	playback.updatePreset("Old");
	EXPECT_TRUE(playback.presets().last().toMap().value("storesLevel").toBool());
	playback.usePreset("Headphones");
	playback.usePreset("Old");
	EXPECT_EQ(playback.levelMode(), 3);
}

// Two presets on one output, for headphones and for loudspeakers: each says what choosing it would
// change, setting by setting, and what it names that is not kept here; what belongs to the device
// (DSD over PCM, its own volume) is never part of one; a preset with nothing switched on leaves
// nothing of Arietta's in the way; presets are kept between starts and go to a file and back.
TEST(App, ListeningPresetsOnOneOutput) {
	Shelf shelf("app-presets");
	const fs::path downloads = shelf.dir / "downloads";
	fs::create_directories(downloads);
	const QString profile = QString::fromStdString((downloads / "Example HP-1 ParametricEQ.txt").generic_string());
	{
		QFile file(profile);
		ASSERT_TRUE(file.open(QIODevice::WriteOnly));
		file.write("Preamp: -3 dB\nFilter 1: ON PK Fc 220 Hz Gain 3 dB Q 0.90\n");
	}
	const QString exported = QString::fromStdString((shelf.dir / "Headphones.arietta-preset").generic_string());
	const OutputChoice kept_output = [] {
		OutputChoice o = nowhere();
		o.given = false;
		return o;
	}();
	const auto preset = [](Playback& p, const QString& name) {
		for (const QVariant& v : p.presets())
			if (v.toMap().value("name").toString() == name) return v.toMap();
		return QVariantMap{};
	};
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		playback.setNoteTime(60000);
		playback.setDop(true);                                      // a word about the device, not a sound setting
		ASSERT_TRUE(playback.importEq(QUrl::fromLocalFile(profile)));
		const QString eq = playback.eqName();
		playback.setCrossfeed(2);
		playback.setFilter(5);
		ASSERT_TRUE(playback.keepPreset(QStringLiteral("Headphones")));
		EXPECT_EQ(playback.presetName(), "Headphones");
		EXPECT_FALSE(playback.keepPreset(QStringLiteral("Headphones")));   // a name taken is said, nothing kept
		playback.chooseEq({});
		playback.setCrossfeed(0);
		playback.setFilter(0);
		EXPECT_EQ(playback.presetName(), "");
		ASSERT_TRUE(playback.keepPreset(QStringLiteral("Plain")));
		ASSERT_EQ(playback.presets().size(), 2);
		const QStringList changes = preset(playback, "Headphones").value("changes").toStringList();
		EXPECT_EQ(changes.size(), 3) << changes.join(" | ").toStdString();
		EXPECT_TRUE(changes.contains(QStringLiteral("Equaliser: off \u2192 \u201c%1\u201d").arg(eq))) << changes.join(" | ").toStdString();
		EXPECT_TRUE(changes.contains(QStringLiteral("Crossfeed: off \u2192 medium"))) << changes.join(" | ").toStdString();
		EXPECT_TRUE(changes.contains(QStringLiteral("Resampling filter: sharp \u2192 apodizing"))) << changes.join(" | ").toStdString();
		EXPECT_TRUE(preset(playback, "Plain").value("inUse").toBool());

		// Headphones: what it says, at once; the device's own settings as they were.
		playback.usePreset(QStringLiteral("Headphones"));
		EXPECT_EQ(playback.eqName(), eq);
		EXPECT_EQ(playback.crossfeed(), 2);
		playback.setMono(true);
		EXPECT_EQ(playback.filter(), 5);
		EXPECT_TRUE(playback.dop());
		EXPECT_EQ(playback.presetName(), "Headphones");
		EXPECT_TRUE(playback.message().contains("Crossfeed: off \u2192 medium")) << playback.message().toStdString();
		// Back to nothing of Arietta's: what plays goes through no stage of its own.
		playback.usePreset(QStringLiteral("Plain"));
		EXPECT_EQ(playback.eqName(), "");
		EXPECT_EQ(playback.crossfeed(), 0);
		EXPECT_TRUE(playback.mono());
		playback.setMono(false);
		EXPECT_TRUE(playback.dop());
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.2; }));
		EXPECT_TRUE(playback.pathStages().isEmpty()) << playback.pathStages().join(" | ").toStdString();
		playback.stop();

		// Written to a file; its profile goes with it.
		ASSERT_TRUE(playback.exportPreset(QStringLiteral("Headphones"), QUrl::fromLocalFile(exported)));
		// A profile it names that is no longer kept: said, and off instead.
		playback.removeEq(eq);
		EXPECT_EQ(preset(playback, "Headphones").value("missing").toStringList().size(), 1);
		playback.usePreset(QStringLiteral("Headphones"));
		EXPECT_EQ(playback.eqName(), "");
		EXPECT_EQ(playback.crossfeed(), 2);
		EXPECT_TRUE(playback.message().contains("is not kept here")) << playback.message().toStdString();
		EXPECT_TRUE(playback.renamePreset(QStringLiteral("Headphones"), QStringLiteral("Old headphones")));
		EXPECT_FALSE(playback.renamePreset(QStringLiteral("Plain"), QStringLiteral("Old headphones")));
		// Taken in again from the file: under its name, its profile kept again, not used yet.
		ASSERT_TRUE(playback.importPreset(QUrl::fromLocalFile(exported)));
		EXPECT_TRUE(playback.eqProfiles().contains(eq));
		EXPECT_EQ(playback.eqName(), "");
		EXPECT_TRUE(preset(playback, "Headphones").value("missing").toStringList().isEmpty());
		playback.removePreset(QStringLiteral("Old headphones"));
		EXPECT_EQ(playback.presets().size(), 2);
		playback.usePreset(QStringLiteral("Headphones"));
		EXPECT_EQ(playback.eqName(), eq);
	}
	{
		// Kept between starts, and which one this output took.
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		EXPECT_EQ(playback.presets().size(), 2);
		EXPECT_EQ(playback.presetName(), "Headphones");
		EXPECT_TRUE(playback.dop());
	}
	// What is no preset is refused, and a file of another kind of thing is no preset.
	{
		QFile other(QString::fromStdString((shelf.dir / "other.arietta-preset").generic_string()));
		ASSERT_TRUE(other.open(QIODevice::WriteOnly));
		other.write(R"({"arietta":"preset","version":1,"name":"Odd","settings":{"crossfeed":"loud","dop":true,"equaliser":7,"filter":2}})");
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, kept_output);
	ASSERT_TRUE(playback.importPreset(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "other.arietta-preset").generic_string()))));
	const QStringList odd = preset(playback, "Odd").value("changes").toStringList();
	EXPECT_EQ(odd.size(), 1) << odd.join(" | ").toStdString();     // only the filter is a setting of the kind it should be
	EXPECT_FALSE(playback.importPreset(QUrl::fromLocalFile(profile)));
}

// The equaliser, crossfeed, the correction filter and "everything as DSD" belong to the output
// in use: another output has its own, and each finds its own again.
TEST(App, EachOutputKeepsItsOwnSettings) {
	Shelf shelf("app-per-output");
	const fs::path profiles = shelf.dir / "downloads";
	fs::create_directories(profiles);
	{
		QFile file(QString::fromStdString((profiles / "Example HP-1 ParametricEQ.txt").generic_string()));
		ASSERT_TRUE(file.open(QIODevice::WriteOnly));
		file.write("Preamp: -3 dB\nFilter 1: ON PK Fc 220 Hz Gain 3 dB Q 0.90\n");
	}
	const OutputChoice kept_output = [] {
		OutputChoice o = nowhere();
		o.given = false;
		return o;
	}();
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		// The headphones' output: a profile, crossfeed, DSD.
		playback.setMono(true);
		ASSERT_TRUE(playback.importEq(QUrl::fromLocalFile(QString::fromStdString((profiles / "Example HP-1 ParametricEQ.txt").generic_string()))));
		playback.setCrossfeed(2);
		playback.setMixLevels(-6, -100, true);
		EXPECT_EQ(playback.mixCentre(), -6);
		EXPECT_EQ(playback.mixSurrounds(), -100);
		EXPECT_TRUE(playback.mixLfe());
		playback.setMixLevels(-5, 3, false);                        // what is not offered is the usual level
		EXPECT_EQ(playback.mixCentre(), -3);
		EXPECT_EQ(playback.mixSurrounds(), -3);
		playback.setMixLevels(-6, -100, true);
		playback.setDsdToPcm(2, true);
		EXPECT_EQ(playback.dsdFilter(), 2);
		EXPECT_TRUE(playback.dsdUp());
		playback.setToDsd(64);
		playback.setModulator(7);
		EXPECT_EQ(playback.modulator(), 7);
		EXPECT_EQ(playback.toDsd(), 64);
		playback.setFilter(3);
		playback.setUpsampling(true);
		EXPECT_EQ(playback.upsampleTo(), "highest");
		playback.setUpsampleTo("192k,any");
		EXPECT_EQ(playback.upsampleTo(), "192k,any");
		playback.setUpsampleTo("nonsense");                           // words it does not know: as high as it goes
		EXPECT_EQ(playback.upsampleTo(), "highest");
		playback.setUpsampleTo("4x");
		EXPECT_EQ(playback.filter(), 3);
		EXPECT_TRUE(playback.upsampling());
		EXPECT_TRUE(playback.streams());                            // on unless the listener says otherwise
		EXPECT_FALSE(playback.dop());
		playback.setStreams(false);
		playback.setDop(true);                                      // a word about this output's DAC
		EXPECT_TRUE(playback.dop());
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("equalised by Arietta") && playback.pathText().contains("made into DSD64"); }));
		// Another output: nothing is switched on there, and what plays goes on without any of it.
		playback.chooseOutput("none", "loudspeakers");
		EXPECT_EQ(playback.outputId(), "loudspeakers");
		EXPECT_EQ(playback.eqName(), "");
		EXPECT_EQ(playback.crossfeed(), 0);
		EXPECT_FALSE(playback.mono());
		EXPECT_EQ(playback.mixCentre(), -3);
		EXPECT_FALSE(playback.mixLfe());
		EXPECT_EQ(playback.dsdFilter(), 0);
		EXPECT_FALSE(playback.dsdUp());
		EXPECT_EQ(playback.toDsd(), 0);
		EXPECT_EQ(playback.modulator(), 0);
		EXPECT_EQ(playback.filter(), 0);
		EXPECT_FALSE(playback.upsampling());
		EXPECT_EQ(playback.upsampleTo(), "highest");
		EXPECT_TRUE(playback.streams());
		EXPECT_FALSE(playback.dop());                               // not said of this one's DAC
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("by Arietta"); }));
		playback.setCrossfeed(1);                                   // something of its own
		playback.setFilter(9);                                      // no such filter: the sharp one
		EXPECT_EQ(playback.filter(), 0);
		playback.setFilter(5);                                      // the apodizing one
		EXPECT_EQ(playback.filter(), 5);
		// Back: everything is as it was left.
		playback.chooseOutput("none", "");
		EXPECT_EQ(playback.eqName(), "Example HP-1");
		EXPECT_EQ(playback.crossfeed(), 2);
		EXPECT_TRUE(playback.mono());
		EXPECT_EQ(playback.toDsd(), 64);
		EXPECT_EQ(playback.filter(), 3);
		EXPECT_TRUE(playback.upsampling());
		EXPECT_FALSE(playback.streams());
		EXPECT_TRUE(playback.dop());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("equalised by Arietta") && playback.pathText().contains("made into DSD64"); }));
		EXPECT_TRUE(playback.pathText().contains("with no ringing before a sound")) << playback.pathText().toStdString();    // the filter chosen, in the first step to DSD
		EXPECT_TRUE(playback.pathText().contains("a modulator of order 7")) << playback.pathText().toStdString();          // the modulator chosen
		EXPECT_EQ(playback.modulator(), 7);
		EXPECT_EQ(playback.upsampleTo(), "4x");
		playback.chooseOutput("none", "loudspeakers");
		EXPECT_EQ(playback.crossfeed(), 1);
		EXPECT_FALSE(playback.mono());
		EXPECT_EQ(playback.eqName(), "");
	}
	{
		// Remembered between starts, for both: the app comes back on the output it was left on.
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_EQ(playback.outputId(), "loudspeakers");
		EXPECT_EQ(playback.crossfeed(), 1);
		EXPECT_FALSE(playback.mono());
		EXPECT_EQ(playback.filter(), 5);
		EXPECT_EQ(playback.eqName(), "");
		EXPECT_FALSE(playback.dop());
		playback.chooseOutput("none", "");
		EXPECT_EQ(playback.eqName(), "Example HP-1");
		EXPECT_EQ(playback.crossfeed(), 2);
		EXPECT_TRUE(playback.mono());
		EXPECT_EQ(playback.mixCentre(), -6);
		EXPECT_EQ(playback.mixSurrounds(), -100);
		EXPECT_TRUE(playback.mixLfe());
		EXPECT_EQ(playback.dsdFilter(), 2);
		EXPECT_TRUE(playback.dsdUp());
		EXPECT_EQ(playback.toDsd(), 64);
		EXPECT_EQ(playback.modulator(), 7);
		EXPECT_EQ(playback.upsampleTo(), "4x");
		EXPECT_FALSE(playback.streams());
		EXPECT_TRUE(playback.dop());
	}
	// A state file from before each output had its own: what it names goes to the output in use.
	const QString old_state = QString::fromStdString((shelf.dir / "old-state.json").generic_string());
	{
		QFile file(old_state);
		ASSERT_TRUE(file.open(QIODevice::WriteOnly));
		file.write("{\"version\":1,\"queue\":[],\"index\":-1,\"position\":0,\"volumeDb\":0,\"repeat\":0,\"loudness\":0,"
		           "\"equaliser\":\"Example HP-1\",\"correction\":\"\",\"crossfeed\":3,\"toDsd\":128,\"output\":{\"kind\":\"none\",\"id\":\"\",\"dop\":true}}");
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, old_state, {});
	EXPECT_EQ(playback.eqName(), "Example HP-1");
	EXPECT_EQ(playback.crossfeed(), 3);
	EXPECT_EQ(playback.toDsd(), 128);
	EXPECT_TRUE(playback.dop());                                    // said of the output in use then
	EXPECT_TRUE(playback.streams());
	playback.chooseOutput("none", "elsewhere");
	EXPECT_FALSE(playback.dop());
	playback.chooseOutput("none", "");
	EXPECT_TRUE(playback.dop());
}

// Another player's record: found where that player keeps it, read, said what taking it in would
// do, taken in on the listener's word, and taken in again without counting anything twice.
// The library's ratings written into the files when asked (Settings, "Ratings in the files"):
// looked at first, then written, then read back by the scan; a second look finds nothing to do.
TEST(App, RatingsAreWrittenIntoTheFilesWhenAsked) {
	Shelf shelf("app-ratings-written");
	const fs::path folder = shelf.dir / "music" / "App Band - App Album (2020)";
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 1; }));
	EXPECT_EQ(library.ratingsUnread(), 0);                      // a new library reads every file for its rating
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	const QVariantList tracks = library.albumNames(album).value("tracks").toList();
	ASSERT_GE(tracks.size(), 2);
	const qint64 one = tracks[0].toMap().value("trackId").toLongLong(), two = tracks[1].toMap().value("trackId").toLongLong();
	library.rate(one, 7);
	library.rate(two, 4);
	library.planRatings();
	EXPECT_EQ(library.ratingsWrite().value("state").toString(), "looking");
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.ratingsWrite().value("state").toString() == "plan"; }));
	EXPECT_EQ(library.ratingsWrite().value("files").toInt(), 2);
	arietta::Tags tags;
	ASSERT_TRUE(arietta::read_tags((folder / "01 - First.wav").generic_string(), tags));
	EXPECT_EQ(tags.rating, 0);                                   // looking changes nothing
	library.writeRatings();
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.ratingsWrite().value("state").toString() == "done"; }));
	EXPECT_EQ(library.ratingsWrite().value("files").toInt(), 2);
	EXPECT_TRUE(library.ratingsWrite().value("kept").toList().isEmpty());
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning(); }));
	ASSERT_TRUE(arietta::read_tags((folder / "01 - First.wav").generic_string(), tags));
	EXPECT_EQ(tags.rating, 7);
	ASSERT_TRUE(arietta::read_tags((folder / "02 - Second.wav").generic_string(), tags));
	EXPECT_EQ(tags.rating, 4);
	EXPECT_EQ(library.ratingOf(one), 7);
	EXPECT_EQ(library.ratingOf(two), 4);
	for (const fs::directory_entry& e : fs::directory_iterator(folder)) EXPECT_NE(e.path().filename().generic_string()[0], '.') << e.path();
	library.forgetRatingsWrite();
	library.planRatings();
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.ratingsWrite().value("state").toString() == "plan"; }));
	EXPECT_EQ(library.ratingsWrite().value("files").toInt(), 0);
}

// The loudness that was measured goes into the files only when asked, after a plan that changes
// nothing: here the one track that could be measured (the silent ones cannot), as ReplayGain's
// tags against -18 LUFS; asked again, there is nothing left to do.
// An album written as files of another kind, from the window's side: what it becomes is said
// beforehand, the files are made in a thread, and how it went is said; again, what is there is left.
TEST(App, AnAlbumIsWrittenAsOtherFiles) {
	if (!arietta::can_encode(arietta::EncodeAs::Flac)) GTEST_SKIP() << "this FFmpeg cannot make FLAC";
	Shelf shelf("app-convert");
	qint64 album = 0;
	{
		arietta::Library lib(shelf.db.toStdString());
		for (const arietta::AlbumRow& a : lib.albums())
			if (a.title == "App Album") album = a.id;
	}
	ASSERT_NE(album, 0);
	LibraryStore library(shelf.db);
	const QVariantMap what{{"albumId", album}};
	const QVariantMap about = library.convertWhat(what);
	EXPECT_EQ(about.value("name").toString(), "App Album");
	EXPECT_EQ(about.value("tracks").toInt(), 2);
	EXPECT_EQ(about.value("lossy").toInt(), 0);
	EXPECT_EQ(library.convertKinds().size(), 6);
	const fs::path out = shelf.dir / "out";
	QVariantMap options{{"kind", "flac"}, {"folder", QUrl::fromLocalFile(QString::fromStdString(out.generic_string())).toString()}};
	EXPECT_EQ(library.convertBecomes(what, options), QStringList{"WAV 16/8 becomes FLAC 16/8"});
	options["kind"] = "opus";
	EXPECT_EQ(library.convertBecomes(what, options), QStringList{"WAV 16/8 becomes Opus 160k"});
	options["kind"] = "flac";
	EXPECT_TRUE(library.convertPlan(what, options).isEmpty()) << "nothing to say of a folder that is not there yet";

	library.convert(what, options);
	EXPECT_EQ(library.converting().value("state").toString(), "working");
	EXPECT_EQ(library.converting().value("total").toInt(), 2);
	library.waitForConvert();
	ASSERT_TRUE(until([&] { return library.converting().value("state").toString() == "done"; }));
	EXPECT_EQ(library.converting().value("made").toInt(), 2);
	EXPECT_TRUE(library.converting().value("problems").toStringList().isEmpty()) << library.converting().value("problems").toStringList().join("; ").toStdString();
	EXPECT_TRUE(fs::exists(out / "App Band/App Album/01 First.flac"));
	EXPECT_TRUE(fs::exists(out / "App Band/App Album/02 Second.flac"));
	EXPECT_EQ(QUrl(library.converting().value("folderUrl").toString()).toLocalFile().toStdString(), out.generic_string());

	library.convert(what, options);
	library.waitForConvert();
	ASSERT_TRUE(until([&] { return library.converting().value("state").toString() == "done"; }));
	EXPECT_EQ(library.converting().value("made").toInt(), 0);
	EXPECT_EQ(library.converting().value("kept").toInt(), 2) << "what is there is left";
	EXPECT_EQ(library.convertPlan(what, options), QStringList{"2 files made here before as they would be made now: left as they are."});
	options["kind"] = "opus";
	EXPECT_EQ(library.convertPlan(what, options), QStringList{"2 files to make."});
}

// What writing as other files would do in the folder chosen is worked out off the window's
// thread: for each track a question to the library and four or five to the disk, so a playlist of
// thousands on a slow disk or a share held the window for seconds at every click on a choice. The
// lines come by a signal, and an answer to a question asked again since is dropped.
TEST(App, TheConvertersPlanIsWorkedOutOffTheWindowsThread) {
	Shelf shelf("app-convert-plan");
	qint64 album = 0;
	{
		arietta::Library lib(shelf.db.toStdString());
		for (const arietta::AlbumRow& a : lib.albums())
			if (a.title == "App Album") album = a.id;
	}
	ASSERT_NE(album, 0);
	const fs::path out = shelf.dir / "plan-out";
	fs::create_directories(out);
	LibraryStore library(shelf.db);
	const QVariantMap what{{"albumId", album}};
	const QVariantMap options{{"kind", "flac"}, {"folder", QUrl::fromLocalFile(QString::fromStdString(out.generic_string())).toString()}};
	library.lookAtConvertPlan(what, options);
	EXPECT_TRUE(library.convertPlanning()) << "worked out in the caller's thread";
	EXPECT_TRUE(library.convertPlanned().isEmpty());
	ASSERT_TRUE(until([&] { return !library.convertPlanning(); }));
	EXPECT_EQ(library.convertPlanned(), QStringList{"2 files to make."});
	// Asked again before the first answer came: only the second answer is taken.
	QStringList seen;
	QObject::connect(&library, &LibraryStore::convertPlannedChanged, [&] {
		if (!library.convertPlanning()) seen << library.convertPlanned().join(QStringLiteral("|"));
	});
	library.lookAtConvertPlan(what, QVariantMap{{"kind", "opus"}, {"folder", options.value("folder")}});
	library.lookAtConvertPlan(what, QVariantMap{{"kind", "flac"}, {"folder", QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "not-there").generic_string())).toString()}});
	ASSERT_TRUE(until([&] { return !library.convertPlanning(); }));
	until([] { return false; }, 200);
	EXPECT_TRUE(library.convertPlanned().isEmpty()) << library.convertPlanned().join("; ").toStdString();
	EXPECT_EQ(seen, QStringList{QString()}) << "an answer to a question asked again since was taken";
}

TEST(App, TheLoudnessIsWrittenIntoTheFilesWhenAsked) {
	Shelf shelf("app-loudness-written");
	const fs::path path = shelf.dir / "music" / "Tone Band - Loud Tones (2019)" / "01 - Quarter.wav";
	{
		// A tone of 1 kHz at a quarter of full scale: -12 LUFS, so 6 dB down to -18.
		fs::create_directories(path.parent_path());
		Bytes pcm(3 * 8000 * 2);
		for (size_t i = 0; i < pcm.size() / 2; ++i) {
			const auto v = (int16_t)std::lround(std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)i / 8000.0) * 0.25 * 32767.0);
			std::memcpy(pcm.data() + i * 2, &v, 2);
		}
		const Bytes wav = test_files::wav(1, 8000, 16, pcm);
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
	}
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 2; }));
	library.planLoudness();
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.loudnessWrite().value("state").toString() == "plan"; }));
	EXPECT_EQ(library.loudnessWrite().value("files").toInt(), 0) << "nothing is measured yet";
	library.forgetLoudnessWrite();
	library.measureLoudness();
	library.waitForMeasuring();
	library.planLoudness();
	EXPECT_EQ(library.loudnessWrite().value("state").toString(), "looking");
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.loudnessWrite().value("state").toString() == "plan"; }));
	EXPECT_EQ(library.loudnessWrite().value("files").toInt(), 1);
	arietta::Tags tags;
	ASSERT_TRUE(arietta::read_tags(path.generic_string(), tags));
	EXPECT_FALSE(tags.track_gain.known);                         // looking changes nothing
	library.writeLoudness();
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.loudnessWrite().value("state").toString() == "done"; }));
	EXPECT_EQ(library.loudnessWrite().value("files").toInt(), 1);
	EXPECT_TRUE(library.loudnessWrite().value("kept").toList().isEmpty());
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning(); }));
	ASSERT_TRUE(arietta::read_tags(path.generic_string(), tags));
	EXPECT_NEAR(tags.track_gain.db, -6.0, 0.05);
	EXPECT_NEAR(tags.track_gain.peak, 0.25, 0.01);
	EXPECT_NEAR(tags.album_gain.db, -6.0, 0.05);
	library.forgetLoudnessWrite();
	library.planLoudness();
	library.waitForNames();
	ASSERT_TRUE(until([&] { return library.loudnessWrite().value("state").toString() == "plan"; }));
	EXPECT_EQ(library.loudnessWrite().value("files").toInt(), 0);
}

TEST(App, AnotherPlayersRecordIsTakenIn) {
	Shelf shelf("app-other-player");
	const fs::path home = shelf.dir / "home";
	const fs::path record = home / ".local/share/rhythmbox/rhythmdb.xml";
	fs::create_directories(record.parent_path());
	// Made on another computer, where the music was somewhere else.
	std::ofstream(record) << "<?xml version=\"1.0\"?><rhythmdb version=\"2.0\">"
	                         "<entry type=\"song\"><title>Second</title><location>file:///C:/Users/x/Music/App%20Band%20-%20App%20Album%20(2020)/02%20-%20Second.wav</location>"
	                         "<rating>4</rating><play-count>3</play-count><last-played>1700000000</last-played></entry>"
	                         "<entry type=\"song\"><title>Gone</title><location>file:///C:/Users/x/Music/Gone.wav</location></entry></rhythmdb>";
	std::ofstream(record.parent_path() / "playlists.xml")
		<< "<rhythmdb-playlists><playlist name=\"Car\" type=\"static\"><location>file:///C:/Users/x/Music/App%20Band%20-%20App%20Album%20(2020)/02%20-%20Second.wav</location></playlist></rhythmdb-playlists>";
	const QByteArray home_before = qgetenv("ARIETTA_OTHER_PLAYERS_HOME");
	qputenv("ARIETTA_OTHER_PLAYERS_HOME", QByteArray::fromStdString(home.generic_string()));
	LibraryStore library(shelf.db);
	const QVariantList players = library.otherPlayers();
	ASSERT_EQ(players.size(), 1);
	EXPECT_EQ(players[0].toMap().value("name").toString(), "Rhythmbox");
	library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
	const qint64 second = library.albumTracks()->value(1, "trackId").toLongLong();

	library.lookAtPlayer(players[0].toMap().value("file").toString());
	library.waitForPlayerImport();
	QVariantMap now = library.playerImport();
	EXPECT_EQ(now.value("state").toString(), "plan");
	EXPECT_EQ(now.value("player").toString(), "Rhythmbox");
	EXPECT_TRUE(now.value("changes").toBool());
	const QStringList lines = now.value("lines").toStringList();
	EXPECT_TRUE(lines.contains("Found in the library: 1 of the 2 files its record names.")) << lines.join(" | ").toStdString();
	EXPECT_TRUE(lines.contains("Ratings for 1 track that has none here.")) << lines.join(" | ").toStdString();
	EXPECT_TRUE(lines.contains("Playlist “Car”: 1 track.")) << lines.join(" | ").toStdString();
	EXPECT_EQ(library.ratingOf(second), 0);          // nothing is taken in yet

	library.takeInPlayer();
	library.waitForPlayerImport();
	EXPECT_EQ(library.playerImport().value("state").toString(), "done");
	EXPECT_EQ(library.ratingOf(second), 8);
	ASSERT_EQ(library.playlists()->count(), 1);
	EXPECT_EQ(library.playlists()->value(0, "name").toString(), "Car");

	// Again: nothing left to take in, and nothing can be.
	library.lookAtPlayer(QUrl::fromLocalFile(QString::fromStdString(record.generic_string())).toString());
	library.waitForPlayerImport();
	now = library.playerImport();
	EXPECT_EQ(now.value("state").toString(), "plan");
	EXPECT_FALSE(now.value("changes").toBool());
	EXPECT_EQ(now.value("lines").toStringList().last(), "There is nothing in it that the library does not have already.");
	library.forgetPlayerImport();
	EXPECT_TRUE(library.playerImport().isEmpty());
	// A file that is no record says so.
	library.lookAtPlayer(QString::fromStdString((shelf.dir / "state.json").generic_string()));
	library.waitForPlayerImport();
	EXPECT_EQ(library.playerImport().value("state").toString(), "failed");
	qputenv("ARIETTA_OTHER_PLAYERS_HOME", home_before);
}

// Ratings: given in the app, shown at once wherever the track stands, kept in the library.
TEST(App, Ratings) {
	Shelf shelf("app-ratings");
	qint64 first = 0, second = 0;
	{
		LibraryStore library(shelf.db);
		library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_EQ(library.albumTracks()->count(), 2);
		first = library.albumTracks()->value(0, "trackId").toLongLong();
		second = library.albumTracks()->value(1, "trackId").toLongLong();
		EXPECT_EQ(library.albumTracks()->value(0, "rating").toInt(), 0);
		EXPECT_EQ(library.ratingOf(first), 0);
		int said = 0;
		QObject::connect(&library, &LibraryStore::ratingChanged, [&](qint64 track) {
			EXPECT_EQ(track, first);
			++said;
		});
		// Four marks of five; the search's list shows it as well, without being asked again.
		library.search("First");
		ASSERT_TRUE(until([&] { return library.foundTracks()->count() == 1; }));
		library.rate(first, 8);
		EXPECT_EQ(said, 1);
		EXPECT_EQ(library.albumTracks()->value(0, "rating").toInt(), 8);
		EXPECT_EQ(library.albumTracks()->value(1, "rating").toInt(), 0);
		EXPECT_EQ(library.foundTracks()->value(0, "rating").toInt(), 8);
		EXPECT_EQ(library.ratingOf(first), 8);
		EXPECT_EQ(library.ratingOf(second), 0);
		// Beyond the scale is the end of the scale; a track that is not there is nothing.
		library.rate(first, 99);
		EXPECT_EQ(library.ratingOf(first), 10);
		library.rate(first, 8);
		EXPECT_EQ(library.ratingOf(987654), 0);
		EXPECT_EQ(library.ratingOf(0), 0);
	}
	// Kept with the track.
	LibraryStore library(shelf.db);
	library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
	EXPECT_EQ(library.albumTracks()->value(0, "rating").toInt(), 8);
	EXPECT_EQ(library.ratingOf(first), 8);
	// Taken away again.
	library.rate(first, 0);
	EXPECT_EQ(library.albumTracks()->value(0, "rating").toInt(), 0);
	EXPECT_EQ(library.ratingOf(first), 0);
}

// An equaliser profile or a correction filter imported under a name that is kept already replaces
// nothing: every AutoEq download is called "ParametricEQ.txt" (named after its folder here), and the
// second one used to take the first's place, with the listener's changes to it; importing the kept
// file itself removed it. The same content is simply chosen; other content is kept beside it.
TEST(App, AProfileImportedUnderAKeptNameReplacesNothing) {
	Shelf shelf("app-import-replaces-nothing");
	const auto write = [](const fs::path& path, const std::string& data) {
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << data;
		return QUrl::fromLocalFile(QString::fromStdString(path.generic_string()));
	};
	const auto bytes_of = [](const fs::path& path) {
		std::ifstream in(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const std::string first = "Preamp: -3 dB\nFilter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4\n";
	const std::string second = "Preamp: -4 dB\nFilter 1: ON PK Fc 2000 Hz Gain -4 dB Q 1.0\n";
	const fs::path kept = shelf.dir / "equalisers";
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_TRUE(playback.importEq(write(shelf.dir / "one" / "Phones" / "ParametricEQ.txt", first)));
	EXPECT_EQ(playback.eqName(), "Phones");
	// Another download of the same name: kept beside it, the first as it was.
	ASSERT_TRUE(playback.importEq(write(shelf.dir / "two" / "Phones" / "ParametricEQ.txt", second)));
	EXPECT_EQ(playback.eqName(), "Phones 2");
	EXPECT_EQ(bytes_of(kept / "Phones.txt"), first);
	EXPECT_EQ(bytes_of(kept / "Phones 2.txt"), second);
	EXPECT_TRUE(playback.message().contains("Phones 2")) << playback.message().toStdString();
	playback.dismissMessage();
	// The same content again: that one, nothing new.
	ASSERT_TRUE(playback.importEq(write(shelf.dir / "three" / "Phones" / "ParametricEQ.txt", first)));
	EXPECT_EQ(playback.eqName(), "Phones");
	EXPECT_EQ(playback.eqProfiles(), (QStringList{"Phones", "Phones 2"}));
	// The kept file itself: chosen, and still there.
	ASSERT_TRUE(playback.importEq(QUrl::fromLocalFile(QString::fromStdString((kept / "Phones 2.txt").generic_string()))));
	EXPECT_EQ(playback.eqName(), "Phones 2");
	EXPECT_EQ(bytes_of(kept / "Phones 2.txt"), second);
	// The curve of each kept profile, whichever is in use (Settings draws the others faintly):
	// "Phones" lowers 1 kHz by 3 dB, "Phones 2" 2 kHz by 4; nothing for a name that is no profile.
	const auto at = [](const QVariantList& curve, double hz) { return curve[(int)std::lround(std::log(hz / 20.0) / std::log(1000.0) * (double)(curve.size() - 1))].toDouble(); };
	const QVariantList one = playback.eqCurveOf("Phones", 601), two = playback.eqCurveOf("Phones 2", 601);
	ASSERT_EQ(one.size(), 601);
	ASSERT_EQ(two.size(), 601);
	EXPECT_NEAR(at(one, 1000), -3.0, 0.1);
	EXPECT_NEAR(at(two, 2000), -4.0, 0.1);
	EXPECT_NEAR(at(one, 20), 0.0, 0.1);
	EXPECT_EQ(two, playback.eqCurve(601));
	EXPECT_TRUE(playback.eqCurveOf("Nothing of the kind", 100).isEmpty());
	EXPECT_TRUE(playback.eqCurveOf("../equalisers/Phones", 100).isEmpty());

	// A correction filter the same way.
	std::vector<float> points(400, 0.0f);
	points[0] = 0.5f;
	const auto filter = [&](const fs::path& folder, float tail) {
		points[30] = tail;
		const fs::path file = folder / "Example room.wav";
		fs::create_directories(folder);
		const Bytes wav = test_files::wav_float(1, 8000, points);
		std::ofstream(file, std::ios::binary).write((const char*)wav.data(), (std::streamsize)wav.size());
		return QUrl::fromLocalFile(QString::fromStdString(file.generic_string()));
	};
	const fs::path rooms = shelf.dir / "corrections";
	ASSERT_TRUE(playback.importCorrection({filter(shelf.dir / "a", -0.1f)}));
	EXPECT_EQ(playback.correctionName(), "Example room");
	const std::string as_kept = bytes_of(rooms / "Example room" / "Example room.wav");
	ASSERT_TRUE(playback.importCorrection({filter(shelf.dir / "b", 0.1f)}));
	EXPECT_EQ(playback.correctionName(), "Example room 2");
	EXPECT_EQ(bytes_of(rooms / "Example room" / "Example room.wav"), as_kept);
	ASSERT_TRUE(playback.importCorrection({filter(shelf.dir / "c", -0.1f)}));     // the first's content again
	EXPECT_EQ(playback.correctionName(), "Example room");
	EXPECT_EQ(playback.corrections(), (QStringList{"Example room", "Example room 2"}));
	ASSERT_TRUE(playback.importCorrection({QUrl::fromLocalFile(QString::fromStdString((rooms / "Example room 2" / "Example room.wav").generic_string()))}));
	EXPECT_EQ(playback.correctionName(), "Example room 2");
	EXPECT_TRUE(fs::exists(rooms / "Example room 2" / "Example room.wav"));
}

// Crossfeed and a correction filter: set in the app, said in the path line, remembered.
TEST(App, CrossfeedAndACorrectionFilter) {
	Shelf shelf("app-processing");
	const auto write_bytes = [](const fs::path& path, const Bytes& data) {
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
		return QUrl::fromLocalFile(QString::fromStdString(path.generic_string()));
	};
	// An album with a left and a right channel beside the one-channel album.
	write_bytes(shelf.dir / "music" / "App Band - Wide Album (2021)" / "01 - Wide.wav", test_files::wav(2, 8000, 16, Bytes((size_t)(1.5 * 8000) * 4, 0)));
	// A filter as two files, one per channel.
	std::vector<float> points(400, 0.0f);
	points[0] = 0.5f;
	points[30] = -0.1f;
	const QUrl left = write_bytes(shelf.dir / "downloads" / "Example room L.wav", test_files::wav_float(1, 8000, points));
	points[30] = 0.1f;
	const QUrl right = write_bytes(shelf.dir / "downloads" / "Example room R.wav", test_files::wav_float(1, 8000, points));
	const QUrl words = write_bytes(shelf.dir / "downloads" / "notes.wav", {'n', 'o'});
	const OutputChoice kept_output = [] {
		OutputChoice o = nowhere();
		o.given = false;
		return o;
	}();
	const auto album = [](LibraryStore& library, const char* title) {
		for (int i = 0; i < library.albums()->count(); ++i)
			if (library.albums()->value(i, "title").toString() == title) return library.albums()->value(i, "albumId").toLongLong();
		return 0ll;
	};
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		library.rescan();
		library.waitForScan();
		ASSERT_TRUE(until([&] { return library.albums()->count() == 2; }));
		EXPECT_EQ(playback.crossfeed(), 0);
		EXPECT_TRUE(playback.corrections().isEmpty());
		EXPECT_EQ(playback.correctionName(), "");
		// A file that is no audio: said, and nothing changes.
		EXPECT_FALSE(playback.importCorrection({words}));
		EXPECT_FALSE(playback.message().isEmpty());
		playback.dismissMessage();
		EXPECT_TRUE(playback.corrections().isEmpty());
		// The two files of a filter, in the wrong order: kept beside the library under what their names share, and in use.
		ASSERT_TRUE(playback.importCorrection({right, left}));
		EXPECT_EQ(playback.correctionName(), "Example room");
		EXPECT_EQ(playback.corrections(), QStringList{"Example room"});
		EXPECT_TRUE(fs::exists(shelf.dir / "corrections" / "Example room" / "Example room L.wav"));
		EXPECT_TRUE(fs::exists(shelf.dir / "corrections" / "Example room" / "Example room R.wav"));
		playback.setCrossfeed(2);
		EXPECT_EQ(playback.crossfeed(), 2);
		playback.playAlbum(album(library, "Wide Album"));
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("crossfeed by Arietta (medium"); }));
		EXPECT_TRUE(playback.pathText().startsWith("correction filter applied by Arietta (\"Example room\", 31 points); crossfeed by Arietta (medium: 700 Hz, 6.0 dB")) << playback.pathText().toStdString();
		// The same way in its parts, as the page "now playing" draws it.
		ASSERT_EQ(playback.pathStages().size(), 2);
		EXPECT_EQ(playback.pathStages()[0], "correction filter applied by Arietta (\"Example room\", 31 points)");
		EXPECT_TRUE(playback.pathStages()[1].startsWith("crossfeed by Arietta (medium")) << playback.pathStages()[1].toStdString();
		EXPECT_FALSE(playback.devicePath().isEmpty());
		EXPECT_EQ(playback.pathText().replace(".0 kHz", " kHz"), playback.pathStages().join("; ") + "; " + playback.devicePath());
		EXPECT_EQ(playback.pathWords(), playback.pathStages().join("; ") + "; " + playback.devicePath());
		// Crossfeed off and on again while it plays.
		playback.setCrossfeed(0);
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("crossfeed") && playback.pathText().contains("correction filter"); }));
		playback.setCrossfeed(3);
		ASSERT_TRUE(until([&] { return playback.pathText().contains("crossfeed by Arietta (strong: 700 Hz, 4.5 dB"); }));
		// The one-channel album: the filter has nothing for it, which is said; and it has no left and right.
		playback.playAlbum(album(library, "App Album"));
		ASSERT_TRUE(until([&] { return playback.message().contains("made for 2 channels and this audio has 1"); }));
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		EXPECT_FALSE(playback.pathText().contains("correction")) << playback.pathText().toStdString();
		EXPECT_FALSE(playback.pathText().contains("crossfeed")) << playback.pathText().toStdString();
		// Everything as DSD: the output that plays into nothing takes it, and the way says what is made of the PCM.
		EXPECT_EQ(playback.toDsd(), 0);
		EXPECT_EQ(playback.toDsdNow(), "");
		playback.setToDsd(64);
		EXPECT_EQ(playback.toDsd(), 64);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("8.0 kHz PCM made into DSD64 by Arietta"); }));
		EXPECT_EQ(playback.toDsdNow(), "What plays now is made into DSD64.");
		playback.setToDsd(7);                                        // no such rate: off
		EXPECT_EQ(playback.toDsd(), 0);
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("made into DSD"); }));
		EXPECT_EQ(playback.toDsdNow(), "");
		playback.setToDsd(512);
		EXPECT_EQ(playback.toDsd(), 512);
		ASSERT_TRUE(until([&] { return playback.pathText().contains("made into DSD512 by Arietta"); }));
		playback.setToDsd(128);
		ASSERT_TRUE(until([&] { return playback.pathText().contains("made into DSD128 by Arietta"); }));
		// The volume turned down: PCM meanwhile, and the page says why the setting shows no effect.
		playback.setVolumeDb(-10);
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("made into DSD"); }));
		EXPECT_TRUE(playback.toDsdNow().contains("because the volume is turned down")) << playback.toDsdNow().toStdString();
		playback.setVolumeDb(0);
		ASSERT_TRUE(until([&] { return playback.pathText().contains("made into DSD128 by Arietta"); }));
		// A file that is DSD already goes out as it is, whatever rate is asked for, and the page says so
		// (such a file was played and the buttons seemed to do nothing).
		{
			Bytes dsd((size_t)(2822400 / 8) * 2 * 2, 0x69);         // two seconds of DSD silence, two channels
			write_bytes(shelf.dir / "music" / "App Band - Disc Album (2022)" / "01 - Bits.dff", test_files::dsdiff_plain(2, dsd));
			library.rescan();
			library.waitForScan();
			ASSERT_TRUE(until([&] { return library.albums()->count() == 3; }));
			playback.playAlbum(album(library, "Disc Album"));
			ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Bits"; }));
			// With the filter and crossfeed on, it has to become PCM on the way, and leaves as DSD again.
			ASSERT_TRUE(until([&] { return playback.pathText().contains("made into DSD128 by Arietta"); }));
			EXPECT_TRUE(playback.pathText().startsWith("DSD64 converted to 176.4 kHz PCM by Arietta")) << playback.pathText().toStdString();
			EXPECT_EQ(playback.toDsdNow(), "What plays now is made into DSD128.");
			// With nothing switched on that changes it, it is left alone.
			playback.setCrossfeed(0);
			playback.chooseCorrection("");
			ASSERT_TRUE(until([&] { return playback.playing() && playback.pathStages().isEmpty(); }));
			EXPECT_FALSE(playback.pathText().contains("made into DSD")) << playback.pathText().toStdString();
			EXPECT_EQ(playback.toDsdNow(), "What plays now is DSD64 already: it goes out as it is, bit for bit, and this setting leaves it alone.");
			playback.setCrossfeed(3);
			playback.chooseCorrection("Example room");
			playback.playAlbum(album(library, "App Album"));
			ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First" && playback.pathText().contains("made into DSD128"); }));
		}
		// A name that is no filter: none.
		playback.chooseCorrection("no such filter");
		EXPECT_EQ(playback.correctionName(), "");
		playback.chooseCorrection("Example room");
		EXPECT_EQ(playback.correctionName(), "Example room");
		// Another name for it, and back.
		ASSERT_TRUE(playback.renameCorrection("Example room", "Study"));
		EXPECT_EQ(playback.correctionName(), "Study");
		EXPECT_EQ(playback.corrections(), QStringList{"Study"});
		EXPECT_TRUE(fs::exists(shelf.dir / "corrections" / "Study" / "Example room L.wav"));
		EXPECT_FALSE(playback.renameCorrection("Study", ""));
		playback.dismissMessage();
		ASSERT_TRUE(playback.renameCorrection("Study", "Example room"));
		EXPECT_EQ(playback.correctionName(), "Example room");
	}
	// Both are remembered.
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	EXPECT_EQ(playback.correctionName(), "Example room");
	EXPECT_EQ(playback.crossfeed(), 3);
	EXPECT_EQ(playback.toDsd(), 128);
	// Forgotten: its files are gone.
	playback.removeCorrection("Example room");
	EXPECT_EQ(playback.correctionName(), "");
	EXPECT_TRUE(playback.corrections().isEmpty());
	EXPECT_FALSE(fs::exists(shelf.dir / "corrections" / "Example room"));
}

// The profile in use can be changed in the app: its filters as a list, its curve, and every
// change that is kept is written down and heard.
TEST(App, TheEqualiserCanBeChangedInTheApp) {
	Shelf shelf("app-eq-edit");
	const fs::path downloads = shelf.dir / "downloads";
	fs::create_directories(downloads);
	const QString source = QString::fromStdString((downloads / "Example HP-1 ParametricEQ.txt").generic_string());
	{
		QFile file(source);
		ASSERT_TRUE(file.open(QIODevice::WriteOnly));
		file.write("Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\n");
	}
	const fs::path kept = shelf.dir / "equalisers" / "Example HP-1.txt";
	const auto on_file = [&] {
		arietta::EqProfile p;
		EXPECT_TRUE(arietta::read_eq(kept.generic_string(), p));
		return p;
	};
	const OutputChoice kept_output = [] {
		OutputChoice o = nowhere();
		o.given = false;
		return o;
	}();
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, kept_output);
		EXPECT_EQ(playback.eqBands()->count(), 0);
		EXPECT_EQ(playback.eqLowered(), 0.0);
		ASSERT_TRUE(playback.importEq(QUrl::fromLocalFile(source)));
		// Its filters, as the file has them.
		RowModel* bands = playback.eqBands();
		ASSERT_EQ(bands->count(), 2);
		EXPECT_EQ(bands->value(0, "kind").toString(), "low shelf");
		EXPECT_EQ(bands->value(0, "hz").toDouble(), 105.0);
		EXPECT_EQ(bands->value(0, "gain").toDouble(), 5.5);
		EXPECT_EQ(bands->value(0, "q").toDouble(), 0.7);
		EXPECT_TRUE(bands->value(0, "hasGain").toBool());
		EXPECT_EQ(bands->value(1, "kind").toString(), "bell");
		EXPECT_NEAR(playback.eqLowered(), 6.1, 1e-9);                 // the file's own figure, as long as nothing is changed
		// Its curve: what the filters' formulas give, from 20 Hz to 20 kHz.
		const arietta::EqProfile before = on_file();
		const QVariantList curve = playback.eqCurve(4);
		ASSERT_EQ(curve.size(), 4);
		EXPECT_NEAR(curve[0].toDouble(), before.response_db(20, 96000), 1e-9);
		EXPECT_NEAR(curve[1].toDouble(), before.response_db(200, 96000), 1e-9);
		EXPECT_NEAR(curve[3].toDouble(), before.response_db(20000, 96000), 1e-9);
		EXPECT_GT(curve[0].toDouble(), 5.0);
		int edits = 0;
		QObject::connect(&playback, &Playback::eqEdited, [&] { ++edits; });
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("2 filters, 6.1 dB lower"); }));

		// A filter being dragged: the list and the curve follow, the file and the music do not yet.
		playback.setEqBand(1, "bell", 300, -6, 2.0, false);
		EXPECT_GE(edits, 1);
		EXPECT_EQ(bands->value(1, "hz").toDouble(), 300.0);
		EXPECT_EQ(bands->value(1, "gain").toDouble(), -6.0);
		EXPECT_NE(playback.eqCurve(4)[1].toDouble(), curve[1].toDouble());
		EXPECT_EQ(on_file().bands[1].hz, 220.0);
		// Let go: what plays goes through it, lowered by what its curve needs and no longer by the
		// figure the file came with. **Nothing is written down**: the profile's file is as it was.
		EXPECT_TRUE(playback.eqUnkept());
		playback.hearEq();
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("2 filters, 5.") && !playback.pathText().contains("6.1 dB"); }));
		EXPECT_EQ(on_file().bands[1].hz, 220.0);
		EXPECT_EQ(on_file().preamp_db, -6.1);
		// "As it was": the filters and the figure of the file again, in the list and in what plays.
		playback.revertEq();
		EXPECT_FALSE(playback.eqUnkept());
		EXPECT_EQ(bands->value(1, "hz").toDouble(), 220.0);
		EXPECT_NEAR(playback.eqLowered(), 6.1, 1e-9);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("2 filters, 6.1 dB lower"); }));
		playback.keepEq();                                            // nothing to keep: the file is not written anew
		EXPECT_EQ(on_file().preamp_db, -6.1);
		// Nothing that changes the sound opens what plays anew (the gap of a seek): a click on a
		// filter's mark without a drag, Enter in a field left as it was. Each did.
		const std::shared_ptr<const arietta::EqProfile> heard = playback.session().equaliser();
		ASSERT_NE(heard, nullptr);
		playback.hearEq();
		playback.setEqBand(1, bands->value(1, "kind").toString(), bands->value(1, "hz").toDouble(), bands->value(1, "gain").toDouble(), bands->value(1, "q").toDouble());
		EXPECT_EQ(playback.session().equaliser(), heard) << "opened anew for no change";
		// Changed again, and kept: written down as such files are; "Keep" after the change was heard
		// opens nothing anew either.
		playback.setEqBand(1, "bell", 300, -6, 2.0);
		EXPECT_TRUE(playback.eqUnkept());
		EXPECT_EQ(on_file().bands[1].hz, 220.0);
		const std::shared_ptr<const arietta::EqProfile> changed = playback.session().equaliser();
		EXPECT_NE(changed, heard);
		QSignalSpy told(&playback, &Playback::eqEdited);
		playback.keepEq();
		EXPECT_EQ(playback.session().equaliser(), changed) << "opened anew at \"Keep\"";
		EXPECT_FALSE(playback.eqUnkept());
		EXPECT_GE(told.count(), 1) << "the page was not told that the changes are kept";
		const arietta::EqProfile after = on_file();
		ASSERT_EQ(after.bands.size(), 2u);
		EXPECT_EQ(after.bands[1].hz, 300.0);
		EXPECT_EQ(after.bands[1].gain_db, -6.0);
		EXPECT_EQ(after.bands[1].q, 2.0);
		EXPECT_EQ(after.preamp_db, 0.0);
		EXPECT_NEAR(playback.eqLowered(), after.highest_db(96000), 1e-9);
		EXPECT_GT(playback.eqLowered(), 5.0);
		EXPECT_LT(playback.eqLowered(), 5.6);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("2 filters, 5.") && !playback.pathText().contains("6.1 dB"); }));

		// Typed numbers are heard at once; what is out of range is brought into it.
		playback.setEqBand(0, "low shelf", 5, 99, 0);
		EXPECT_EQ(bands->value(0, "hz").toDouble(), 10.0);
		EXPECT_EQ(bands->value(0, "gain").toDouble(), 24.0);
		EXPECT_EQ(bands->value(0, "q").toDouble(), 0.1);
		EXPECT_EQ(on_file().bands[0].gain_db, 5.5);                   // not kept: the file has what it had
		playback.keepEq();
		EXPECT_EQ(on_file().bands[0].gain_db, 24.0);
		playback.setEqBand(0, "low shelf", 105, 4.0, 0.7);
		// The kinds in turn; one that has no gain loses it.
		EXPECT_EQ(playback.nextEqKind("bell"), "low shelf");
		EXPECT_EQ(playback.nextEqKind("notch"), "bell");
		EXPECT_EQ(playback.nextEqKind("all-pass"), "bell");
		playback.setEqBand(1, "high-pass", 30, -6, 0.7);
		EXPECT_FALSE(bands->value(1, "hasGain").toBool());
		EXPECT_EQ(bands->value(1, "gain").toDouble(), 0.0);
		playback.keepEq();
		EXPECT_EQ(on_file().bands[1].kind, arietta::EqBand::Kind::HighPass);
		// One more, where there is room, changing nothing yet; and out again. The last one stays.
		playback.addEqBand();
		ASSERT_EQ(bands->count(), 3);
		EXPECT_EQ(bands->value(2, "kind").toString(), "bell");
		EXPECT_EQ(bands->value(2, "gain").toDouble(), 0.0);
		EXPECT_GT(bands->value(2, "hz").toDouble(), 105.0);
		EXPECT_TRUE(playback.eqUnkept());
		EXPECT_EQ(on_file().bands.size(), 2u);
		playback.keepEq();
		EXPECT_EQ(on_file().bands.size(), 3u);
		playback.removeEqBand(1);
		playback.removeEqBand(1);
		ASSERT_EQ(bands->count(), 1);
		playback.removeEqBand(0);
		EXPECT_EQ(bands->count(), 1);
		EXPECT_EQ(on_file().bands.size(), 3u);
		playback.keepEq();
		EXPECT_EQ(on_file().bands.size(), 1u);
		playback.setEqBand(7, "bell", 100, 1, 1);                    // no such filter: nothing
		EXPECT_EQ(bands->count(), 1);

		// A copy under another name is in use at once, and the first stays as it is: changes
		// that are not kept go into the copy, not into the profile they were tried on.
		playback.setEqBand(0, "low shelf", 105, 3.0, 0.7);
		EXPECT_TRUE(playback.eqUnkept());
		ASSERT_TRUE(playback.copyEq("Example HP-1", "Trial"));
		EXPECT_EQ(playback.eqName(), "Trial");
		EXPECT_FALSE(playback.eqUnkept());
		EXPECT_EQ(bands->value(0, "gain").toDouble(), 3.0);
		EXPECT_EQ(on_file().bands[0].gain_db, 4.0);
		playback.setEqBand(0, "low shelf", 105, 2.0, 0.7);
		playback.keepEq();
		EXPECT_EQ(on_file().bands[0].gain_db, 4.0);
		EXPECT_FALSE(playback.copyEq("Trial", "Example HP-1"));       // taken
		playback.dismissMessage();
		// One of one's own making: a single filter that changes nothing, to begin with.
		ASSERT_TRUE(playback.newEq("Mine"));
		EXPECT_EQ(playback.eqName(), "Mine");
		ASSERT_EQ(bands->count(), 1);
		EXPECT_EQ(bands->value(0, "gain").toDouble(), 0.0);
		EXPECT_EQ(playback.eqLowered(), 0.0);
		// As long as it changes nothing, what plays does not go through it: the file's own samples.
		ASSERT_TRUE(until([&] { return playback.playing() && !playback.pathText().contains("equalised"); }));
		playback.setEqBand(0, "bell", 1000, 3.0, 1.0);
		ASSERT_TRUE(until([&] { return playback.pathText().contains("equalised by Arietta (\"Mine\", 1 filter, 3.0 dB lower"); }));
		playback.setEqBand(0, "bell", 1000, 0.0, 1.0);
		ASSERT_TRUE(until([&] { return !playback.pathText().contains("equalised"); }));
		EXPECT_FALSE(playback.newEq("Mine"));
		EXPECT_FALSE(playback.newEq(" "));
		playback.dismissMessage();
		EXPECT_EQ(playback.eqProfiles(), (QStringList{"Example HP-1", "Mine", "Trial"}));
		playback.chooseEq("Trial");
	}
	// What was changed is what comes back.
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	EXPECT_EQ(playback.eqName(), "Trial");
	ASSERT_EQ(playback.eqBands()->count(), 1);
	EXPECT_EQ(playback.eqBands()->value(0, "gain").toDouble(), 2.0);
	EXPECT_FALSE(playback.eqUnkept());
	// What was changed and not kept is gone with the app: the profile is as its file has it.
	{
		LibraryStore other_library(shelf.db);
		Playback other(&other_library, {}, nowhere());
		other.chooseEq("Trial");
		other.setEqBand(0, "low shelf", 105, -9.0, 0.7);
		EXPECT_TRUE(other.eqUnkept());
	}
	playback.chooseEq("Trial");
	EXPECT_EQ(playback.eqBands()->value(0, "gain").toDouble(), 2.0);
	// With no profile in use there is nothing to change.
	playback.chooseEq("");
	EXPECT_EQ(playback.eqBands()->count(), 0);
	EXPECT_FALSE(playback.eqUnkept());
	playback.addEqBand();
	playback.keepEq();
	playback.revertEq();
	EXPECT_EQ(playback.eqBands()->count(), 0);
}

// The music as it lies in its folders: walked through and played from there.
TEST(App, Folders) {
	Shelf shelf("app-folders");
	shelf.put("App Band - App Album (2020)/Extras/03 - Third.wav", 0.5);
	shelf.put("Loose.wav", 0.5);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const auto names = [](RowModel* model, const char* role) {
		QStringList all;
		for (int i = 0; i < model->count(); ++i) all.push_back(model->value(i, role).toString());
		return all.join(", ");
	};
	// One library folder: the top is what is in it.
	library.openFolder("");
	EXPECT_EQ(names(library.folderFolders(), "name"), "App Band - App Album (2020)");
	EXPECT_EQ(names(library.folderTracks(), "title"), "Loose");
	EXPECT_EQ(library.folder().value("crumbs").toList().size(), 1);
	EXPECT_EQ(library.folder().value("path").toString(), QString::fromStdString((shelf.dir / "music").generic_string()));
	const QString album = library.folderFolders()->value(0, "key").toString();
	library.openFolder(album);
	EXPECT_EQ(names(library.folderFolders(), "name"), "Extras");
	EXPECT_EQ(names(library.folderTracks(), "title"), "First, Second");
	const QVariantList crumbs = library.folder().value("crumbs").toList();
	ASSERT_EQ(crumbs.size(), 2);
	EXPECT_EQ(crumbs[1].toMap().value("name").toString(), "App Band - App Album (2020)");
	EXPECT_EQ(crumbs[0].toMap().value("key").toString(), "");          // the way back up
	library.openFolder(library.folderFolders()->value(0, "key").toString());
	EXPECT_EQ(names(library.folderTracks(), "title"), "Third");
	EXPECT_EQ(library.folder().value("crumbs").toList().size(), 3);

	// Narrowed by words: folders by their names, tracks by what they are called and their files. Played from a row
	// that is shown, it is the whole folder from that track on.
	library.openFolder(album);
	library.filterFolder("SEC");
	EXPECT_EQ(names(library.folderTracks(), "title"), "Second");
	EXPECT_EQ(library.folderFolders()->count(), 0);
	EXPECT_EQ(library.folderPlace(0), 1);
	library.filterFolder("tra");
	EXPECT_EQ(names(library.folderFolders(), "name"), "Extras");
	EXPECT_EQ(library.folderTracks()->count(), 0);
	library.openFolder(library.folderFolders()->value(0, "key").toString());
	EXPECT_EQ(names(library.folderTracks(), "title"), "Third") << "another folder begins without the words";
	library.openFolder(album);
	EXPECT_EQ(names(library.folderTracks(), "title"), "First, Second");
	EXPECT_EQ(library.folderTrackIds(album).size(), 3) << "with what lies under it";

	// Played: the folder's own tracks from one of them, or everything in it and under it.
	playback.playFolder(album, 1);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.queue()->count() == 2; }));
	EXPECT_EQ(playback.title(), "Second");
	playback.playFolder(album, 0, true);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.queue()->count() == 3; }));
	EXPECT_EQ(names(playback.queue(), "title"), "First, Second, Third");
	playback.queueFolder("", false, true);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 7; }));
	EXPECT_EQ(names(playback.queue(), "title"), "First, Second, Third, Loose, First, Second, Third");
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));

	// A second library folder: the top is the two of them.
	fs::create_directories(shelf.dir / "more");
	library.addFolder(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "more").generic_string())));
	library.waitForScan();
	library.openFolder("");
	EXPECT_EQ(library.folderFolders()->count(), 2);
	EXPECT_EQ(library.folderTracks()->count(), 0);
	EXPECT_TRUE(library.folder().value("top").toBool());
	library.openFolder(library.folderFolders()->value(0, "key").toString());
	EXPECT_EQ(library.folder().value("crumbs").toList().size(), 2);            // "Folders", and the library folder
	// A folder that is not in the library (any more): the top.
	library.openFolder("4242|nowhere");
	EXPECT_TRUE(library.folder().value("top").toBool());
}

// Pictures asked for by tiles that are gone since are not made, and quitting does not wait for them.
TEST(App, PicturesNoTileWantsAnyMoreAreNotMade) {
	Shelf shelf("app-covers-cancelled");
	const std::filesystem::path cover = shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png";
	QImage large(3000, 3000, QImage::Format_RGB32);
	for (int y = 0; y < large.height(); ++y)
		for (int x = 0; x < large.width(); ++x) large.setPixel(x, y, (QRgb)(x * 2654435761u ^ y * 40503u));
	ASSERT_TRUE(large.save(QString::fromStdString(cover.generic_string())));
	LibraryStore library(shelf.db);
	library.rescan();
	ASSERT_TRUE(until([&] { return !library.scanning(); }, 20000));
	const QString album = library.albums()->value(0, "albumId").toString();
	auto covers = std::make_unique<CoverProvider>(shelf.db.toStdString());
	QElapsedTimer clock;
	clock.start();
	ASSERT_FALSE(covers->load(album + "?0", QSize(300, 300)).isNull());
	const qint64 one = std::max<qint64>(clock.elapsed(), 20);
	std::vector<std::unique_ptr<QQuickImageResponse>> asked;
	std::atomic<int> finished{0};
	for (int i = 1; i <= 60; ++i) {
		asked.emplace_back(covers->requestImageResponse(album + "?" + QString::number(i), QSize(300, 300)));
		QObject::connect(asked.back().get(), &QQuickImageResponse::finished, asked.back().get(), [&] { ++finished; }, Qt::DirectConnection);
	}
	for (size_t i = 0; i < asked.size() / 2; ++i) asked[i]->cancel();
	clock.restart();
	covers.reset();
	EXPECT_LT(clock.elapsed(), one * 10) << "one takes " << one << " ms";     // (all of them: some twenty times one)
	EXPECT_GE(finished.load(), 57) << "each is answered all the same";       // (three may have ended before they were listened to)
}

// An album's picture replaced by another under the same name is shown at once: the album's address
// for it changes (the views keep pictures by their addresses) and the provider gives the new one.
// Until 2026-12-11 the address went by the picture's path alone and the provider kept what it had
// read by album and size: the old picture stayed until Arietta was started again (E1 of the audit
// of 2026-12-11).
TEST(App, AnAlbumsNewPictureIsShownAtOnce) {
	Shelf shelf("app-new-cover");
	const fs::path cover = shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png";
	const auto paint = [&](QRgb colour, QSize size) {
		QImage picture(size, QImage::Format_RGB32);
		picture.fill(colour);
		ASSERT_TRUE(picture.save(QString::fromStdString(cover.generic_string())));
	};
	const auto scan = [&] {
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	};
	paint(qRgb(200, 30, 30), QSize(600, 600));
	scan();
	LibraryStore library(shelf.db);
	const QString before = library.albums()->value(0, "cover").toString();
	ASSERT_TRUE(before.startsWith("image://cover/")) << before.toStdString();
	const QString copies = QString::fromStdString((shelf.dir / "copies").generic_string());
	CoverProvider covers(shelf.db.toStdString(), copies);
	EXPECT_EQ(qRed(covers.load(before.mid(14), QSize(300, 300)).pixel(10, 10)), 200);
	// Another picture under the same name, the same size of file or not: its time tells it apart.
	paint(qRgb(20, 20, 220), QSize(600, 600));
	fs::last_write_time(cover, fs::last_write_time(cover) + std::chrono::seconds(5));
	scan();
	LibraryStore again(shelf.db);   // the lists as the app reads them after its scan
	const QString after = again.albums()->value(0, "cover").toString();
	EXPECT_NE(after, before);
	EXPECT_GT(qBlue(covers.load(after.mid(14), QSize(300, 300)).pixel(10, 10)), 200);
}

// A large cover is made small once; the small copy is a file that the next start reads instead.
TEST(App, SmallCopiesOfCoversAreKept) {
	Shelf shelf("app-covers");
	const fs::path cover = shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png";
	const auto paint = [&](QRgb colour) {
		QImage large(1500, 1200, QImage::Format_RGB32);
		large.fill(colour);
		ASSERT_TRUE(large.save(QString::fromStdString(cover.generic_string())));
	};
	paint(qRgb(200, 30, 30));
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	ASSERT_FALSE(library.albums()->value(0, "cover").toString().isEmpty());
	const QString copies = QString::fromStdString((shelf.dir / "copies").generic_string());
	const auto files = [&] { return QDir(copies).entryList(QDir::Files); };
	EXPECT_EQ(CoverProvider::kept_side(72), 160);
	EXPECT_EQ(CoverProvider::kept_side(400), 640);
	EXPECT_EQ(CoverProvider::kept_side(5000), 0);
	{
		CoverProvider covers(shelf.db.toStdString(), copies);
		const QImage small = covers.load(album, QSize(300, 300));
		ASSERT_FALSE(small.isNull());
		EXPECT_EQ(small.size(), QSize(320, 256));                 // the next kept size up, in the picture's own proportions
		EXPECT_EQ(qRed(small.pixel(10, 10)), 200);
		ASSERT_EQ(files().size(), 1);
		EXPECT_TRUE(files()[0].endsWith("-320.jpg"));
		EXPECT_EQ(covers.load(album, QSize()).size(), QSize(1500, 1200));      // as it is: read from the picture itself, no copy made
		EXPECT_EQ(files().size(), 1);
		EXPECT_TRUE(covers.load(987654, QSize(300, 300)).isNull());             // no such album
	}
	// The copy is what the next start shows: paint over it, and that is what comes back.
	{
		QImage other(320, 256, QImage::Format_RGB32);
		other.fill(qRgb(20, 20, 220));
		ASSERT_TRUE(other.save(copies + "/" + files()[0], "JPEG", 95));
		CoverProvider covers(shelf.db.toStdString(), copies);
		EXPECT_GT(qBlue(covers.load(album, QSize(300, 300)).pixel(10, 10)), 200);
	}
	// Another picture under the same name is another picture: a copy of its own.
	paint(qRgb(30, 200, 30));
	fs::last_write_time(cover, fs::last_write_time(cover) + std::chrono::seconds(5));
	{
		CoverProvider covers(shelf.db.toStdString(), copies);
		EXPECT_GT(qGreen(covers.load(album, QSize(300, 300)).pixel(10, 10)), 190);
		EXPECT_EQ(files().size(), 2);
		// Tidying up takes the oldest away once there are too many.
		covers.tidy_copies(1);
		EXPECT_EQ(files().size(), 2);
		covers.tidy_copies(0);
		EXPECT_EQ(files().size(), 0);
	}
	// Without a folder for copies nothing is written anywhere.
	{
		CoverProvider covers(shelf.db.toStdString());
		EXPECT_FALSE(covers.load(album, QSize(300, 300)).isNull());
		EXPECT_EQ(files().size(), 0);
	}
	// The desktop (its media widget, its notes) wants a file: the small copy, made when asked for.
	EXPECT_EQ(CoverProvider::copy_file(shelf.db.toStdString(), QString(), album, 640), "");
	EXPECT_EQ(CoverProvider::copy_file(shelf.db.toStdString(), copies, 987654, 640), "");
	const QString copy = CoverProvider::copy_file(shelf.db.toStdString(), copies, album, 640);
	EXPECT_TRUE(copy.endsWith("-640.jpg")) << copy.toStdString();
	EXPECT_EQ(QImage(copy).size(), QSize(640, 512));
	EXPECT_EQ(CoverProvider::copy_file(shelf.db.toStdString(), copies, album, 640), copy);
	EXPECT_EQ(files().size(), 1);
	// What plays names it, a moment after the track; the next track of the album has it at once.
	Playback playback(&library, {}, nowhere());
	playback.setCoverCopies(copies);
	int told = 0;
	QObject::connect(&playback, &Playback::coverFileChanged, [&] { ++told; });
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.coverFile() == copy; }));
	EXPECT_EQ(told, 1);
	playback.next();
	ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));
	EXPECT_EQ(playback.coverFile(), copy);
	EXPECT_EQ(told, 1);
}

// Music handed over from outside: a file manager's "open with", the command line, a drop on the window.
// A track the cue sheet of its rip says was mastered with pre-emphasis plays with it undone, and
// the path says so; switched off, it goes on as it is, and the choice is there at the next start.
TEST(App, PreEmphasisIsUndoneWhereTheSheetSaysSo) {
	Shelf shelf("app-emphasis");
	const fs::path dir = shelf.dir / "rips" / "Old Band - Old Album";
	fs::create_directories(dir);
	const Bytes wav = test_files::wav(2, 44100, 16, Bytes((size_t)(8 * 44100) * 4, 0));
	std::FILE* f = std::fopen((dir / "01 - Boosted.wav").generic_string().c_str(), "wb");
	std::fwrite(wav.data(), 1, wav.size(), f);
	std::fclose(f);
	f = std::fopen((dir / "album.cue").generic_string().c_str(), "wb");
	const std::string sheet = "FILE \"01 - Boosted.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Boosted\"\n    FLAGS PRE\n    INDEX 01 00:00:00\n";
	std::fwrite(sheet.data(), 1, sheet.size(), f);
	std::fclose(f);
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_TRUE(playback.deemphasis());
		playback.open({QUrl::fromLocalFile(QString::fromStdString((dir / "01 - Boosted.wav").generic_string()))});
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("de-emphasis by Arietta"); })) << playback.pathText().toStdString();
		EXPECT_EQ(playback.title(), "Boosted");
		playback.setDeemphasis(false);
		ASSERT_TRUE(until([&] { return !playback.deemphasis() && playback.playing() && !playback.pathText().isEmpty() && !playback.pathText().contains("de-emphasis"); })) << playback.pathText().toStdString();
		playback.stop();
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	EXPECT_TRUE(until([&] { return !playback.deemphasis(); }));
}

TEST(App, PlaysWhatIsHandedOver) {
	Shelf shelf("app-open");
	const fs::path stray = shelf.dir / "elsewhere" / "Some Singer - Loose Songs" / "07 - Stray.wav";
	fs::create_directories(stray.parent_path());
	fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
	const QString music = QString::fromStdString((shelf.dir / "music").generic_string());
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		int opened = -1;
		QObject::connect(&playback, &Playback::opened, [&](int tracks) { opened = tracks; });
		// A file the library does not know: named by its tags, or as here by its name and folder.
		playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))});
		EXPECT_TRUE(playback.opening());
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Stray"; }));
		EXPECT_EQ(opened, 1);
		EXPECT_EQ(playback.artist(), "Some Singer");
		EXPECT_EQ(playback.albumTitle(), "Loose Songs");
		EXPECT_EQ(playback.trackId(), 0);
		EXPECT_EQ(playback.queue()->count(), 1);
		EXPECT_EQ(playback.queue()->value(0, "title").toString(), "Stray");
		ASSERT_TRUE(until([&] { return !playback.opening(); }));
		// The library's folder, to the end of the queue: its tracks as the library has them, and what plays goes on.
		playback.open({QUrl::fromLocalFile(music)}, 1);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 3; }));
		EXPECT_EQ(opened, 2);
		EXPECT_EQ(playback.title(), "Stray");
		EXPECT_EQ(playback.queue()->value(1, "title").toString(), "First");
		EXPECT_EQ(playback.queue()->value(1, "artist").toString(), "App Band");
		EXPECT_EQ(playback.queue()->value(2, "title").toString(), "Second");
		EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cApp Album\u201d (2 tracks) added to the end of the queue."));      // nothing was interrupted, so it is said
		// One file behind what is being heard, given as a plain name.
		playback.openPaths({music + "/App Band - App Album (2020)/02 - Second.wav"}, 2);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 4; }));
		EXPECT_EQ(playback.queue()->value(1, "title").toString(), "Second");
		EXPECT_EQ(playback.title(), "Stray");
		EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cSecond\u201d will play next."));
		playback.dismissMessage();
		// A file of the library, played: it is the library's track (rated, counted) and not just a file.
		playback.open({QUrl::fromLocalFile(music + "/App Band - App Album (2020)/01 - First.wav")});
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		EXPECT_NE(playback.trackId(), 0);
		EXPECT_EQ(playback.queue()->count(), 1);
		// Nothing of what is handed over can be played: said, and what plays goes on.
		EXPECT_EQ(playback.message(), "");
		playback.open({QUrl::fromLocalFile(music + "/nothing here.flac"), QUrl::fromLocalFile(shelf.db)});
		ASSERT_TRUE(until([&] { return !playback.message().isEmpty(); }));
		EXPECT_TRUE(playback.message().contains("nothing here.flac")) << playback.message().toStdString();
		EXPECT_EQ(opened, 0);
		EXPECT_EQ(playback.title(), "First");
		EXPECT_EQ(playback.queue()->count(), 1);
		playback.dismissMessage();
		// (An http or https address is a station; other addresses are no file and no station.)
		playback.open({QUrl(QStringLiteral("ftp://example.org/stream.mp3"))});
		EXPECT_TRUE(playback.message().contains("plays files")) << playback.message().toStdString();
		// Several at once, the last asked wins: "play this" takes the place of what was still being read.
		playback.open({QUrl::fromLocalFile(music)});
		playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))});
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Stray" && !playback.opening(); }));
		EXPECT_EQ(playback.queue()->count(), 1);
	}
	// A file from outside the library is in the queue of the next start like any other.
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_TRUE(until([&] { return playback.waiting(); }));
	EXPECT_EQ(playback.title(), "Stray");
	EXPECT_EQ(playback.artist(), "Some Singer");
}

// The words of the song that is shown, and the line of them that is being sung.
TEST(App, TheWordsOfASongAndTheLineBeingSung) {
	Shelf shelf("app-lyrics");
	const fs::path folder = shelf.dir / "elsewhere";
	fs::create_directories(folder);
	const auto write = [&](const std::string& name, const std::string& text) {
		std::FILE* f = std::fopen((folder / name).generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	};
	const auto silence = [&](const std::string& name, double seconds) {
		const Bytes wav = test_files::wav(1, 8000, 16, Bytes((size_t)(seconds * 8000) * 2, 0));
		write(name, std::string(wav.begin(), wav.end()));
		return QUrl::fromLocalFile(QString::fromStdString((folder / name).generic_string()));
	};
	const QUrl sung = silence("Sung.wav", 4.0), spoken = silence("Spoken.wav", 1.0), hummed = silence("Hummed.wav", 1.0);
	write("Sung.lrc", "[ti:Sung]\nA song of four lines\n[00:01.00]one\n[00:01.60]two\n[00:02.20]three\n[00:02.80]four\n");
	write("Spoken.txt", "words without times\n\nin two verses\n");

	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	QElapsedTimer clock;
	clock.start();
	std::vector<std::pair<int, qint64>> said;          // each line, and when it was said to be sung
	QObject::connect(&playback, &Playback::lyricLineChanged, [&] { said.emplace_back(playback.lyricLine(), clock.elapsed()); });
	int changes = 0;
	QObject::connect(&playback, &Playback::lyricsChanged, [&] { ++changes; });

	EXPECT_TRUE(playback.lyrics().isEmpty());
	playback.open({sung, spoken, hummed});
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Sung"; }));
	// The words come a moment after the track: found by a helper, away from the window's thread.
	ASSERT_TRUE(until([&] { return !playback.lyrics().isEmpty(); }, 900)) << "the words came too late for the first line";
	EXPECT_EQ(changes, 1);
	EXPECT_TRUE(playback.lyricsTimed());
	EXPECT_EQ(playback.lyricsFrom(), "Sung.lrc");
	ASSERT_EQ(playback.lyrics().size(), 5);
	EXPECT_EQ(playback.lyrics()[0].toMap().value("text").toString(), "A song of four lines");
	EXPECT_LT(playback.lyrics()[0].toMap().value("at").toDouble(), 0);
	EXPECT_EQ(playback.lyrics()[2].toMap().value("text").toString(), "two");
	EXPECT_DOUBLE_EQ(playback.lyrics()[2].toMap().value("at").toDouble(), 1.6);
	EXPECT_EQ(playback.lyricsText(), "A song of four lines\none\ntwo\nthree\nfour\n");
	EXPECT_EQ(playback.lyricLine(), -1);
	// Each line when it is sung: the lines are 0.6 seconds apart, and so is what is said about
	// them, though the session says where the music is only four times a second.
	ASSERT_TRUE(until([&] { return playback.lyricLine() == 4; }));
	ASSERT_EQ(said.size(), 4u);
	for (size_t i = 0; i < said.size(); ++i) EXPECT_EQ(said[i].first, (int)i + 1);
	for (size_t i = 1; i < said.size(); ++i) EXPECT_NEAR((double)(said[i].second - said[i - 1].second), 600.0, 90.0) << "line " << i + 1;

	// During a pause the line stays; a jump is a jump in the words too.
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.paused(); }));
	EXPECT_EQ(playback.lyricLine(), 4);
	playback.seek(1.7);
	ASSERT_TRUE(until([&] { return playback.lyricLine() == 2; }));
	playback.seek(0.2);
	ASSERT_TRUE(until([&] { return playback.lyricLine() == -1; }));
	QCoreApplication::processEvents(QEventLoop::AllEvents, 400);
	EXPECT_EQ(playback.lyricLine(), -1);               // paused: no line comes by itself
	playback.seek(2.5);
	ASSERT_TRUE(until([&] { return playback.lyricLine() == 3; }));

	// The next song has words without times: shown, and no line of them is lit.
	changes = 0;
	playback.next();
	ASSERT_TRUE(until([&] { return playback.title() == "Spoken" && !playback.lyrics().isEmpty(); }));
	EXPECT_FALSE(playback.lyricsTimed());
	EXPECT_EQ(playback.lyricsFrom(), "Spoken.txt");
	EXPECT_EQ(playback.lyricsText(), "words without times\n\nin two verses\n");
	EXPECT_EQ(playback.lyricLine(), -1);
	EXPECT_EQ(changes, 2);                             // the words of the song before went, these came
	// The one after it has none: the words of the song before are not left standing.
	playback.next();
	ASSERT_TRUE(until([&] { return playback.title() == "Hummed"; }));
	EXPECT_TRUE(playback.lyrics().isEmpty());
	EXPECT_EQ(playback.lyricsFrom(), "");
	// "Previous" three times at once: the words are those of the song that is shown in the end.
	playback.togglePause();
	playback.previous();
	playback.previous();
	ASSERT_TRUE(until([&] { return playback.title() == "Sung" && playback.lyrics().size() == 5; }));
	EXPECT_EQ(playback.lyricsFrom(), "Sung.lrc");
}

// Files from anywhere into a playlist: read like what is handed over to be played, and put
// at the playlist's end; what plays is not touched.
TEST(App, FilesFromAnywhereGoIntoAPlaylist) {
	Shelf shelf("app-playlist-files");
	const fs::path stray = shelf.dir / "elsewhere" / "Some Singer - Loose Songs" / "07 - Stray.wav";
	fs::create_directories(stray.parent_path());
	fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
	const QString music = QString::fromStdString((shelf.dir / "music").generic_string());
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.setNoteTime(200);
	const qint64 list = library.newPlaylist("Mixed");
	ASSERT_NE(list, 0);
	library.openPlaylist(list);
	int opened = -1;
	QObject::connect(&playback, &Playback::opened, [&](int tracks) { opened = tracks; });
	// Something plays meanwhile, and goes on playing.
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
	// A file the library does not know, and the library's folder: three entries, in that order.
	playback.addToPlaylist(list, {QUrl::fromLocalFile(QString::fromStdString(stray.generic_string())), QUrl::fromLocalFile(music)});
	ASSERT_TRUE(until([&] { return library.playlistEntries()->count() == 3; }));
	EXPECT_EQ(opened, 3);
	EXPECT_EQ(library.playlistEntries()->value(0, "title").toString(), "Stray");
	EXPECT_EQ(library.playlistEntries()->value(0, "artist").toString(), "Some Singer");
	EXPECT_EQ(library.playlistEntries()->value(0, "trackId").toLongLong(), 0);          // not of the library
	EXPECT_EQ(library.playlistEntries()->value(1, "title").toString(), "First");
	EXPECT_NE(library.playlistEntries()->value(1, "trackId").toLongLong(), 0);          // the library's own track
	EXPECT_EQ(library.playlistEntries()->value(2, "title").toString(), "Second");
	EXPECT_TRUE(playback.message().contains("3 tracks were added")) << playback.message().toStdString();
	ASSERT_TRUE(until([&] { return playback.message().isEmpty(); }, 2000));
	EXPECT_EQ(playback.title(), "First");
	EXPECT_EQ(playback.queue()->count(), 2);                                            // the queue is as it was
	// "Play this" for something else while files for a playlist are being read: both happen.
	playback.addToPlaylist(list, {QUrl::fromLocalFile(music)});
	playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))});
	ASSERT_TRUE(until([&] { return library.playlistEntries()->count() == 5 && playback.title() == "Stray"; }));
	// What is no music is said, and nothing is added.
	playback.addToPlaylist(list, {QUrl::fromLocalFile(shelf.db)});
	ASSERT_TRUE(until([&] { return playback.message().contains("Nothing in what was handed over"); }));
	EXPECT_EQ(library.playlistEntries()->count(), 5);
	// And it plays from the playlist, the stray file included.
	playback.playPlaylist(list, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Stray" && playback.queue()->count() == 5; }));
}

// What an album and its tracks are called, put right in the app: kept in the library, over
// what the files say, and the files are what they were.
TEST(App, NamesPutRightStayInTheLibrary) {
	Shelf shelf("app-names");
	const fs::path first = shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav";
	const auto size_before = fs::file_size(first);
	const auto time_before = fs::last_write_time(first);
	qint64 track_one = 0, track_two = 0;
	{
		LibraryStore library(shelf.db);
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		QVariantMap names = library.albumNames(album);
		EXPECT_EQ(names.value("album").toString(), "App Album");
		EXPECT_EQ(names.value("albumartist").toString(), "App Band");
		EXPECT_EQ(names.value("date").toString(), "2020");
		EXPECT_EQ(names.value("corrected").toInt(), 0);
		const QVariantList tracks = names.value("tracks").toList();
		ASSERT_EQ(tracks.size(), 2);
		EXPECT_EQ(tracks[0].toMap().value("title").toString(), "First");
		EXPECT_EQ(tracks[1].toMap().value("track").toInt(), 2);
		track_one = tracks[0].toMap().value("trackId").toLongLong();
		track_two = tracks[1].toMap().value("trackId").toLongLong();
		library.rate(track_one, 9);
		// The album under another name and year, one track under another title, the other by two artists.
		library.correctAlbum(album, {{"album", "The App Album"}, {"date", "1999"}, {"genre", "Test Music; Silence"}},
		                     {QVariantMap{{"trackId", track_one}, {"title", "The First"}}, QVariantMap{{"trackId", track_two}, {"artist", "App Band; A Guest"}}});
		library.waitForScan();
		ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 1 && library.albums()->value(0, "title").toString() == "The App Album"; }));
		EXPECT_EQ(library.albums()->value(0, "year").toInt(), 1999);
		const qint64 now = library.albumOfTrack(track_one);
		EXPECT_EQ(now, library.albums()->value(0, "albumId").toLongLong());
		library.openAlbum(now);
		ASSERT_EQ(library.albumTracks()->count(), 2);
		EXPECT_EQ(library.albumTracks()->value(0, "title").toString(), "The First");
		EXPECT_EQ(library.albumTracks()->value(0, "trackId").toLongLong(), track_one);      // the same track: its rating is its own
		EXPECT_EQ(library.ratingOf(track_one), 9);
		EXPECT_EQ(library.albumTracks()->value(1, "artist").toString(), "App Band, A Guest");
		names = library.albumNames(now);
		EXPECT_EQ(names.value("corrected").toInt(), 2);
		EXPECT_EQ(names.value("genre").toString(), "Test Music; Silence");
		EXPECT_EQ(names.value("tracks").toList()[1].toMap().value("artist").toString(), "App Band; A Guest");       // as it was typed
		library.search("guest");
		EXPECT_TRUE(until([&] { return library.foundTracks()->count() == 1; }));
	}
	// The file is what it was, to the byte and the second.
	EXPECT_EQ(fs::file_size(first), size_before);
	EXPECT_EQ(fs::last_write_time(first), time_before);
	// At the next start it is all still so; and taken back, the files' own words are there again.
	LibraryStore library(shelf.db);
	ASSERT_EQ(library.albums()->count(), 1);
	EXPECT_EQ(library.albums()->value(0, "title").toString(), "The App Album");
	library.uncorrectAlbum(library.albums()->value(0, "albumId").toLongLong());
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->value(0, "title").toString() == "App Album"; }));
	library.openAlbum(library.albums()->value(0, "albumId").toLongLong());
	EXPECT_EQ(library.albumTracks()->value(0, "title").toString(), "First");
	EXPECT_EQ(library.albumTracks()->value(1, "artist").toString(), "App Band");
	EXPECT_EQ(library.ratingOf(track_one), 9);
}

// What was put right is written into the files when the listener says so, and then is the
// files' own: nothing needs to be kept over them, and all is shown as before.
TEST(App, NamesPutRightAreWrittenIntoTheFilesWhenAsked) {
	Shelf shelf("app-names-written");
	const fs::path folder = shelf.dir / "music" / "App Band - App Album (2020)";
	shelf.put("App Band - App Album (2020)/03 - Long.wav", 20);
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 1; }));
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	QVariantList tracks = library.albumNames(album).value("tracks").toList();
	ASSERT_EQ(tracks.size(), 3);
	const qint64 track_one = tracks[0].toMap().value("trackId").toLongLong();
	library.rate(track_one, 9);
	// Nothing is put right yet: there is nothing to write.
	EXPECT_EQ(library.namesPlan(album).value("files").toInt(), 0);
	library.correctAlbum(album, {{"album", "The App Album"}, {"albumartist", "The App Band"}}, {QVariantMap{{"trackId", track_one}, {"title", "The First"}}});
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->value(0, "title").toString() == "The App Album"; }));
	const qint64 now = library.albumOfTrack(track_one);
	EXPECT_EQ(library.albumNames(now).value("corrected").toInt(), 3);
	arietta::Tags tags;
	ASSERT_TRUE(arietta::read_tags((folder / "01 - First.wav").generic_string(), tags));
	EXPECT_EQ(tags.album, "");                                   // these files say nothing themselves: their names are their folder's
	const QVariantMap plan = library.namesPlan(now);
	EXPECT_EQ(plan.value("files").toInt(), 3);
	EXPECT_EQ(plan.value("already").toInt(), 0);
	EXPECT_TRUE(plan.value("kept").toList().isEmpty());
	ASSERT_TRUE(arietta::read_tags((folder / "01 - First.wav").generic_string(), tags));
	EXPECT_EQ(tags.album, "");                                   // asking what would be done does nothing

	// The long track plays while its file is given its names: the player has the file it opened, and plays on.
	playback.playAlbum(now, 2);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Long" && playback.position() > 0.2; }));
	int written = -1, already = -1;
	QVariantList kept;
	bool stopped = true;
	QObject::connect(&library, &LibraryStore::namesWritten, &library, [&](int w, int a, const QVariantList& k, bool s) {
		written = w;
		already = a;
		kept = k;
		stopped = s;
	});
	library.writeNames(now);
	EXPECT_TRUE(library.writingNames());
	library.waitForNames();
	ASSERT_TRUE(until([&] { return written >= 0; }));
#ifdef _WIN32
	// On Windows a file that a program has open cannot be replaced, and the player has the long
	// track open: that file is left as it was, with the reason, and keeps its correction.
	EXPECT_EQ(written, 2);
	ASSERT_EQ(kept.size(), 1);
	EXPECT_EQ(kept[0].toMap().value("file").toString(), "03 - Long.wav");
	EXPECT_TRUE(kept[0].toMap().value("why").toString().contains("another program has it open")) << kept[0].toMap().value("why").toString().toStdString();
	const int left = 1;
#else
	EXPECT_EQ(written, 3);
	EXPECT_TRUE(kept.isEmpty());
	const int left = 0;
#endif
	EXPECT_EQ(already, 0);
	EXPECT_FALSE(stopped);
	EXPECT_FALSE(library.writingNames());
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning(); }));
	// The files say it themselves now ...
	ASSERT_TRUE(arietta::read_tags((folder / "01 - First.wav").generic_string(), tags));
	EXPECT_EQ(tags.title, "The First");
	EXPECT_EQ(tags.album, "The App Album");
	EXPECT_EQ(tags.album_artists, (std::vector<std::string>{"The App Band"}));
	ASSERT_TRUE(arietta::read_tags((folder / "02 - Second.wav").generic_string(), tags));
	EXPECT_EQ(tags.album, "The App Album");
	EXPECT_EQ(tags.title, "");                                   // its title was never put right: it is still the file's name
	for (const fs::directory_entry& e : fs::directory_iterator(folder)) EXPECT_NE(e.path().filename().generic_string()[0], '.') << e.path();
	// ... and the library shows what it showed, with nothing kept over the files.
	const qint64 after = library.albumOfTrack(track_one);
	const QVariantMap names = library.albumNames(after);
	EXPECT_EQ(names.value("corrected").toInt(), left);
	EXPECT_EQ(names.value("album").toString(), "The App Album");
	EXPECT_EQ(names.value("albumartist").toString(), "The App Band");
	tracks = names.value("tracks").toList();
	ASSERT_EQ(tracks.size(), 3);
	EXPECT_EQ(tracks[0].toMap().value("title").toString(), "The First");
	EXPECT_EQ(tracks[0].toMap().value("trackId").toLongLong(), track_one);
	EXPECT_EQ(tracks[1].toMap().value("title").toString(), "Second");
	EXPECT_EQ(library.ratingOf(track_one), 9);
	EXPECT_EQ(library.albums()->count(), 1);
	EXPECT_EQ(library.namesPlan(after).value("files").toInt(), left);
	// What was playing plays on, from the file as it was when it was opened.
	const double at = playback.position();
	ASSERT_TRUE(until([&] { return playback.position() > at + 0.3; }));
	EXPECT_TRUE(playback.playing());
	EXPECT_EQ(playback.title(), "Long");
}

// --- Every album of a page, and a queue that is a whole library ------------------------------------

// "Play all", "Albums at random", "Tracks at random" above the albums: the queue is every
// album shown, and shuffling is set to match, so that shuffling by albums has albums to
// work on.
TEST(App, EveryAlbumOfAPageIsPlayedInOrderOrAtRandom) {
	Shelf shelf("app-all-albums");
	// Three more albums of three tracks, by two artists.
	for (const char* album : {"App Band - Blue (2021)", "Other Band - Green (2019)", "Other Band - Red (2022)"})
		for (const char* track : {"01 - Ay.wav", "02 - Bee.wav", "03 - Cee.wav"}) shelf.put(std::string(album) + "/" + track, 0.4);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_EQ(library.albums()->count(), 4);
	const auto albums_in_queue = [&] {
		QStringList order;
		for (int i = 0; i < playback.queue()->count(); ++i)
			if (order.isEmpty() || order.back() != playback.queue()->value(i, "album").toString()) order.push_back(playback.queue()->value(i, "album").toString());
		return order;
	};
	QStringList shown;
	for (int i = 0; i < library.albums()->count(); ++i) shown.push_back(library.albums()->value(i, "title").toString());

	// In the order shown.
	playback.playAlbums("all", 0);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 11; }));
	EXPECT_EQ(albums_in_queue(), shown);
	EXPECT_EQ(playback.shuffleMode(), 0);
	EXPECT_TRUE(playback.message().contains("4 albums (11 tracks) one after the other")) << playback.message().toStdString();
	EXPECT_TRUE(playback.queue()->value(0, "current").toBool());

	// The albums at random: each whole and in its own order, whichever comes first.
	for (int round = 0; round < 6; ++round) {
		playback.playAlbums("all", 2);
		ASSERT_TRUE(until([&] { return playback.shuffleMode() == 2 && playback.queue()->count() == 11 && playback.playing(); }));
		const QStringList order = albums_in_queue();
		ASSERT_EQ(order.size(), 4) << order.join(" | ").toStdString();       // no album is cut in two
		QStringList sorted = order, all = shown;
		sorted.sort();
		all.sort();
		EXPECT_EQ(sorted, all);
		for (int i = 0; i + 1 < playback.queue()->count(); ++i)
			if (playback.queue()->value(i, "album") == playback.queue()->value(i + 1, "album"))
				EXPECT_LT(playback.queue()->value(i, "title").toString(), playback.queue()->value(i + 1, "title").toString()) << i;      // the titles are in the order of the alphabet as the tracks are in theirs
	}
	EXPECT_TRUE(playback.message().contains("at random, each from its first track to its last")) << playback.message().toStdString();

	// The tracks at random: all of them, once each.
	playback.playAlbums("all", 1);
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 1 && playback.queue()->count() == 11; }));
	QSet<qint64> entries;
	for (int i = 0; i < playback.queue()->count(); ++i) entries.insert(playback.queue()->value(i, "entryId").toLongLong());
	EXPECT_EQ(entries.size(), 11);

	// The albums of one artist.
	const qint64 other = [&] {
		for (int i = 0; i < library.artists()->count(); ++i)
			if (library.artists()->value(i, "name").toString() == "Other Band") return library.artists()->value(i, "personId").toLongLong();
		return qint64(0);
	}();
	ASSERT_NE(other, 0);
	library.showArtist(other);
	playback.playAlbums("artist", 0);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 6 && playback.shuffleMode() == 0; }));
	EXPECT_EQ(albums_in_queue(), (QStringList{"Green", "Red"}));

	// Shuffling by albums with one album in the queue changes nothing, and that is said.
	playback.stop();
	playback.dismissMessage();
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && albums_in_queue().size() == 1; }));
	playback.cycleShuffle();
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 1; }));
	EXPECT_FALSE(playback.message().contains("one album"));
	playback.cycleShuffle();
	ASSERT_TRUE(until([&] { return playback.shuffleMode() == 2; }));
	EXPECT_TRUE(playback.message().contains("The queue holds one album, so there are no albums to shuffle")) << playback.message().toStdString();
	playback.stop();
}

// The albums page and the tracks page narrowed by the choices above them and sorted; what is
// played from them is what they show.
TEST(App, TheLibrarysPagesAreNarrowedAndSorted) {
	Shelf shelf("app-browse");
	for (const char* album : {"App Band - Blue (2021)", "Other Band - Green (2019)", "Other Band - Red (2022)"})
		for (const char* track : {"01 - Ay.wav", "02 - Bee.wav", "03 - Cee.wav"}) shelf.put(std::string(album) + "/" + track, 0.4, std::string(album).find("Blue") != std::string::npos ? 6 : 1);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const auto titles = [](RowModel* m) {
		QStringList out;
		for (int i = 0; i < m->count(); ++i) out.push_back(m->value(i, "title").toString());
		return out;
	};
	ASSERT_EQ(library.albums()->count(), 4);
	EXPECT_EQ(library.albumsAll(), 4);
	library.setAlbumsView({{"sort", "format"}});
	EXPECT_EQ(titles(library.albums()).last(), "Blue");     // same WAV format, six channels
	library.setAlbumsView({{"sort", "format"}, {"down", true}});
	EXPECT_EQ(titles(library.albums()).first(), "Blue");
	library.setAlbumsView({{"sort", "tracks"}});
	EXPECT_EQ(titles(library.albums()).first(), "App Album");
	library.setAlbumsView({{"sort", "tracks"}, {"down", true}});
	EXPECT_EQ(titles(library.albums()).last(), "App Album");
	library.setAlbumsView({{"sort", "year"}, {"down", true}, {"list", true}});
	EXPECT_EQ(titles(library.albums()), (QStringList{"Red", "Blue", "App Album", "Green"}));
	EXPECT_TRUE(library.albumsView().value("list").toBool());           // kept as it came
	library.setAlbumsView({{"sort", "title"}, {"words", "other"}});
	EXPECT_EQ(titles(library.albums()), (QStringList{"Green", "Red"}));
	EXPECT_EQ(library.albumsAll(), 4);
	EXPECT_EQ(library.viewRule("albums").toStdString(), arietta::browse_rule({.words = "other"}));
	library.setAlbumsView({{"decade", 2010}});
	EXPECT_EQ(titles(library.albums()), (QStringList{"Green"}));
	library.setAlbumsView({{"kind", "hires"}});
	EXPECT_EQ(library.albums()->count(), 0);
	library.setAlbumsView({{"kind", "cd"}, {"sort", "random"}});
	EXPECT_EQ(library.albums()->count(), 4);
	library.setAlbumsView({{"kind", "format:WAV"}, {"sort", "title"}, {"words", "other"}});
	// "Play all" plays the albums shown.
	playback.playAlbums("all", 0);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 6; }));
	EXPECT_EQ(playback.queue()->value(0, "album").toString(), "Green");
	playback.stop();
	// What the choices can be.
	const QVariantMap choices = library.browseChoices();
	ASSERT_EQ(choices.value("formats").toList().size(), 1);
	EXPECT_EQ(choices.value("formats").toList()[0].toMap().value("name").toString(), "WAV");
	EXPECT_EQ(choices.value("formats").toList()[0].toMap().value("tracks").toInt(), 11);
	EXPECT_EQ(choices.value("decades").toList(), (QVariantList{2010, 2020}));

	// The tracks page: nothing is read until it is looked at.
	EXPECT_EQ(library.tracks()->count(), 0);
	library.lookAtTracks();
	EXPECT_EQ(library.tracks()->count(), 11);
	library.setTracksView({{"sort", "title"}, {"down", true}});
	EXPECT_EQ(library.tracks()->value(0, "title").toString(), "Second");
	library.setTracksView({{"words", "green"}, {"sort", "title"}});
	EXPECT_EQ(titles(library.tracks()), (QStringList{"Ay", "Bee", "Cee"}));
	EXPECT_EQ(library.tracks()->value(0, "year").toInt(), 2019);
	EXPECT_EQ(library.tracksTime(), "0:01");
	EXPECT_EQ(library.viewRule("tracks").toStdString(), arietta::browse_rule({.words = "green"}) + " order by title");
	playback.playShownTracks(1);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 3 && playback.playing(); }));
	EXPECT_EQ(playback.currentIndex(), 1);
	playback.stop();

	// New music is shown as the pages are narrowed.
	library.setTracksView({{"words", "other"}, {"sort", "title"}});
	shelf.put("Other Band - Yellow (2023)/01 - Dee.wav", 0.4);
	// The scan has prepared its rows when it announces completion. A rating
	// changed by that signal must survive the subsequent model refresh.
	const auto edit = QObject::connect(&library, &LibraryStore::scanChanged, &library, [&] {
		if (!library.scanning()) library.rate(library.tracks()->value(0, "trackId").toLongLong(), 8);
	});
	library.rescan();
	library.waitForScan();
	QObject::disconnect(edit);
	EXPECT_EQ(library.tracks()->value(0, "rating").toInt(), 8);
	EXPECT_EQ(library.tracks()->count(), 7);
	EXPECT_EQ(titles(library.albums()), (QStringList{"Green", "Red", "Yellow"}));
	EXPECT_EQ(library.albumsAll(), 5);
	library.setTracksView({{"words", "other"}});
	EXPECT_EQ(library.tracks()->count(), 7);
}

// After a seek the bar shows the place asked for at once, and does not go back to the place
// before while the player gets there (its reports come four times a second).
TEST(App, ASeekIsShownAtOnce) {
	Shelf shelf("app-seek");
	shelf.put("App Band - App Album (2020)/03 - Long.wav", 6);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.playAlbum(album, 2);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Long" && playback.position() > 0.5; }));
	playback.seek(4.0);
	EXPECT_DOUBLE_EQ(playback.position(), 4.0);
	QElapsedTimer clock;
	clock.start();
	double lowest = 10, highest = 0;
	while (clock.elapsed() < 800) {
		QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
		lowest = std::min(lowest, playback.position());
		highest = std::max(highest, playback.position());
	}
	EXPECT_GE(lowest, 3.95);
	EXPECT_LT(highest, 5.2);
	EXPECT_GT(highest, 4.2);                                      // and it went on from there
	playback.stop();
}

TEST(App, TheVisualsKeepBothChannelsEvenWhenTheyCancelInMono) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	sound.look(true);
	constexpr int rate = 48000;
	arietta::AudioFormat format;
	format.rate = rate;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [] { return 0.5; });
	sound.setClock([] { return 0.5; });
	std::vector<float> pcm(rate);
	const auto draw = [&](int left, int right) {
		tap->cut(&sound);
		for (int i = 0; i < rate / 2; ++i) {
			pcm[2 * i] = 0.5f * float(std::sin(2 * M_PI * left * i / rate));
			pcm[2 * i + 1] = -0.5f * float(std::sin(2 * M_PI * right * i / rate));
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		sound.step(1.0 / 60);
	};
	const auto peak = [](const QList<QPointF>& points, double hz) {
		const auto at = [](QPointF p) { return std::abs(p.y() - 250); };
		const auto best = std::max_element(points.begin(), points.end(), [&](QPointF a, QPointF b) { return at(a) < at(b); });
		ASSERT_NE(best, points.end());
		EXPECT_NEAR(best->x(), std::log(hz / 20) / std::log(1000.) * 1000, 15);
		EXPECT_GT(at(*best), 2.);
	};
	draw(440, 3000);
	peak(sound.leftCurve(), 440);
	peak(sound.rightCurve(), 3000);
	draw(1000, 1000);
	peak(sound.leftCurve(), 1000);
	peak(sound.rightCurve(), 1000);
	const auto curve = sound.curve();
	ASSERT_FALSE(curve.isEmpty());
	EXPECT_LT(curve[int(std::log(1000. / 20) / std::log(sound.top() / 20) * SoundPictures::kBands)].y(), 420);   // 1 kHz is still present in the combined spectrum.
	tap->pause(&sound, true);
	QSignalSpy frames(&sound, &SoundPictures::changed);
	sound.step(1.0 / 60);
	EXPECT_EQ(frames.count(), 0);
	tap->end(&sound);
	sound.step(1.0 / 60);
	EXPECT_TRUE(sound.silent());
	EXPECT_LE(sound.meters()[0], -119);
}

TEST(App, VisualsMetersKeepTimeInThePopOut) {
	const auto read = [](int fps) {
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		tap->want(true);
		constexpr int rate = 48000;
		arietta::AudioFormat format;
		format.rate = rate;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		double now = 0;
		tap->begin(&sound, format, [&] { return now; });
		sound.setClock([&] { return now; });
		std::vector<float> pcm(3 * rate * 2);
		for (int i = 0; i < rate / 2; ++i)
			pcm[2 * i] = 0.5f * float(std::sin(2 * M_PI * 1000 * i / rate));
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		QList<qreal> values;
		for (int frame = 1; frame <= 3 * fps; ++frame) {
			now = double(frame) / fps;
			sound.step(1.0 / fps);
			if (frame == fps / 10) values << sound.vu()[0];
			if (frame == fps) values << sound.meters()[0];
			if (frame == 2 * fps) {
				const auto caps = sound.barPeaks();
				values << *std::max_element(caps.begin(), caps.end());
			}
		}
		values << sound.meters()[4];
		tap->end(&sound);
		return values;
	};
	const auto full = read(60), compact = read(30);
	EXPECT_NEAR(full[1], -18.02, 0.1);   // -6 dB peak, then 0.5 s at 24 dB/s
	EXPECT_NEAR(full[3], -12.02, 0.1);   // held for 2 s, then 0.5 s at 12 dB/s
	for (int i = 0; i < 4; ++i) EXPECT_NEAR(compact[i], full[i], 0.02) << i;
}

// The needles go with the music: on a drum that comes twice a second over a held tone they swing over a good part
// of the scale each time. (By the VU standard's 300 ms they hardly moved, 2026-12-26.) A held tone reads what it is.
TEST(App, TheNeedlesGoWithTheMusic) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	tap->want(true);
	double heard = 0;
	arietta::AudioFormat format;
	format.rate = 48000;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	std::vector<float> pcm(2 * 4 * 48000);
	for (size_t i = 0; i < pcm.size() / 2; ++i) {
		const double t = double(i) / 48000, since = std::fmod(t, 0.5);
		pcm[2 * i] = float(0.15 * std::sin(2 * M_PI * 1000 * t) + 0.7 * std::exp(-since * 16) * std::sin(2 * M_PI * 70 * since));
		pcm[2 * i + 1] = float(0.5 * std::sin(2 * M_PI * 1000 * t));
	}
	tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	double least = 9, most = -99, steady[2] = {9, -99};
	for (int i = 0; i < 210; ++i) {
		heard += 1. / 60;
		sound.step(1. / 60);
		if (i < 90) continue;
		least = std::min(least, sound.vu()[0]), most = std::max(most, sound.vu()[0]);
		steady[0] = std::min(steady[0], sound.vu()[1]), steady[1] = std::max(steady[1], sound.vu()[1]);
	}
	tap->end(&sound);
	EXPECT_GT(most - least, 8) << least << " to " << most;
	EXPECT_NEAR(steady[0], 0, 0.1) << "a tone at -6 dBFS is 0 VU";
	EXPECT_NEAR(steady[1], 0, 0.1);
}

TEST(App, ThePaintedLandscapeHasALiveLineAndAgesFromGoldToViolet) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	tap->want(true);
	double heard = 0;
	arietta::AudioFormat format;
	format.rate = 48000;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	constexpr int n = 6 * 48000;
	std::vector<float> pcm(2 * n);
	for (int i = 0; i < n; ++i)
		pcm[2 * i] = pcm[2 * i + 1] = 0.4f * float(std::sin(2 * M_PI * (i % 100) / 100));
	tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	SoundArt art;
	art.setSize(QSizeF(1440, 810));
	const auto frame = [&] {
		sound.step(1. / 60);
		art.capture(&sound, SoundArt::Landscape);
		QImage result(1440, 810, QImage::Format_RGB32);
		QPainter painter(&result);
		art.paint(&painter);
		painter.end();
		return result;
	};
	heard = 0.5;
	const auto first = frame();
	QImage history;
	while (heard < 5.4) heard += 0.05, history = frame();
	EXPECT_TRUE(first != history);
	int live = 0, gold = 0, violet = 0;
	double golden = 0, violets = 0;
	for (int y = 0; y < history.height(); ++y) {
		const auto* line = reinterpret_cast<const QRgb*>(history.constScanLine(y));
		for (int x = 0; x < history.width(); ++x) {
			const auto p = line[x];
			if (qRed(p) > 220 && qBlue(p) > 170) ++live;
			if (qRed(p) > 110 && qGreen(p) > 2 * qBlue(p)) ++gold, golden += y;
			if (qBlue(p) > 40 && qBlue(p) > qRed(p) && qRed(p) > qGreen(p) + 6) ++violet, violets += y;
		}
	}
	EXPECT_GT(live, 100);
	ASSERT_GT(gold, 100);
	ASSERT_GT(violet, 100);
	EXPECT_GT(golden / gold, violets / violet + 100) << "the oldest lies furthest back";
	tap->pause(&sound, true);
	heard += 0.1;
	EXPECT_TRUE(frame() == history);
	tap->end(&sound);
	const auto stopped = frame();
	QImage blank(stopped.size(), stopped.format());
	blank.fill(0xff131316);
	EXPECT_TRUE(stopped == blank);
}

// What the pictures are measured with: red counts by itself, also where it is as bright as what it changes with, and
// what is small, fine or slow does not count.
TEST(App, FlashingIsMeasuredAsWcagSays) {
	const auto film = [](double hz, QRgb a, QRgb b, double part = 1) {
		QImage image(512, 288, QImage::Format_RGB32);
		FlashCheck check(image.width(), image.height(), 60);
		for (int i = 0; i < 90; ++i) {
			image.fill(b);
			if (std::fmod(i * hz / 60, 1) < 0.5) QPainter(&image).fillRect(0, 0, (int)(image.width() * part), image.height(), QColor(a));
			check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
		}
		return check.result();
	};
	const QRgb black = qRgb(0, 0, 0), red = qRgb(255, 0, 0);
	const auto r = film(5, red, black), slow = film(2.5, red, black), equal = film(5, red, qRgb(127, 127, 127)), dark = film(5, qRgb(80, 0, 0), black);
	EXPECT_GT(r.together, 3);
	EXPECT_GT(r.red_together, 3);
	EXPECT_TRUE(slow.within()) << slow.together << " " << slow.red_together;
	EXPECT_EQ(equal.together, 0) << "as bright as the grey";
	EXPECT_GT(equal.red_together, 3);
	EXPECT_EQ(dark.together, 0);
	EXPECT_GT(dark.red_together, 3) << "a dark red counts";
	EXPECT_GT(film(5, qRgb(35, 0, 0), qRgb(0, 80, 0)).red_together, 3) << "a very dark one too: WCAG names no least light";
	EXPECT_EQ(film(5, qRgb(19, 19, 22), black).red_together, 0);
	const auto orange = film(5, qRgb(255, 140, 0), black), blue = film(5, qRgb(0, 0, 255), black), small = film(5, red, black, 0.05);
	EXPECT_EQ(orange.red_together, 0) << "not saturated";
	EXPECT_EQ(blue.red_together, 0);
	EXPECT_TRUE(small.within()) << small.scattered << " " << small.red_scattered;

	// Between two colours as bright as each other, one of them a saturated red (R 0.85 of the sum, linear).
	const auto wine = film(5, qRgb(150, 0, 76), qRgb(0, 80, 0));
	EXPECT_EQ(wine.together, 0);
	EXPECT_GT(wine.red_together, 3);
	// As much as a tenth, and the darker of the two below 0.8 (linear).
	EXPECT_EQ(film(5, qRgb(255, 255, 255), qRgb(232, 232, 232)).together, 0) << "1.0 and 0.81";
	EXPECT_GT(film(5, qRgb(255, 255, 255), qRgb(228, 228, 228)).together, 3) << "1.0 and 0.77";
	EXPECT_EQ(film(5, qRgb(87, 87, 87), black).together, 0) << "0.095";
	EXPECT_GT(film(5, qRgb(92, 92, 92), black).together, 3) << "0.107";
}

// A field of 341 by 256 pixels lies anywhere on the screen, at its edges too, and what rises in one place while it falls in
// another is not nothing.
TEST(App, FlashingIsLookedForInEveryPlace) {
	const auto film = [](const std::function<void(QPainter&, double)>& paint, QSize size = QSize(1024, 768)) {
		QImage image(size, QImage::Format_RGB32);
		FlashCheck check(image.width(), image.height(), 60);
		for (int i = 0; i < 90; ++i) {
			image.fill(Qt::black);
			QPainter painter(&image);
			paint(painter, i / 60.);
			painter.end();
			check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
		}
		return check.result();
	};
	const auto on = [](double at, double hz) { return std::fmod(at * hz, 1) < 0.5; };
	const auto edge = [&](int wide) { return film([&, wide](QPainter& p, double at) { if (on(at, 5)) p.fillRect(1024 - wide, 0, wide, 768, Qt::white); }); };
	EXPECT_FALSE(edge(96).within()) << "28 % of the field at the right edge";
	EXPECT_TRUE(edge(80).within()) << edge(80).scattered;
	const auto corner = film([&](QPainter& p, double at) { if (on(at, 5)) p.fillRect(1024 - 180, 768 - 136, 180, 136, Qt::white); });
	EXPECT_FALSE(corner.within()) << "28 % of the field in the corner";
	// Two halves in turn, each going on and off five times a second, and four quarters each less than three times.
	const auto halves = film([&](QPainter& p, double at) { p.fillRect(on(at, 5) ? 0 : 512, 0, 512, 768, Qt::white); });
	EXPECT_GT(halves.together, 3);
	const auto stripes = film([&](QPainter& p, double at) {
		const int turn = (int)(at * 5) % 2;                                    // (each stripe 2.5 times a second, one of them in every fifth)
		if (on(at, 5)) for (int x = turn * 96; x < 1024; x += 192) p.fillRect(x, 0, 96, 768, Qt::white);
	});
	EXPECT_GT(stripes.together, 3) << "other places each time";
	// Four strips of 60 pixels, black, white, black, white: the first two change places for a tenth of a second, then the
	// others, and once more. A third of a field flashes at once, four times in a second, but only half of that rises or falls.
	const auto swapped = [&](int times) {
		return film([times](QPainter& p, double at) {
			const int frame = (int)std::lround(at * 60), pulse = frame % 12 >= 6 ? frame / 12 : -1;
			for (int strip = 0; strip < 4; ++strip)
				if ((strip % 2 == 1) != (pulse >= 0 && pulse < times && pulse % 2 == strip / 2)) p.fillRect(strip * 60, 0, 60, 768, Qt::white);
		});
	};
	EXPECT_EQ(swapped(4).together, 4) << "half of it rises while the other half falls";
	EXPECT_EQ(swapped(3).together, 3);
	EXPECT_TRUE(swapped(3).within());
	// What only moves is no flashing: a bright bar once across, a thin line that wanders up and down.
	const auto bar = film([](QPainter& p, double at) { p.fillRect((int)(at * 700) - 100, 0, 200, 768, Qt::white); });
	EXPECT_TRUE(bar.within()) << bar.scattered << " " << bar.together;
	const auto line = film([](QPainter& p, double at) { p.fillRect(0, 384 + (int)(300 * std::sin(at * 25)), 1024, 4, Qt::white); });
	EXPECT_TRUE(line.within()) << line.scattered << " " << line.together;
}

// Strips that go on and off at random, some of them in step. Which of them are lit while the others are dark makes them no less
// of a flash: counted by what rises and what falls alone, half of what is too much passed that way.
TEST(App, FlashingIsNoLessWhereOnePartLightsUpAsAnotherGoesOut) {
	std::minstd_rand dice(11);
	int over = 0;
	for (int run = 0; run < 24; ++run) {
		constexpr int strips = 8, frames = 80;
		const int groups = 1 + (int)(dice() % 4);
		std::array<int, strips> group;
		std::array<bool, strips> other;
		for (int s = 0; s < strips; ++s) group[(size_t)s] = (int)(dice() % (unsigned)groups), other[(size_t)s] = dice() % 2;
		std::array<std::array<bool, frames>, 4> lit{};
		for (auto& of : lit) for (int f = 0, next = 3 + (int)(dice() % 20), on = 0; f < frames; of[(size_t)f++] = on) if (f == next) on = !on, next += 4 + (int)(dice() % 24);
		FlashCheck::Result result[2];
		for (const bool mixed : {false, true}) {
			QImage image(128, 96, QImage::Format_RGB32);
			FlashCheck check(image.width(), image.height(), 60);
			for (int f = 0; f < frames; ++f) {
				image.fill(Qt::black);
				QPainter p(&image);
				for (int s = 0; s < strips; ++s)
					if (lit[(size_t)group[(size_t)s]][(size_t)f] != (mixed && other[(size_t)s])) p.fillRect(s * 5, 0, 5, 96, Qt::white);
				p.end();
				check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
			}
			result[mixed] = check.result();
		}
		over += !result[0].within();
		// (Half a flash less where some of them begin just as others end.)
		EXPECT_GE(result[1].together, result[0].together - 0.5) << "pattern " << run;
	}
	EXPECT_GT(over, 3);
}

// The vectorscope filmed at 60 frames a second, in the middle of a screen it fills, with loud sound
// switched on and off so many times a second (tones, or noise that fills the glass): the calm one stays within the
// limit for flashing at every rate. (Until 2026-12-26 it was tried at ten a second only, and went over it at 3.4 to 5.)
// The fast one does not, which is why it stands behind a warning.
TEST(App, TheCalmVectorscopeStaysWithinTheLimitForFlashing) {
	const auto film = [](bool calm, double hz, bool tones) {
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		sound.look(true);
		Vectorscope scope;
		scope.setProperty("calm", calm);
		scope.setSize(QSizeF(502, 502));
		scope.setSound(&sound);
		double heard = 0.5;
		arietta::AudioFormat format;
		format.rate = 48000;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		constexpr int frames = 5 * 48000;
		std::vector<float> pcm(2 * frames);
		uint32_t dice = 1;
		const auto noise = [&] { dice = dice * 1664525u + 1013904223u; return (tones ? 0.2 : 0.7) * ((double)dice / 2147483648.0 - 1); };
		const double much = tones ? 1 : 0;
		for (int i = 0; i < frames; ++i) {
			const double t = i / 48000., on = std::fmod(t * hz, 1) < 0.5 ? 1 : 0;
			pcm[2 * (size_t)i] = (float)(on * (much * (0.45 * std::sin(2 * M_PI * 110 * t) + 0.25 * std::sin(2 * M_PI * 331 * t)) + noise()));
			pcm[2 * (size_t)i + 1] = (float)(on * (much * (0.45 * std::sin(2 * M_PI * 110 * t + 0.9) + 0.25 * std::sin(2 * M_PI * 497 * t)) + noise()));
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		QImage image(1024, 576, QImage::Format_RGB32);
		FlashCheck check(image.width(), image.height(), 60);
		for (int i = 0; i < 180; ++i) {
			heard += 1. / 60;
			sound.step(1. / 60);
			image.fill(QColor(12, 28, 29));
			QPainter painter(&image);
			painter.translate(261, 37);
			scope.paint(&painter);
			painter.end();
			check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
		}
		tap->end(&sound);
		return check.result();
	};
	const auto words = [](const FlashCheck::Result& r) {
		return std::to_string(r.scattered) + " of a field, " + std::to_string(r.together) + " a second at once, red " + std::to_string(r.red_scattered) + ", " +
		       std::to_string(r.red_together) + ", brightest " + std::to_string(r.brightest);
	};
	for (const double hz : {3.4, 5.0, 10.0})
		for (const bool tones : {true, false}) {
			const auto calm = film(true, hz, tones);
			EXPECT_TRUE(calm.within()) << (tones ? "tones " : "noise ") << hz << " times a second: " << words(calm);
			EXPECT_GT(calm.brightest, 0.03) << "it is seen at all";
		}
	const auto fast = film(false, 10, true);
	EXPECT_FALSE(fast.within()) << words(fast);
	RecordProperty("fast", words(fast));
}

// The pictures of the two channels, filmed the same way with the hardest sound there is for them: noise
// of all pitches, different in the two channels, switched on and off so many times a second.
TEST(App, TheStereoPicturesStayWithinTheLimitForFlashing) {
	for (const int picture : {StereoArt::Soundstage, StereoArt::Resonance, StereoArt::Constellation, StereoArt::Vinyl})
	for (const double hz : {3.4, 5.0, 10.0}) {
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		sound.look(true);
		StereoArt art;
		art.setPicture(picture);
		art.setSize(QSizeF(1024, 576));
		art.setSound(&sound);
		double heard = 0.5;
		arietta::AudioFormat format;
		format.rate = 48000;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		constexpr int frames = 5 * 48000;
		std::vector<float> pcm(2 * frames);
		uint32_t dice = 1;
		const auto noise = [&] { dice = dice * 1664525u + 1013904223u; return (float)(0.6 * ((double)dice / 2147483648.0 - 1)); };
		for (int i = 0; i < frames; ++i) {
			const float on = std::fmod(i * hz / 48000, 1) < 0.5 ? 1 : 0;
			pcm[2 * (size_t)i] = on * noise();
			pcm[2 * (size_t)i + 1] = on * noise();
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		QImage image(1024, 576, QImage::Format_RGB32);
		FlashCheck check(image.width(), image.height(), 60);
		for (int i = 0; i < 180; ++i) {
			heard += 1. / 60;
			sound.step(1. / 60);
			image.fill(QColor(19, 19, 22));
			QPainter painter(&image);
			art.paint(&painter);
			painter.end();
			check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
		}
		tap->end(&sound);
		const auto r = check.result();
		const std::string words = std::to_string(r.scattered) + " of a field, " + std::to_string(r.together) + " a second at once, red " + std::to_string(r.red_scattered) + ", " + std::to_string(r.red_together) + ", brightest " + std::to_string(r.brightest);
		EXPECT_TRUE(r.within()) << "picture " << picture << ", " << hz << " times a second: " << words;
		EXPECT_GT(r.brightest, 0.005) << "picture " << picture << " is seen at all";
	}
}

// Neon Boulevard: each side's houses go by their own channel. And what else the places of city_scene.h are lit by.
TEST(App, TheBoulevardFollowsTheSound) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	sound.look(true);
	CityLight l;
	double heard = 0.5;
	arietta::AudioFormat format;
	format.rate = 48000;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	constexpr int frames = 5 * 48000;
	std::vector<float> pcm(2 * frames);
	for (int i = 0; i < frames; ++i) {
		// A drum of 60 Hz twice a second on the left, a steady high tone on the right.
		const double t = i / 48000., since = std::fmod(t, 0.5);
		pcm[2 * (size_t)i] = (float)(0.8 * std::exp(-since * 14) * std::sin(2 * M_PI * 60 * since));
		pcm[2 * (size_t)i + 1] = (float)(0.4 * std::sin(2 * M_PI * 6000 * t));
	}
	tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	const auto most = [](const std::array<float, 60>& side, int from, int to) { return *std::max_element(side.begin() + from, side.begin() + to); };
	float low[2] = {}, high[2] = {};
	int sent = 0;
	std::vector<std::array<float, 3>> hits;         // the bass as it hits now, the treble, the middle
	std::vector<std::array<float, 4>> harbour;      // the bass now, a tenth and a half second ago, and the right side's
	for (int i = 0; i < 240; ++i) {
		heard += 1. / 60;
		sound.step(1. / 60);
		l.follow(sound);
		harbour.push_back({l.trail[0][0], l.trail[0][10], l.trail[0][50], l.trail[1][0]});
		low[0] = std::max(low[0], most(l.left, 0, 20)), low[1] = std::max(low[1], most(l.right, 0, 20));
		high[0] = std::max(high[0], most(l.left, 40, 60)), high[1] = std::max(high[1], most(l.right, 40, 60));
		hits.push_back({l.quick[0], l.quick[2], l.quick[1]});
		const size_t n = hits.size();
		if (n > 1 && hits[n - 2][0] < 0.5f && hits[n - 1][0] >= 0.5f) ++sent;
	}
	EXPECT_GT(low[0], 0.4);
	EXPECT_LT(low[1], 0.15);
	EXPECT_LT(high[0], 0.25);
	EXPECT_GT(high[1], 0.4);
	EXPECT_NEAR(sent, 8, 1) << "each hit of the bass once, twice a second for four seconds";
	// Quick to come and quick to go.
	float darkest = 1, brightest = 0;
	for (size_t i = 120; i < hits.size(); ++i) {
		darkest = std::min(darkest, hits[i][0]), brightest = std::max(brightest, hits[i][0]);
		EXPECT_LT(hits[i][1], 0.3) << "a held note is no hit";
	}
	EXPECT_GT(brightest, 0.85);
	EXPECT_LT(darkest, 0.1);
	// Soundstage: the drum on the left, the tone on the right.
	const auto band = [&](double hz) { return l.stage[size_t(std::log(hz / 20) / std::log(sound.top() / 20) * SoundPictures::kBands)]; };
	EXPECT_LT(band(60)[0], -0.9);
	EXPECT_GT(band(6000)[0], 0.9);
	EXPECT_GT(band(6000)[1], 0.05);
	EXPECT_LT(band(1000)[1], 0.01) << "nothing is heard there";
	tap->end(&sound);
	// The bass runs along the harbour's rails: what was here is further on a moment later, on its own side only.
	float least = 1, highest = 0;
	for (size_t i = 120; i < harbour.size(); ++i) {
		EXPECT_NEAR(harbour[i][1], harbour[i - 12][0], 0.05) << i;
		EXPECT_NEAR(harbour[i][2], harbour[i - 60][0], 0.05) << i;
		EXPECT_LT(harbour[i][3], 0.05) << "no bass on the right";
		least = std::min(least, harbour[i][0]), highest = std::max(highest, harbour[i][0]);
	}
	EXPECT_GT(highest, 0.8) << "each hit stands out";
	EXPECT_LT(least, 0.2) << "and it is dark between two";
}

// The last windows of the boulevard: a faint note keeps one, on its own side and at once; a hiss and silence keep none.
TEST(App, TheLastWindowOfTheBoulevardStaysForAFaintNote) {
	const auto stays = [](const std::function<float(double, int)>& sample) {
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		sound.look(true);
		CityLight l;
		double heard = 0.5;
		arietta::AudioFormat format;
		format.rate = 48000;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		constexpr int frames = 4 * 48000;
		std::vector<float> pcm(2 * frames);
		for (int i = 0; i < frames; ++i)
			for (int side = 0; side < 2; ++side) pcm[2 * (size_t)i + (size_t)side] = sample(i / 48000., side);
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		struct { float most[2] = {0, 0}, loudest = 0; int windows = 0; double at = 0; } r;
		for (int i = 0; i < 180; ++i) {
			heard += 1. / 60;
			sound.step(1. / 60);
			l.follow(sound);
			int n = 0;
			for (int side = 0; side < 2; ++side)
				for (const float v : l.last[side]) r.most[side] = std::max(r.most[side], v), n += v > 0.3f;
			r.windows = std::max(r.windows, n);
			if (r.at == 0 && n) r.at = heard;
			for (const float v : l.left) r.loudest = std::max(r.loudest, v);
		}
		tap->end(&sound);
		return r;
	};
	// A string of 262 Hz, 50 dB down, plucked at a second and a half on the left.
	const auto note = stays([](double t, int side) { return side || t < 1.5 ? 0.f : (float)(0.003 * std::exp(-(t - 1.5)) * std::sin(2 * M_PI * 262 * t)); });
	EXPECT_GT(note.most[0], 0.6) << "it is " << note.loudest << " high";
	EXPECT_EQ(note.most[1], 0) << "nothing on the other side";
	EXPECT_LE(note.windows, 2);
	EXPECT_LT(note.at, 1.65) << "as soon as it is heard";
	std::mt19937 rng(3);
	std::normal_distribution<float> normal(0, 0.0005f);
	const auto hiss = stays([&](double, int) { return normal(rng); });
	EXPECT_LE(hiss.windows, 3) << "a hiss lights no street";
	const auto silence = stays([](double, int) { return 0.f; });
	EXPECT_EQ(silence.most[0] + silence.most[1], 0);
}

// The offices of the boulevard's two towers: a chord has its own, on its own side, and three floors up an octave higher; drums and a
// hiss have none.
TEST(App, TheTowersOfTheBoulevardShowTheNotes) {
	const auto heard_at = [](double when, const std::function<float(double, int)>& sample) {
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		sound.look(true);
		CityLight l;
		double heard = 0.5;
		arietta::AudioFormat format;
		format.rate = 48000;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		constexpr int frames = 3 * 48000;
		std::vector<float> pcm(2 * frames);
		for (int i = 0; i < frames; ++i)
			for (int side = 0; side < 2; ++side) pcm[2 * (size_t)i + (size_t)side] = sample(i / 48000., side);
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		while (heard < when) {
			heard += 1. / 60;
			sound.step(1. / 60);
			l.follow(sound);
		}
		tap->end(&sound);
		std::array<std::vector<int>, 2> on;
		for (int side = 0; side < 2; ++side)
			for (int i = 0; i < CityLight::kKeys; ++i)
				if (l.keys[side][size_t(i)] > 0.4f) on[size_t(side)].push_back(i);
		return on;
	};
	// Strings of six harmonics.
	const auto chord = [](std::vector<int> notes, int only) {
		return [=](double t, int side) {
			double v = 0;
			if (only < 0 || side == only)
				for (const int note : notes)
					for (int k = 1; k <= 6; ++k) v += 0.1 * std::pow(0.5, k - 1) * std::sin(2 * M_PI * 440 * std::pow(2, (note - 69) / 12.) * k * t + note + k);
			return float(v);
		};
	};
	using Keys = std::vector<int>;
	const auto low = heard_at(1.5, chord({48, 52, 55}, 0));
	EXPECT_EQ(low[0], (Keys{0, 4, 7}));
	EXPECT_EQ(low[1], Keys{}) << "nothing on the other side";
	EXPECT_EQ(heard_at(1.5, chord({60, 64, 67}, 1))[1], (Keys{12, 16, 19})) << "the same shape three floors up";
	EXPECT_EQ(heard_at(1.5, chord({60, 63, 67}, 0))[0], (Keys{12, 15, 19})) << "one of them is another";
	EXPECT_EQ(heard_at(1.5, chord({40}, 0))[0], (Keys{4})) << "a deep one: by its name";
	EXPECT_EQ(heard_at(1.5, chord({76}, 0))[0], (Keys{16})) << "and a high one";
	const auto hidden = heard_at(1.5, chord({51}, -1));
	EXPECT_EQ(hidden[0], (Keys{3}));
	EXPECT_EQ(hidden[1], (Keys{15})) << "the house before that tower hides its own";
	EXPECT_EQ(heard_at(2.5, [&](double t, int side) { return t < 1.5 ? chord({60}, 0)(t, side) : 0.f; })[0], Keys{}) << "dark again when it is over";
	std::mt19937 rng(5);
	std::normal_distribution<float> normal(0, 0.1f);
	for (const double when : {0.9, 1.2, 1.5, 1.8, 2.1}) {
		const auto hiss = heard_at(when, [&](double, int) { return normal(rng); });
		EXPECT_LE(hiss[0].size() + hiss[1].size(), 3u) << "a hiss is no chord";
		const auto drum = heard_at(when, [&](double t, int) { return float(0.8 * std::exp(-std::fmod(t, 0.5) * 14) * std::sin(2 * M_PI * 50 * std::fmod(t, 0.5))); });
		EXPECT_EQ(drum[0].size() + drum[1].size(), 0u) << "nor is a kick, at " << when;
	}
}

// The standard's own reference: a tone of 997 Hz at -20 dBFS in both channels is -20 LUFS.
TEST(App, TheLevelsSayHowLoudTheLastSecondsWere) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	sound.look(true);
	double heard = 0.5;
	arietta::AudioFormat format;
	format.rate = 48000;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	constexpr int frames = 12 * 48000;
	std::vector<float> pcm(2 * frames);
	for (int i = 0; i < frames; ++i) pcm[2 * (size_t)i] = pcm[2 * (size_t)i + 1] = (float)((i < 6 * 48000 ? 0.1 : 0.01) * std::sin(2 * M_PI * 997 * i / 48000));
	tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	const auto to = [&](double second) { while (heard < second) heard += 1. / 60, sound.step(1. / 60); };
	to(5.5);
	EXPECT_NEAR(sound.lufs(), -20, 0.1);
	to(10);
	EXPECT_NEAR(sound.lufs(), -40, 0.1) << "the loud part is more than three seconds ago";
	tap->end(&sound);
}

// The meters read what the engine's own meter reads of the same sound, whatever its rate and however high it lies: brought to one rate
// between its samples, music was shown 0.6 dB too quiet and cymbals 2 dB.
TEST(App, TheMetersReadTheSamplesAsTheyAre) {
	struct Case {
		uint32_t rate;
		double from, to;           // sines from here to there
		bool dsd = false;
	};
	for (const Case& c : {Case{44100, 25, 19000}, Case{44100, 4000, 16000}, Case{48000, 4000, 16000}, Case{88200, 25, 19000}, Case{96000, 4000, 16000}, Case{192000, 25, 19000}, Case{2822400, 25, 19000, true}}) {
		SCOPED_TRACE(std::to_string(c.rate) + " Hz, sines from " + std::to_string(c.from));
		const uint32_t rate = c.dsd ? 176400 : c.rate;
		const size_t n = 5 * (size_t)rate;
		std::vector<double> in(2 * n);
		constexpr int sines = 60;
		for (int k = 0; k < sines; ++k) {
			const double w = 2 * M_PI * c.from * std::pow(c.to / c.from, k / (sines - 1.)) / rate;
			for (size_t i = 0; i < n; ++i) in[2 * i] += 0.25 / std::sqrt(sines) * std::sin(w * (double)i + k * k);
		}
		double peak = 0;
		for (size_t i = 0; i < n; ++i) in[2 * i + 1] = in[2 * i], peak = std::max(peak, i > n / 2 && i < n * 9 / 10 ? std::abs(in[2 * i]) : 0);
		const std::vector<float> pcm(in.begin(), in.end());
		arietta::LoudnessMeter meter(rate, std::vector<arietta::Channel>{arietta::Channel::FL, arietta::Channel::FR});
		meter.add(pcm.data(), n);
		arietta::AudioFormat format;
		format.rate = c.rate;
		format.channels = 2;
		std::vector<uint8_t> bytes;
		if (c.dsd) {
			format.kind = arietta::SampleKind::DSD;
			format.bits = 1;
			arietta::PcmToDsd make(2, rate, c.rate);
			make.process(in.data(), n, bytes);
			make.finish(bytes);
		} else {
			format.bits = 32;
			format.pcm = arietta::PcmFormat::F32;
			bytes.assign(reinterpret_cast<const uint8_t*>(pcm.data()), reinterpret_cast<const uint8_t*>(pcm.data() + pcm.size()));
		}
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		sound.look(true);
		double heard = 0.5123;                    // (between two samples)
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		tap->put(&sound, bytes.data(), bytes.size(), 0);
		double most = -120;
		while (heard < 4.4) {
			heard += 1. / 60, sound.step(1. / 60);
			if (heard > 2.6) most = std::max(most, (double)sound.meters()[0]);
		}
		EXPECT_NEAR(sound.lufs(), meter.integrated(), 0.1);
		EXPECT_NEAR(most, 20 * std::log10(peak), 0.15);
		tap->end(&sound);
	}
}

TEST(App, StereoScopeAndVectorscopeKeepPolarityAndBalance) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	sound.look(true);
	Vectorscope scope;
	scope.setSize(QSizeF(640, 640));
	scope.setSound(&sound);
	QImage image(640, 640, QImage::Format_ARGB32_Premultiplied);
	const auto paint = [&] {
		image.fill(Qt::transparent);
		QPainter painter(&image);
		scope.paint(&painter);
	};
	arietta::AudioFormat format;
	format.rate = 48000;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [] { return 0.5; });
	sound.setClock([] { return 0.5; });
	std::vector<float> pcm(48000);
	const auto draw = [&](float left, float right) {
		tap->cut(&sound);
		for (int i = 0; i < 24000; ++i) {
			const auto v = float(std::sin(2 * M_PI * 1000 * i / 48000));
			pcm[2 * i] = v * left;
			pcm[2 * i + 1] = v * right;
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		sound.step(1.0 / 60);
		paint();
	};
	draw(0.5f, 0.5f);
	EXPECT_GT(qAlpha(image.pixel(320, 220)), 0);
	EXPECT_EQ(qAlpha(image.pixel(220, 320)), 0);
	draw(0.5f, -0.5f);
	EXPECT_EQ(qAlpha(image.pixel(320, 220)), 0) << "seek clears the old vertical line";
	EXPECT_GT(qAlpha(image.pixel(220, 320)), 0);
	ASSERT_EQ(sound.leftLines().size(), 1);
	ASSERT_EQ(sound.rightLines().size(), 1);
	const auto left = sound.leftLines().first().value<QList<QPointF>>();
	const auto right = sound.rightLines().first().value<QList<QPointF>>();
	ASSERT_EQ(left.size(), right.size());
	ASSERT_FALSE(left.empty());
	double excursion = 0;
	for (qsizetype i = 0; i < left.size(); ++i) {
		EXPECT_NEAR(left[i].y() + right[i].y(), 500, 0.001);
		excursion = std::max(excursion, std::abs(left[i].y() - 250));
	}
	EXPECT_GT(excursion, 100);
	draw(0.f, 0.5f);
	EXPECT_GT(qAlpha(image.pixel(420, 220)), 0);
	EXPECT_EQ(qAlpha(image.pixel(220, 220)), 0);
	EXPECT_EQ(sound.lights()[1], 0);
	EXPECT_GT(sound.lights()[4], 0);
	draw(0.5f, 0.25f);
	for (const auto& p : sound.vectors(0.01)) EXPECT_NEAR(p.y(), 3 * p.x(), 0.00001);
	tap->pause(&sound, true);
	const auto frozen = image;
	sound.step(0.1);
	paint();
	EXPECT_TRUE(image == frozen);
	tap->end(&sound);
	sound.step(0.1);
	paint();
	EXPECT_EQ(qAlpha(image.pixel(320, 320)), 0);
	EXPECT_TRUE(sound.vectors(0.01).isEmpty());
}

TEST(App, BassPulsesFollowHeardSamplesBetweenPictures) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	tap->want(true);
	constexpr int rate = 48000;
	arietta::AudioFormat format;
	format.rate = rate;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	double heard = 0;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	const auto feed = [&](int hz, double bed) {
		tap->cut(&sound);
		std::vector<float> pcm(4 * rate);
		for (int i = 0; i < 2 * rate; ++i) {
			double sample = bed * std::sin(2 * M_PI * 82 * i / rate);
			// Eight alternating strong and soft hits, 125 ms apart, opposite polarity.
			const int j = i - rate / 2;
			if (j >= 0 && j < rate) {
				const double t = (j % (rate / 8)) / double(rate);
				const double gain = (j / (rate / 8)) % 2 ? 0.32 : 0.65;
				if (t < 0.09) sample += gain * std::sin(2 * M_PI * hz * t) * std::exp(-t / 0.027) * (1 - t / 0.09);
			}
			pcm[2 * i] = float(sample);
			pcm[2 * i + 1] = -float(sample);
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	};
	const auto frame = [&](int ms) {
		heard = ms / 1000.;
		sound.step(1. / 60);   // The timer is deliberately independent of the output clock.
		return sound.beat();
	};
	StereoArt art;
	art.setPicture(StereoArt::Vinyl);
	art.setSize(QSizeF(540, 540));
	art.setSound(&sound);
	const auto nearLabel = [&] {
		QImage image(540, 540, QImage::Format_RGB32);
		QPainter painter(&image);
		art.paint(&painter);
		painter.end();
		return image.copy(264, 154, 12, 24);   // above the label, clear of the two reflections
	};
	feed(78, 0.13);
	EXPECT_EQ(frame(250), 0);
	const auto still = nearLabel();
	for (int hit = 500; hit < 1500; hit += 125) {
		EXPECT_LT(frame(hit), 0.4) << hit;
		EXPECT_GT(frame(hit + 16), 0.8) << hit;
		EXPECT_TRUE(nearLabel() == still) << "no white ring on the kick at " << hit;
	}
	tap->pause(&sound, true);
	const auto frozen = sound.beat();
	EXPECT_EQ(frame(1550), frozen);
	tap->pause(&sound, false);
	feed(4000, 0);
	for (int t = 250; t < 1500; t += 32) EXPECT_EQ(frame(t), 0) << "treble at " << t;
	feed(36, 0);
	int strikes = 0;
	double last = 0;
	for (int t = 250; t < 1500; t += 32) {
		const double now = frame(t);
		if (now > last) ++strikes;
		last = now;
	}
	EXPECT_EQ(strikes, 8);
	tap->end(&sound);
	EXPECT_EQ(frame(1600), 0);
}

// The pictures of stereo_art.h, on tones made for them: where a band stands, how a string rings
// and dies away.
TEST(App, TheStereoPicturesFollowTheChannels) {
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	sound.look(true);
	constexpr int rate = 48000, frames = 8 * rate;
	double heard = 0.5;
	arietta::AudioFormat format;
	format.rate = rate;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return heard; });
	std::vector<float> pcm(2 * frames);
	const auto tone = [](double hz, float level) {
		return [=](int i) { return level * float(std::sin(2 * M_PI * hz * i / rate)); };
	};
	const auto feed = [&](auto left, auto right) {
		tap->cut(&sound);
		heard = 0.5;
		for (int i = 0; i < frames; ++i) {
			pcm[2 * size_t(i)] = left(i);
			pcm[2 * size_t(i) + 1] = right(i);
		}
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	};
	const auto run = [&](double seconds) {
		for (double t = 0; t < seconds - 1e-9; t += 1. / 60) {
			heard += 1. / 60;
			sound.step(1. / 60);
		}
	};
	StereoArt art;
	art.setSize(QSizeF(960, 540));
	art.setSound(&sound);
	const auto picture = [&] {
		QImage image(art.size().toSize(), QImage::Format_RGB32);
		image.fill(Qt::white);
		QPainter painter(&image);
		art.paint(&painter);
		painter.end();
		return image;
	};
	const auto light = [](QRgb p) { return qRed(p) + qGreen(p) + qBlue(p); };
	// Where the most light is in a band of rows, across; -1 where there is none.
	const auto brightest = [&](const QImage& image, double from, double to) {
		int best = 0, at = -1;
		for (int y = int(from * image.height()); y < int(to * image.height()); ++y)
			for (int x = 0; x < image.width(); ++x)
				if (const int v = light(image.pixel(x, y)); v > best + 60 || (at < 0 && v > 120)) { best = v; at = x; }
		return at;
	};

	// Soundstage: a low tone on the left, a high one on the right, and then the other way round.
	// 200 Hz lies a third of the way up, 5 kHz four fifths.
	art.setPicture(StereoArt::Soundstage);
	feed(tone(200, 0.5f), tone(5000, 0.5f));
	run(0.5);
	auto image = picture();
	EXPECT_LT(brightest(image, 0.6, 0.7), 960 / 2 - 200) << "the bass to the left";
	EXPECT_GT(brightest(image, 0.18, 0.28), 960 / 2 + 200) << "the treble to the right";
	feed(tone(5000, 0.5f), tone(200, 0.5f));
	run(0.5);
	image = picture();
	EXPECT_GT(brightest(image, 0.6, 0.7), 960 / 2 + 200);
	EXPECT_LT(brightest(image, 0.18, 0.28), 960 / 2 - 200);
	feed(tone(1000, 0.4f), tone(1000, 0.4f));
	run(0.5);
	image = picture();
	EXPECT_NEAR(brightest(image, 0.0, 1.0), 960 / 2, 12) << "the same in both is in the middle";
	tap->pause(&sound, true);
	run(0.2);
	EXPECT_TRUE(picture() == image) << "a pause holds it";
	tap->pause(&sound, false);

	// Resonance: an attack sets its string ringing, the note holds it lower, silence lets it go,
	// and the strings far from it stay still.
	art.setPicture(StereoArt::Resonance);
	const int string = int(std::log(440 / 20.) / std::log(1000.) * StereoArt::kStrings);
	const auto note = [&](int i) { return i < 4 * rate ? tone(440, 0.5f)(i) : 0.f; };
	feed(note, note);
	run(0.25);
	const float struck = art.strings()[size_t(string)];
	EXPECT_GT(struck, 0.5f);
	{
		// Its blur is a wide run of light in its own strip; a string at rest is a thin line in the middle of its own.
		const QImage strings = picture();
		const double strip = double(strings.width()) / StereoArt::kStrings;
		const auto lit = [&](int s) {
			int n = 0;
			for (int x = int(std::ceil(s * strip)); x < int((s + 1) * strip); ++x) n += light(strings.pixel(x, strings.height() * 6 / 10)) > light(strings.pixel(0, 0)) + 12;
			return n;
		};
		EXPECT_GE(lit(string), int(strip * 0.45)) << strip;
		EXPECT_GE(lit(string + 12), 1);
		EXPECT_LE(lit(string + 12), 3);
	}
	EXPECT_LT(art.strings()[size_t(string + 12)], 0.05f);
	EXPECT_LT(art.strings()[size_t(string - 12)], 0.05f);
	run(2);
	const float held = art.strings()[size_t(string)];
	EXPECT_LT(held, struck * 0.9f);
	EXPECT_GT(held, 0.1f) << "a held note keeps it ringing";
	run(0.5);
	const float steady = art.strings()[size_t(string)];
	EXPECT_NEAR(steady, held, 0.02f) << "a steady tone leaves a still picture";
	run(3.4);
	EXPECT_LT(art.strings()[size_t(string)], 0.05f) << "silence lets it go";

	// Constellation: a chord of C, E and G lights those three notes and no other; two bass
	// notes a tone apart are told apart.
	art.setPicture(StereoArt::Constellation);
	const auto hz = [](int midi) { return 440 * std::pow(2.0, (midi - 69) / 12.0); };
	const auto chord = [&](std::initializer_list<int> midis) {
		std::vector<int> list(midis);
		return [=](int i) {
			float v = 0;
			for (int m : list) v += 0.2f * float(std::sin(2 * M_PI * hz(m) * i / rate));
			return v;
		};
	};
	feed(chord({60, 64, 67}), chord({60, 64, 67}));
	run(0.6);
	const auto heldNote = [&](int midi) { return art.held()[size_t(midi - SoundPictures::kLowNote)]; };
	for (int m : {60, 64, 67}) EXPECT_GT(heldNote(m), 0.6f) << m;
	for (int m : {59, 61, 62, 63, 65, 66, 68, 72}) EXPECT_LT(heldNote(m), 0.05f) << m;
	EXPECT_EQ(art.chordRoot(), 0);
	EXPECT_EQ(art.chordKind(), StereoArt::Major);
	const auto major = picture();
	feed(chord({57, 60, 64}), chord({57, 60, 64}));
	run(1.2);
	EXPECT_EQ(art.chordRoot(), 9);
	EXPECT_EQ(art.chordKind(), StereoArt::Minor);
	feed(chord({57, 60, 64, 67}), chord({57, 60, 64, 67}));   // also a C sixth: the lowest note says which
	run(1.2);
	EXPECT_EQ(art.chordRoot(), 9);
	EXPECT_EQ(art.chordKind(), StereoArt::MinorSeventh);
	feed(chord({60, 62, 64, 67}), chord({60, 62, 64, 67}));   // no chord it knows: no name, never a guess
	run(1.8);
	EXPECT_EQ(art.chordRoot(), -1);
	feed(chord({45, 47}), chord({45, 47}));   // A2 and B2, 110 and 123 Hz
	run(0.6);
	EXPECT_GT(heldNote(45), 0.6f);
	EXPECT_GT(heldNote(47), 0.6f);
	EXPECT_LT(heldNote(46), 0.05f);
	EXPECT_TRUE(picture() != major) << "the chart follows the notes";

	// Vinyl: the record stays fixed. Each channel lights its own side.
	art.setPicture(StereoArt::Vinyl);
	art.setSize(QSizeF(540, 540));
	feed(tone(750, 0.5f), tone(750, 0));
	run(0.6);
	const auto leftOnly = picture();
	run(0.5);
	image = picture();
	// (A held tone's light still settles by a hair, so not to the last bit.)
	const auto apart = [&](const QImage& a, const QImage& b) {
		int most = 0, moved = 0;
		for (int y = 0; y < a.height(); ++y)
			for (int x = 0; x < a.width(); ++x) {
				const int off = std::abs(light(a.pixel(x, y)) - light(b.pixel(x, y)));
				most = std::max(most, off);
				moved += off > 6;
			}
		std::printf("Vinyl on a held tone: %d of %d at the most, %d pixels by more than 6\n", most, 3 * 255, moved);
		return moved;
	};
	EXPECT_LT(apart(image, leftOnly), 40) << "no rotation on a sustained tone";
	tap->pause(&sound, true);
	run(0.3);
	EXPECT_TRUE(picture() == image);
	tap->pause(&sound, false);
	feed(tone(750, 0), tone(750, 0.5f));
	run(0.6);
	const auto rightOnly = picture();
	const QRect label(196, 196, 148, 148);
	EXPECT_TRUE(leftOnly.copy(label) == rightOnly.copy(label));
	const auto energy = [&](const QImage& frame, int x) {
		int total = 0;
		for (int y = 110; y < 430; ++y)
			for (int i = x; i < x + 155; ++i) total += light(frame.pixel(i, y));
		return total;
	};
	EXPECT_GT(energy(leftOnly, 15), energy(rightOnly, 15));
	EXPECT_GT(energy(rightOnly, 370), energy(leftOnly, 370));
	feed(tone(750, 0.5f), tone(750, 0));
	run(0.6);
	EXPECT_LT(apart(picture(), leftOnly), 40) << "seek resets the envelopes";
	EXPECT_GT(apart(rightOnly, leftOnly), 2000);

	SoundArt night;
	night.setSize(QSizeF(640, 360));
	{
		const auto render = [&] {
			night.capture(&sound, SoundArt::NeonHarbour);
			QImage result(640, 360, QImage::Format_RGB32);
			QPainter painter(&result);
			night.paint(&painter);
			painter.end();
			return result;
		};
		const auto first = render();
		tap->pause(&sound, true);
		run(0.25);
		EXPECT_TRUE(render() == first);
		tap->pause(&sound, false);
		run(0.1);
		EXPECT_TRUE(render() != first);
		feed(tone(750, 0.5f), tone(750, 0));
		run(0.6);
		EXPECT_TRUE(render() == first) << "same passage after seek";
		feed(tone(750, 0), tone(750, 0.5f));
		run(0.6);
		EXPECT_TRUE(render() != first) << "light follows the stereo channels";
		feed(tone(750, 0.5f), tone(750, 0));
		run(0.6);
	}

	tap->end(&sound);
	sound.step(1. / 60);
	image = picture();
	EXPECT_EQ(brightest(image, 0, 1), -1) << "nothing heard, nothing shown";
}

// The left channel in the upper half, the right one in the lower, each with its bass at the foot.
TEST(App, SpectrogramFollowsAudioTimeAndClearsOnSeek) {
	SpectralHistory history;
	history.setSize(QSizeF(480, 4));
	QImage result(480, 4, QImage::Format_RGB32);
	const auto draw = [&] {
		QPainter painter(&result);
		history.paint(&painter);
	};
	history.append(1, 0, {1, 0}, {0, 0}, 20000, 0);
	draw();
	const auto bright = result.pixel(479, 1), dark = result.pixel(479, 0);
	EXPECT_GT(qRed(bright), qRed(dark));
	EXPECT_EQ(result.pixel(479, 2), dark);
	EXPECT_EQ(result.pixel(479, 3), dark) << "only on the left";
	history.append(1, 0, {0, 1}, {0, 0}, 20000, 0);   // same instant
	history.append(1, 1, {0, 1}, {1, 0}, 20000, 1);
	draw();
	EXPECT_EQ(result.pixel(419, 1), bright);
	EXPECT_EQ(result.pixel(479, 0), bright);
	EXPECT_EQ(result.pixel(479, 1), dark);
	EXPECT_EQ(result.pixel(479, 2), dark);
	EXPECT_EQ(result.pixel(479, 3), bright);
	history.append(1, 8, {0, 0}, {0, 0}, 20000, 8);  // the first column has just gone
	draw();
	EXPECT_EQ(result.pixel(0, 1), dark);
	EXPECT_EQ(result.pixel(0, 0), bright);
	EXPECT_EQ(result.pixel(0, 3), bright);
	history.append(2, 0, {1, 0}, {0, 0}, 20000, 9);
	draw();
	EXPECT_EQ(result.pixel(0, 0), dark);
	EXPECT_EQ(result.pixel(479, 1), bright);
	history.append(2, 1, {0, 0}, {0, 0}, 40000, 10);   // another scale: what was drawn by the other one goes
	draw();
	EXPECT_EQ(result.pixel(419, 1), dark);
}

// The pictures of the frequencies go to half the rate of the file, 22.05 kHz at least and 40 at most, whatever the rate is at which
// it reaches the output, and what is up there is at its place, as loud as it is.
TEST(App, TheFrequenciesReachAsHighAsTheFileDoes) {
	using arietta::AudioFormat;
	struct Case {
		uint32_t file, sent;
		double top, hz;
		bool dsd = false;
	};
	for (const Case& c : {Case{44100, 44100, 22050, 21000}, Case{48000, 48000, 24000, 23000}, Case{96000, 96000, 40000, 30000}, Case{88200, 88200, 40000, 38000},
	                      Case{192000, 192000, 40000, 30000}, Case{44100, 176400, 22050, 21000}, Case{96000, 48000, 40000, 15000}, Case{22050, 22050, 22050, 9000},
	                      Case{2822400, 2822400, 40000, 30000, true}, Case{0, 96000, 40000, 30000}}) {
		SCOPED_TRACE("a file of " + std::to_string(c.file) + " Hz, sent at " + std::to_string(c.sent));
		auto tap = std::make_shared<arietta::Tap>();
		SoundPictures sound(tap);
		tap->want(true);
		double heard = 1;
		AudioFormat format;
		format.rate = c.sent;
		format.channels = 2;
		std::vector<uint8_t> bytes;
		if (c.dsd) {
			format.kind = arietta::SampleKind::DSD;
			format.bits = 1;
			arietta::PcmToDsd make(2, 192000, c.sent);
			std::vector<double> in(2 * 2 * 192000);
			for (size_t i = 0; i < in.size() / 2; ++i) in[2 * i] = 0.25 * std::sin(2 * M_PI * c.hz * (double)i / 192000);
			make.process(in.data(), in.size() / 2, bytes);
			make.finish(bytes);
		} else {
			format.bits = 32;
			format.pcm = arietta::PcmFormat::F32;
			std::vector<float> pcm(2 * 2 * c.sent);
			for (size_t i = 0; i < pcm.size() / 2; ++i) pcm[2 * i] = (float)(0.25 * std::sin(2 * M_PI * c.hz * (double)i / c.sent));
			bytes.assign(reinterpret_cast<const uint8_t*>(pcm.data()), reinterpret_cast<const uint8_t*>(pcm.data() + pcm.size()));
		}
		QSignalSpy scales(&sound, &SoundPictures::topChanged);
		sound.setFileRate(c.file);
		tap->begin(&sound, format, [&] { return heard; });
		sound.setClock([&] { return heard; });
		tap->put(&sound, bytes.data(), bytes.size(), 0);
		QList<qreal> left, right;
		double top = 0;
		QObject::connect(&sound, &SoundPictures::spectrumFrame, &sound, [&](quint64, double, const QList<qreal>& l, const QList<qreal>& r, double to, double) { left = l, right = r, top = to; });
		for (int i = 0; i < 40; ++i) heard += 1. / 60, sound.step(1. / 60);
		EXPECT_EQ(sound.top(), c.top);
		EXPECT_EQ(top, c.top);
		EXPECT_LE(scales.count(), 1);
		const auto place = [&](double hz) { return std::log(hz / 20) / std::log(c.top / 20); };
		ASSERT_EQ(left.size(), SoundPictures::kBands);
		const auto best = std::max_element(left.begin(), left.end()) - left.begin();
		EXPECT_NEAR((double)best, place(c.hz) * SoundPictures::kBands - 0.5, 1.01);
		// A quarter of full scale, and 3 dB more an octave above 1 kHz.
		EXPECT_NEAR(left[best] * 84 - 84, std::min(0.0, 20 * std::log10(0.25) + 3 * std::log2(c.hz / 1000)), 1.5);
		EXPECT_LT(*std::max_element(right.begin(), right.end()), c.dsd ? 0.45 : 0.1) << "nothing on the right";
		const QList<qreal> bars = sound.bars();
		EXPECT_NEAR((double)(std::max_element(bars.begin(), bars.end()) - bars.begin()), place(c.hz) * 48 - 0.5, 1.01);
		const QList<QPointF> curve = sound.curve();
		EXPECT_NEAR(std::min_element(curve.begin(), curve.end(), [](QPointF a, QPointF b) { return a.y() < b.y(); })->x(), place(c.hz) * SoundPictures::kWidth, 12);
		const auto& power = sound.highPower(0);
		EXPECT_EQ(std::max_element(power.begin(), power.end()) - power.begin(), best);
		tap->end(&sound);
		sound.step(1. / 60);
		EXPECT_EQ(sound.top(), c.top) << "what stands still keeps its scale";
	}
}

// The visuals see what is heard (sound_pictures.h, through the copy the player hands its output):
// a tone of 1 kHz at half of full scale is a level of -9 dB (RMS) on both meters and the highest
// point of the spectrum at 1 kHz; nothing is copied while no page looks.
TEST(App, TheVisualsSeeWhatIsHeard) {
	Shelf shelf("app-visuals");
	{
		const fs::path path = shelf.dir / "music" / "Tone Band - Tone Album (2020)" / "01 - Tone.wav";
		fs::create_directories(path.parent_path());
		Bytes pcm;
		for (int i = 0; i < 44100 * 6; ++i) {
			const auto v = (int16_t)std::lround(16384 * std::sin(2 * M_PI * 1000 * i / 44100.0));
			for (int c = 0; c < 2; ++c) {
				pcm.push_back((uint8_t)(v & 0xff));
				pcm.push_back((uint8_t)((v >> 8) & 0xff));
			}
		}
		const Bytes wav = test_files::wav(2, 44100, 16, pcm);
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	SoundPictures* sound = playback.sound();
	ASSERT_NE(sound, nullptr);
	EXPECT_TRUE(sound->silent());
	qint64 album = 0;
	for (int i = 0; i < library.albums()->rowCount(); ++i)
		if (library.albums()->value(i, "title").toString() == "Tone Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_GT(album, 0);
	sound->look(true);
	playback.playAlbum(album, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 1.5; }));
	ASSERT_TRUE(until([&] {
		const QList<qreal> m = sound->meters();
		return !sound->silent() && m.size() == 6 && std::abs(m[2] + 9.03) < 0.5 && std::abs(m[3] + 9.03) < 0.5;
	})) << "RMS " << (sound->meters().size() == 6 ? sound->meters()[2] : 0);
	const QList<QPointF> curve = sound->curve();
	ASSERT_FALSE(curve.isEmpty());
	const QPointF top = *std::min_element(curve.begin(), curve.end(), [](const QPointF& a, const QPointF& b) { return a.y() < b.y(); });
	EXPECT_EQ(sound->top(), 22050) << "half the rate of the file";
	const double at_1k = std::log(1000.0 / 20) / std::log(sound->top() / 20) * SoundPictures::kWidth;
	EXPECT_NEAR(top.x(), at_1k, 15) << "the spectrum's highest point at 1 kHz";
	playback.stop();
	sound->look(false);
	EXPECT_FALSE(playback.tap()->wanted());
}

// The computer stays awake while music is heard, and only then.
TEST(App, TheComputerStaysAwakeWhileMusicPlays) {
	struct Hold : AwakeHold {
		QStringList* said;
		explicit Hold(QStringList* s) : said(s) {}
		void hold(const QString& why) override { *said << "hold " + why; }
		void release() override { *said << "release"; }
	};
	Shelf shelf("app-awake");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	QStringList said;
	const QString on = "hold Music is playing";
	{
		StayAwake awake(&playback, std::make_unique<Hold>(&said));
		awake.setDelay(300);
		QTest::qWait(50);
		EXPECT_TRUE(said.isEmpty()) << "a player that is only open keeps nothing awake";
		playback.setRepeat(1);
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return said == QStringList{on}; }));
		// A pause and going on at once: no end of the music.
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.paused(); }));
		playback.togglePause();
		ASSERT_TRUE(until([&] { return !playback.paused(); }));
		QTest::qWait(450);
		EXPECT_EQ(said, QStringList{on});
		// A pause that lasts.
		playback.togglePause();
		ASSERT_TRUE(until([&] { return said.size() == 2; }));
		EXPECT_EQ(said.last(), "release");
		EXPECT_FALSE(awake.held());
		playback.togglePause();
		ASSERT_TRUE(until([&] { return said.size() == 3; }));
		// Not wanted: let go of at once; wanted again while it plays: held at once.
		playback.setSetting("stayAwake", false);
		EXPECT_EQ(said.size(), 4);
		EXPECT_EQ(said.last(), "release");
		playback.next();
		QTest::qWait(400);
		EXPECT_EQ(said.size(), 4);
		playback.setSetting("stayAwake", true);
		EXPECT_EQ(said.size(), 5);
		EXPECT_EQ(said.last(), on);
		playback.stop();
		ASSERT_TRUE(until([&] { return said.size() == 6; }));
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return said.size() == 7; }));
	}
	EXPECT_EQ(said.size(), 8) << "and it is let go of when Arietta goes";
	EXPECT_EQ(said.last(), "release");
#ifdef _WIN32
	// Windows' own way takes and gives back a request.
	auto windows = system_awake_hold();
	ASSERT_TRUE(windows);
	windows->hold("Music is playing");
	windows->release();
#endif
}

// The system's own media controls (system_media.h; Windows' overlay and media keys), through a
// panel of the test's own: what it is shown and when (not at every report of the place: the
// controls count on by themselves), and what is pressed on it, and a place asked for on its
// time line, carried out.
TEST(App, TheSystemsMediaControls) {
	struct Panel : SystemMediaPanel {
		std::vector<std::pair<SystemMediaState, int>>* seen = nullptr;
		void show(const SystemMediaState& now, int changed) override { seen->push_back({now, changed}); }
	};
	Shelf shelf("app-system-media");
	shelf.put("Media Band - Media Album (2021)/01 - One.wav", 10);
	shelf.put("Media Band - Media Album (2021)/02 - Two.wav", 10);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	SystemMedia media(&playback);
	std::vector<std::pair<SystemMediaState, int>> seen;
	auto panel = std::make_unique<Panel>();
	panel->seen = &seen;
	media.setPanel(std::move(panel));
	constexpr int all = SystemMediaPanel::Track | SystemMediaPanel::Status | SystemMediaPanel::Timeline;
	ASSERT_EQ(seen.size(), 1u);
	EXPECT_EQ(seen[0].second, all);
	EXPECT_EQ(seen[0].first.status, SystemMediaState::Stopped);
	EXPECT_EQ(seen[0].first.entry, 0);
	EXPECT_FALSE(seen[0].first.can_go);
	auto last = [&] { return seen.back().first; };

	qint64 album = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "Media Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_GT(album, 0);
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return last().status == SystemMediaState::Playing && last().title == "One" && playback.position() > 0.3; }));
	EXPECT_EQ(last().artist, "Media Band");
	EXPECT_EQ(last().album, "Media Album");
	EXPECT_NEAR(last().duration, 10.0, 0.05);
	EXPECT_TRUE(last().can_go);
	EXPECT_TRUE(last().can_seek);
	EXPECT_DOUBLE_EQ(last().rate, 1.0);
	// While it plays on, nothing more is said.
	const size_t playing = seen.size();
	QElapsedTimer clock;
	clock.start();
	while (clock.elapsed() < 1000) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
	EXPECT_EQ(seen.size(), playing);

	// A place asked for on the time line is a jump, and the time line is said anew.
	media.seekTo(7.0);
	ASSERT_TRUE(until([&] { return seen.size() > playing && (seen.back().second & SystemMediaPanel::Timeline) && last().position >= 6.9; }));
	EXPECT_LT(last().position, 7.5);
	EXPECT_EQ(seen.back().second & SystemMediaPanel::Track, 0);
	media.seekTo(-3.0);                                           // never before the beginning
	ASSERT_TRUE(until([&] { return last().position < 1.0; }));

	media.press(SystemMediaPanel::Pause);
	ASSERT_TRUE(until([&] { return last().status == SystemMediaState::Paused; }));
	EXPECT_TRUE(seen.back().second & SystemMediaPanel::Status);
	media.press(SystemMediaPanel::Pause);                         // paused already: stays so
	media.press(SystemMediaPanel::Play);
	ASSERT_TRUE(until([&] { return last().status == SystemMediaState::Playing; }));
	media.press(SystemMediaPanel::Next);
	ASSERT_TRUE(until([&] { return last().title == "Two"; }));
	EXPECT_TRUE(seen.back().second & SystemMediaPanel::Track);
	EXPECT_TRUE(seen.back().second & SystemMediaPanel::Timeline);
	media.press(SystemMediaPanel::Previous);
	ASSERT_TRUE(until([&] { return last().title == "One"; }));
	// Stopped, the queue waits: what "play" begins with is shown, as paused at its beginning,
	// so that the system hands the play key to Arietta and not to a player of its own.
	const qint64 heard = last().entry;
	media.press(SystemMediaPanel::Stop);
	ASSERT_TRUE(until([&] { return !playback.playing() && last().status == SystemMediaState::Paused; }));
	EXPECT_EQ(last().entry, heard);
	EXPECT_EQ(last().title, "One");
	EXPECT_EQ(last().artist, "Media Band");
	EXPECT_NEAR(last().duration, 10.0, 0.05);
	EXPECT_EQ(last().position, 0.0);
	EXPECT_FALSE(last().can_seek);
	EXPECT_TRUE(last().can_go);
	media.press(SystemMediaPanel::Play);
	ASSERT_TRUE(until([&] { return last().status == SystemMediaState::Playing; }));
	EXPECT_EQ(last().title, "One");
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	// A queue emptied: nothing to show, and the panel says it has nothing.
	playback.clearQueue();
	ASSERT_TRUE(until([&] { return last().status == SystemMediaState::Stopped && last().entry == 0 && !last().can_go; }));
	EXPECT_TRUE(last().title.isEmpty());
}

#ifdef _WIN32
// Windows' own panel (system_media_windows.cpp): had for a window of the system's, shown a track
// with its picture, paused and stopped, and let go of. Nothing presses its buttons here (only
// the system does); under Wine this is Wine's version of the controls.
TEST(App, WindowsMediaControlsAreHadForAWindow) {
	const wchar_t* kind = L"AriettaTestWindow";
	WNDCLASSW wc{};
	wc.lpfnWndProc = DefWindowProcW;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = kind;
	RegisterClassW(&wc);
	HWND window = CreateWindowExW(0, kind, L"Arietta test", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
	// Without a screen (the tests under Wine) only a window for messages can be made.
	if (!window) window = CreateWindowExW(0, kind, L"Arietta test", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
	if (!window) GTEST_SKIP() << "no window can be made here (error " << GetLastError() << ")";
	QObject asks;
	std::unique_ptr<SystemMediaPanel> panel = system_media_panel((quintptr)window, &asks);
	if (!panel) {
		DestroyWindow(window);
		GTEST_SKIP() << "this system has no media controls for a desktop program's window";
	}
	const fs::path dir = test_files::temp_dir() / "app-windows-media";
	fs::remove_all(dir);
	fs::create_directories(dir);
	QImage picture(64, 64, QImage::Format_RGB32);
	picture.fill(Qt::darkRed);
	const QString file = QString::fromStdString((dir / "cover.png").generic_string());
	ASSERT_TRUE(picture.save(file));
	SystemMediaState now;
	now.status = SystemMediaState::Playing;
	now.entry = 1;
	now.title = QStringLiteral("Title ünd 東京");
	now.artist = QStringLiteral("Artist");
	now.album = QStringLiteral("Album");
	now.picture = file;
	now.duration = 200;
	now.position = 12.5;
	now.can_go = now.can_seek = true;
	constexpr int all = SystemMediaPanel::Track | SystemMediaPanel::Status | SystemMediaPanel::Timeline;
	panel->show(now, all);
	now.status = SystemMediaState::Paused;
	panel->show(now, SystemMediaPanel::Status | SystemMediaPanel::Timeline);
	now.picture = QString::fromStdString((dir / "not-there.png").generic_string());
	panel->show(now, SystemMediaPanel::Track);
	now = SystemMediaState();
	panel->show(now, all);
	panel.reset();
	DestroyWindow(window);
}
#endif

// Stations of internet radio in the app: kept in the library, played, the song a station
// announces shown when it is heard, no jumps, and its hours counted with the station, not in
// the record of music. Against a station of the test's own (fake_station.h).
TEST(App, StationsOfInternetRadio) {
	struct Quick {
		arietta::StationTimes before = arietta::station_times();
		Quick() {
			arietta::StationTimes t;
			t.answer = 3;
			t.back = 3;
			t.cushion = 0.3;
			t.ahead = 4;
			set_station_times(t);
		}
		~Quick() { set_station_times(before); }
	} quick;
	fake::StationOptions o;
	o.speed = 1;
	o.burst = 1;
	o.metaint = 4000;
	o.name = "Test FM";
	o.titles = {{0, "Band A - Song One"}, {72000, "Band B - Song Two"}};
	fake::Station station(o);
	const QString url = QString::fromStdString(station.url());

	Shelf shelf("app-radio");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	EXPECT_EQ(library.addStation("", "ftp://radio.example/x"), 0);
	EXPECT_FALSE(library.notice().isEmpty());
	const qint64 id = library.addStation("Our Station", url);
	ASSERT_NE(id, 0);
	EXPECT_EQ(library.addStation("Our Own Station", url), id);       // kept already: renamed
	ASSERT_EQ(library.stations()->count(), 1);
	EXPECT_EQ(library.stations()->value(0, "name").toString(), "Our Own Station");
	EXPECT_EQ(station.connections(), 0);                               // nothing on the network until it plays

	playback.playStation(url, "Our Own Station");
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Song One"; }, 8000)) << playback.title().toStdString();
	EXPECT_TRUE(playback.live());
	EXPECT_EQ(playback.artist(), "Band A");
	EXPECT_EQ(playback.albumTitle(), "Our Own Station");
	EXPECT_EQ(playback.duration(), 0);
	// The Sound settings that do nothing to a station say so under each (Playback::soundNow),
	// and levelling switched on while it plays leaves it playing: it is not connected to again.
	EXPECT_FALSE(playback.soundNow().contains("level"));
	const int connected = station.connections();
	playback.setLevelMode(1);
	playback.setCrossfade(4, false);
	ASSERT_TRUE(until([&] {
		const QVariantMap now = playback.soundNow();
		return now.value("level").toString().contains("station") && now.value("crossfade").toString().contains("station");
	}, 4000)) << playback.soundNow().value("level").toString().toStdString();
	EXPECT_EQ(station.connections(), connected);
	EXPECT_TRUE(playback.soundNow().value("noiseShaping").toString().startsWith("Not at work"));   // nothing brings it to 16 bits
	if (playback.speedPossible()) {
		playback.setSpeed(1.5);
		ASSERT_TRUE(until([&] { return playback.soundNow().value("speed").toString().contains("station"); }, 4000));
		playback.setSpeed(1.0);
	}
	playback.setLevelMode(0);
	playback.setCrossfade(0, false);
	ASSERT_TRUE(until([&] { return !playback.soundNow().contains("level") && !playback.soundNow().contains("crossfade"); }, 4000));
	EXPECT_EQ(station.connections(), connected);
	// The next song when it is heard, not when it arrived (a second and a half in).
	ASSERT_TRUE(until([&] { return playback.title() == "Song Two"; }, 6000)) << playback.title().toStdString();
	EXPECT_GE(playback.position(), 1.2);
	EXPECT_EQ(playback.artist(), "Band B");
	const double before = playback.position();
	playback.seek(before + 30);
	EXPECT_LT(playback.position(), before + 1);
	// Heard for five seconds and more: a play of the station.
	ASSERT_TRUE(until([&] { return playback.position() >= 5.3; }, 8000)) << playback.position();
	playback.stop();
	ASSERT_TRUE(until([&] { return library.stations()->value(0, "plays").toInt() == 1; }, 4000));
	EXPECT_EQ(library.listening(3).value("seconds").toDouble(), 0);   // not in the record of music
	EXPECT_EQ(station.connections(), 1);

	// Handed over as an address (dropped on the window, given on the command line).
	playback.open({QUrl(url)}, 1);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }, 4000));
	EXPECT_EQ(playback.queue()->value(1, "album").toString(), "Internet radio");
}

// The queue's file is the listener's alone, as the state file is: it names what was queued, and
// stations' addresses, some of which carry a key. Until 2026-12-11 it was written readable by
// every user of the computer (the app's second pass of the audit of 2026-12-11).
TEST(App, TheQueuesFileIsTheListenersAlone) {
	Shelf shelf("app-queue-file-own");
	LibraryStore library(shelf.db);
	{
		Playback playback(&library, shelf.state, nowhere());
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.queue()->count() > 0; }));
		playback.saveState();
		playback.waitForQueueFile();
	}
	ASSERT_TRUE(QFileInfo::exists(shelf.state + ".queue"));
#ifndef _WIN32
	EXPECT_EQ(QFileInfo(shelf.state + ".queue").permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther),
	          QFileDevice::Permissions());
#endif
}

// What a queue of a whole large library costs (run with ARIETTA_TEST_LARGE_APP=FILE, a library
// kept by the large-library test: ARIETTA_TEST_LARGE=1 ARIETTA_TEST_LARGE_KEEP=FILE). The
// numbers are in docs/development.md. Nothing is played: the files of that library do not exist.
TEST(App, AQueueOfAWholeLargeLibrary) {
	const QByteArray kept = qgetenv("ARIETTA_TEST_LARGE_APP");
	if (kept.isEmpty()) GTEST_SKIP() << "set ARIETTA_TEST_LARGE_APP to a library file kept by the large-library test";
	const fs::path dir = test_files::temp_dir() / "app-large-queue";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const QString state = QString::fromStdString((dir / "state.json").generic_string());
	const auto seconds_for = [](const std::function<void()>& what) {
		const auto from = std::chrono::steady_clock::now();
		what();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
	};
	LibraryStore library(QString::fromUtf8(kept));
	std::vector<arietta::QueueItem> items;
	std::vector<size_t> starts;
	const double asked = seconds_for([&] { items = library.albumsItems("all", &starts); });
	std::printf("every album's tracks for the queue: %zu tracks of %zu albums in %.0f ms\n", items.size(), starts.size(), asked * 1000);
	ASSERT_GT(items.size(), 1000u);
	const size_t count = items.size();
	{
		// The pages of albums and tracks, narrowed and sorted.
		const double tracks = seconds_for([&] { library.lookAtTracks(); });
		const int all_tracks = library.tracks()->count();
		const double by_title = seconds_for([&] { library.setTracksView({{"sort", "title"}}); });
		const double words = seconds_for([&] { library.setTracksView({{"sort", "title"}, {"words", "a"}}); });
		const int with_words = library.tracks()->count();
		const double lossless = seconds_for([&] { library.setAlbumsView({{"kind", "lossless"}, {"sort", "played"}, {"down", true}}); });
		const double random = seconds_for([&] { library.setAlbumsView({{"sort", "random"}}); });
		const double choices = seconds_for([&] { library.browseChoices(); });
		std::printf("the tracks page: all %d tracks in %.0f ms, by title %.0f ms, %d with \"a\" in %.0f ms; albums lossless by last played %.0f ms, "
		            "at random %.0f ms; the choices %.0f ms\n",
		            all_tracks, tracks * 1000, by_title * 1000, with_words, words * 1000, lossless * 1000, random * 1000, choices * 1000);
		EXPECT_EQ((size_t)all_tracks, count);
		library.setTracksView({});
		library.setAlbumsView({});
	}
	{
		// Every track of the tracks page chosen (KeyedList.qml: Ctrl+A) and put into the queue in one call.
		QVariantList chosen;
		const double column = seconds_for([&] { chosen = library.tracks()->values("trackId"); });
		Playback playback(&library, {}, nowhere());
		const double queued = seconds_for([&] {
			playback.queueTracks(chosen, false);
			ASSERT_TRUE(until([&] { return playback.queue()->count() == (int)chosen.size(); }, 60000));
		});
		std::printf("all of the tracks page chosen: its %d tracks in %.0f ms, queued and shown in %.0f ms\n", (int)chosen.size(), column * 1000, queued * 1000);
		EXPECT_EQ((size_t)chosen.size(), count);
	}
	{
		// The session: the queue taken up, looked at as a caller that has none of it, and as one that has it.
		arietta::Session session(std::make_unique<arietta::NullOutput>(), {});
		const double taken = seconds_for([&] { session.restore(items, 0, 0); });
		arietta::SessionState first;
		const double whole = seconds_for([&] { first = session.state(); });
		const double again = seconds_for([&] {
			for (int i = 0; i < 100; ++i) ASSERT_TRUE(session.state(first.queue_version).queue_kept);
		});
		const double shuffled = seconds_for([&] { session.set_shuffle_mode(arietta::Shuffle::Albums); });
		std::printf("the session: taken up in %.0f ms; a look with the queue %.1f ms, without %.3f ms; shuffled by albums in %.0f ms\n", taken * 1000, whole * 1000, again * 10, shuffled * 1000);
		EXPECT_LT(again / 100, whole / 20);
	}
	{
		// The app: the queue goes in at its end (nothing plays), is shown, written down when the app goes ...
		Playback playback(&library, state, nowhere());
		const double queued = seconds_for([&] {
			playback.toQueue(std::move(items), false);
			ASSERT_TRUE(until([&] { return playback.queue()->count() == (int)count; }, 60000));
		});
		double written = 0;
		std::printf("the app: queued and shown in %.0f ms", queued * 1000);
		written = seconds_for([&] { playback.saveState(); });
		const double on_disk = seconds_for([&] { playback.waitForQueueFile(); });
		const double written_again = seconds_for([&] { playback.saveState(); });
		std::printf("; written down in %.0f ms of the window's thread and %.0f ms more of its own (%.1f MiB), and again with the same queue in %.1f ms\n", written * 1000, on_disk * 1000,
		            (double)QFileInfo(state + ".queue").size() / (1 << 20), written_again * 1000);
		EXPECT_GT(QFileInfo(state + ".queue").size(), 1000000);
		EXPECT_LT(QFileInfo(state).size(), 100000);
		EXPECT_LT(written_again, written / 5);
	}
	// ... and taken up at the next start.
	std::unique_ptr<Playback> next;
	const double restored = seconds_for([&] {
		next = std::make_unique<Playback>(&library, state, nowhere());
		ASSERT_TRUE(until([&] { return next->queue()->count() == (int)count; }, 60000));
	});
	std::printf("the next start takes the queue up in %.0f ms\n", restored * 1000);
}

// --- Arietta from a phone ----------------------------------------------------------------------------

// The page a phone's browser is given, and what it may ask: let in by the figures shown under
// Settings, then what plays, the keys, the library's lists, the pictures. Asked here as a
// browser asks, from another thread (the answers are made in the window's thread).
TEST(App, ARemoteForThePhone) {
	Shelf shelf("app-remote");
	// A picture for the album, as a file beside its tracks.
	{
		QImage picture(64, 64, QImage::Format_RGB32);
		picture.fill(QColor(200, 60, 30));
		ASSERT_TRUE(picture.save(QString::fromStdString((shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png").generic_string())));
		// And words with times for the first track.
		QFile words(QString::fromStdString((shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.lrc").generic_string()));
		ASSERT_TRUE(words.open(QIODevice::WriteOnly));
		words.write("[00:00.20]first line\n[00:00.90]second line\n");
		words.close();
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	const QString covers = QString::fromStdString((shelf.dir / "covers").generic_string());
	struct Got {
		int status = 0;
		QByteArray body;
		QString type;
		QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
	};
	QString at;
	std::string origin;                     // what a browser says of the page that asks
	const auto ask = [&](const std::string& method, const QString& path, const QByteArray& key = {}, const QJsonObject& body = {}, const std::string& host = {}) {
		Got got;
		std::atomic<bool> done{false};
		std::thread asking([&] {
			arietta::HttpAnswer answer;
			arietta::HttpHeaders headers;
			if (!key.isEmpty()) headers.emplace_back("X-Arietta-Key", key.toStdString());
			if (!origin.empty()) headers.emplace_back("Origin", origin);
			if (!host.empty()) headers.emplace_back("Host", host);           // (said after the one http_ask writes, so it counts)
			if (arietta::http_ask(method, (at + path).toStdString(), headers, method == "POST" ? QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString() : std::string(), answer, 8000)) {
				got.status = answer.status;
				got.body = QByteArray::fromStdString(answer.body);
				got.type = QString::fromStdString(answer.headers["content-type"]);
			}
			done = true;
		});
		EXPECT_TRUE(until([&] { return done.load(); }, 10000));
		asking.join();
		return got;
	};
	QByteArray key;
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		Remote remote(&playback, &library, covers, 0, true);
		// Off until the listener switches it on: nothing listens.
		EXPECT_FALSE(remote.on());
		EXPECT_TRUE(remote.addresses().isEmpty());
		EXPECT_EQ(remote.port(), 0);
		remote.setOn(true);
		ASSERT_EQ(remote.addresses().size(), 1);
		at = remote.addresses()[0];
		EXPECT_TRUE(remote.problem().isEmpty());
		EXPECT_EQ(remote.code().size(), 7);                          // six figures in two threes

		// The page and its files are for anybody on the network; they hold nothing of the listener's.
		Got got = ask("GET", "/");
		// Another page posts figures by way of a browser on the network: not looked at, so that it cannot
		// shut the door for the listener's own phone, which is let in below.
		origin = "http://example.com";
		for (int i = 0; i < 12; ++i) EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", "000000"}}).status, 403);
		origin = "null";
		EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", "000000"}}).status, 403);
		origin = at.toStdString();                                     // its own page's, from here on
		// The address a phone can reach comes first, for the code its camera reads.
		EXPECT_EQ(Remote::in_order({"172.17.0.1", "10.0.3.1", "192.168.1.20"}, "192.168.1.20"), (std::vector<std::string>{"192.168.1.20", "172.17.0.1", "10.0.3.1"}));
		EXPECT_EQ(Remote::in_order({"172.17.0.1", "10.0.3.1"}, ""), (std::vector<std::string>{"172.17.0.1", "10.0.3.1"}));
		EXPECT_EQ(got.status, 200);
		EXPECT_TRUE(got.type.startsWith("text/html"));
		EXPECT_TRUE(got.body.contains("<title>Arietta</title>"));
		EXPECT_FALSE(got.body.contains("App Album"));
		got = ask("GET", "/remote.js");
		EXPECT_EQ(got.status, 200);
		EXPECT_TRUE(got.type.startsWith("text/javascript"));
		EXPECT_EQ(ask("GET", "/remote.css").status, 200);
		// So is what puts it on a phone's home screen as an app: the manifest and the icons it names.
		got = ask("GET", "/manifest.webmanifest");
		EXPECT_EQ(got.status, 200);
		EXPECT_TRUE(got.type.startsWith("application/manifest+json"));
		const QJsonArray icons = got.json().value("icons").toArray();
		ASSERT_GE(icons.size(), 2);
		for (const QJsonValue& icon : icons) {
			const QString src = icon.toObject().value("src").toString();
			const Got picture = ask("GET", src);
			EXPECT_EQ(picture.status, 200) << src.toStdString();
			EXPECT_EQ(picture.type, "image/png");
			const QImage drawn = QImage::fromData(picture.body);
			EXPECT_EQ(QStringLiteral("%1x%1").arg(drawn.width()), icon.toObject().value("sizes").toString()) << src.toStdString();
			EXPECT_EQ(drawn.pixelColor(1, 1), QColor(0x13, 0x13, 0x16));             // the whole square, on the night
		}
		EXPECT_EQ(QImage::fromData(ask("GET", "/icon-180.png").body).width(), 180);
		EXPECT_TRUE(ask("GET", "/").body.contains("rel=\"manifest\""));
		// The figures for the phone's camera: the address with them behind it, as a QR code.
		EXPECT_EQ(remote.pairAddress(), at + "/#pair=" + remote.code().remove(' '));
		{
			const QStringList rows = remote.qr();
			const auto code = arietta::qr_code(remote.pairAddress().toStdString(), arietta::QrLevel::Medium);
			ASSERT_TRUE(code);
			ASSERT_EQ(rows.size(), code->size);
			for (int y = 0; y < code->size; ++y)
				for (int x = 0; x < code->size; ++x) EXPECT_EQ(rows[y][x] == '1', code->dark(x, y));
		}
		// Everything else is for a phone that was let in.
		for (const char* path : {"/api/state", "/api/queue", "/api/albums", "/api/album?id=1", "/api/artists", "/api/search?q=first", "/api/outputs", "/api/playlists", "/api/playlist?id=1", "/api/lyrics", "/cover/1", "/api/nothing"})
			EXPECT_EQ(ask("GET", path).status, 401) << path;
		EXPECT_EQ(ask("POST", "/api/do", {}, {{"do", "toggle"}}).status, 401);
		EXPECT_EQ(ask("GET", "/api/state", "0123456789012345678901234567890123456789").status, 401);       // a key nobody was given
		EXPECT_FALSE(playback.playing());

		// Let in by the figures; wrong ones are counted, and after five no more are taken.
		const QString right = remote.code();
		const QString wrong = right == "000 000" ? "111 111" : "000 000";
		for (int i = 0; i < 5; ++i) {
			got = ask("POST", "/api/pair", {}, {{"code", wrong}});
			EXPECT_EQ(got.status, 403) << i;
			EXPECT_FALSE(got.json().contains("key"));
		}
		got = ask("POST", "/api/pair", {}, {{"code", right}});
		EXPECT_EQ(got.status, 429);                                  // the right ones too, now
		EXPECT_GT(got.json().value("wait").toInt(), 30);
		EXPECT_EQ(remote.phones(), 0);
		// The listener asks for other figures at the computer: those are taken.
		remote.newCode();
		EXPECT_NE(remote.code(), right);
		const QString figures = remote.code();
		got = ask("POST", "/api/pair", {}, {{"code", figures}});
		ASSERT_EQ(got.status, 200) << got.body.toStdString();
		key = got.json().value("key").toString().toLatin1();
		EXPECT_GE(key.size(), 32);
		EXPECT_EQ(remote.phones(), 1);
		EXPECT_NE(remote.code(), figures);                           // other figures for the next phone
		EXPECT_TRUE(playback.message().contains("was let in to control Arietta")) << playback.message().toStdString();
		playback.dismissMessage();
		EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", figures}}).status, 403);       // the old ones let nobody else in

		// A page elsewhere that has a browser on the network ask here under a name of its own
		// (its server points the name at this computer for a moment) is turned away, the page and
		// the door for figures included; the addresses shown, "localhost" and the computer's
		// name are taken.
		const std::string port = std::to_string(remote.port());
		for (const std::string& host : std::vector<std::string>{"rebound.example.com:" + port, "example.com", "192.168.1.1.example.com", QHostInfo::localHostName().toStdString() + ".example.com"}) {
			EXPECT_EQ(ask("GET", "/api/state", key, {}, host).status, 403) << host;
			EXPECT_EQ(ask("GET", "/", {}, {}, host).status, 403) << host;
			EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", "123 456"}}, host).status, 403) << host;
		}
		EXPECT_EQ(remote.phones(), 1);
		// Wrong figures: five shut the door for a while, five more until the listener asks for
		// other figures at the computer, whatever comes after.
		remote.setShutSeconds(1);
		remote.newCode();                                            // (a wrong try above counts for the figures of then)
		const QString now_right = remote.code(), now_wrong = now_right == "000 000" ? "111 111" : "000 000";
		for (int round = 0; round < 2; ++round) {
			for (int i = 0; i < 5; ++i) EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", now_wrong}}).status, 403) << round << " " << i;
			EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", now_wrong}}).status, 429);
			std::this_thread::sleep_for(std::chrono::milliseconds(1100));
		}
		got = ask("POST", "/api/pair", {}, {{"code", now_right}});
		EXPECT_EQ(got.status, 429);
		EXPECT_EQ(got.json().value("wait").toInt(), -1);
		remote.newCode();
		EXPECT_EQ(ask("POST", "/api/pair", {}, {{"code", now_right == remote.code() ? now_wrong : now_right}}).status, 403);   // asked again
		remote.newCode();
		remote.setShutSeconds(60);
		EXPECT_EQ(remote.phones(), 1);
		for (const std::string& host : std::vector<std::string>{"127.0.0.1:" + port, "localhost:" + port, "LocalHost", "[::1]:" + port, QHostInfo::localHostName().toStdString() + ":" + port,
		                                QHostInfo::localHostName().toStdString() + ".local", "192.168.1.20:" + port})
			EXPECT_EQ(ask("GET", "/api/state", key, {}, host).status, 200) << host;

		// What plays: nothing yet.
		got = ask("GET", "/api/state", key);
		ASSERT_EQ(got.status, 200);
		EXPECT_FALSE(got.json().value("playing").toBool());
		EXPECT_EQ(got.json().value("output").toObject().value("name").toString(), "No sound");
		EXPECT_EQ(got.json().value("rating").toInt(), -1);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "rate"}, {"marks", 3}}).status, 400);     // nothing plays, nothing is rated
		// The library's lists.
		got = ask("GET", "/api/albums?from=0&count=10", key);
		ASSERT_EQ(got.json().value("total").toInt(), 1);
		const QJsonObject album = got.json().value("albums").toArray()[0].toObject();
		EXPECT_EQ(album.value("title").toString(), "App Album");
		EXPECT_TRUE(album.value("picture").toBool());
		const qint64 id = album.value("id").toInteger();
		got = ask("GET", QStringLiteral("/api/album?id=%1").arg(id), key);
		ASSERT_EQ(got.json().value("list").toArray().size(), 2);
		EXPECT_EQ(got.json().value("list").toArray()[1].toObject().value("title").toString(), "Second");
		const qint64 second = got.json().value("list").toArray()[1].toObject().value("id").toInteger();
		const qint64 first = got.json().value("list").toArray()[0].toObject().value("id").toInteger();
		got = ask("GET", "/api/artists", key);
		ASSERT_EQ(got.json().value("artists").toArray().size(), 1);
		const qint64 artist = got.json().value("artists").toArray()[0].toObject().value("id").toInteger();
		got = ask("GET", QStringLiteral("/api/artist?id=%1").arg(artist), key);
		EXPECT_EQ(got.json().value("name").toString(), "App Band");
		EXPECT_EQ(got.json().value("albums").toArray().size(), 1);
		got = ask("GET", "/api/search?q=sec", key);
		ASSERT_EQ(got.json().value("tracks").toArray().size(), 1);
		EXPECT_EQ(got.json().value("tracks").toArray()[0].toObject().value("album").toInteger(), id);
		EXPECT_EQ(ask("GET", "/api/album?id=987654", key).json().size(), 0);
		// Asking the lists changed nothing the window shows.
		EXPECT_TRUE(library.album().isEmpty());
		// The album's picture: with the key behind the address, as a page asks for pictures.
		got = ask("GET", QStringLiteral("/cover/%1?k=%2").arg(id).arg(QString::fromLatin1(key)));
		EXPECT_EQ(got.status, 200);
		EXPECT_TRUE(got.type.startsWith("image/")) << got.type.toStdString();
		EXPECT_FALSE(QImage::fromData(got.body).isNull());
		EXPECT_EQ(ask("GET", "/cover/987654", key).status, 404);
		EXPECT_EQ(ask("GET", QStringLiteral("/cover/%1").arg(id)).status, 401);

		// The keys.
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "album"}, {"id", id}, {"index", 0}}).status, 200);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		got = ask("GET", "/api/state", key);
		EXPECT_TRUE(got.json().value("playing").toBool());
		EXPECT_EQ(got.json().value("title").toString(), "First");
		EXPECT_EQ(got.json().value("album").toString(), "App Album");
		EXPECT_EQ(got.json().value("albumId").toInteger(), id);
		EXPECT_EQ(got.json().value("queue").toInt(), 2);
		// What plays is rated from the phone, as by the keys in the window.
		EXPECT_EQ(got.json().value("rating").toInt(), 0);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "rate"}, {"marks", 4}}).status, 200);
		ASSERT_TRUE(until([&] { return library.ratingOf(first) == 8; }));
		EXPECT_EQ(ask("GET", "/api/state", key).json().value("rating").toInt(), 8);
		ask("POST", "/api/do", key, {{"do", "rate"}, {"marks", 9}});                               // five at most
		ASSERT_TRUE(until([&] { return library.ratingOf(first) == 10; }));
		// The marks a phone still shows are of the song before: that one gets the rating, not the one that plays by now.
		{
			const qint64 other = first + 1, now = got.json().value("track").toInteger();
			EXPECT_EQ(now, first);
			ASSERT_TRUE(library.holds(other));
			EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "rate"}, {"track", other}, {"marks", 2}}).status, 200);
			EXPECT_TRUE(until([&] { return library.ratingOf(other) == 4; }));
			EXPECT_EQ(library.ratingOf(first), 10);
			EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "rate"}, {"track", 987654}, {"marks", 2}}).status, 400);
		}
		// Its words, with their times, once Arietta has found them.
		ASSERT_TRUE(until([&] { return ask("GET", "/api/state", key).json().value("lyrics").toInt() > 0; }));
		got = ask("GET", "/api/lyrics", key);
		EXPECT_TRUE(got.json().value("timed").toBool());
		EXPECT_EQ(got.json().value("from").toString(), "01 - First.lrc");
		ASSERT_EQ(got.json().value("lines").toArray().size(), 2);
		EXPECT_EQ(got.json().value("lines").toArray()[1].toObject().value("text").toString(), "second line");
		EXPECT_DOUBLE_EQ(got.json().value("lines").toArray()[1].toObject().value("at").toDouble(), 0.9);
		got = ask("GET", "/api/queue", key);
		ASSERT_EQ(got.json().value("entries").toArray().size(), 2);
		EXPECT_TRUE(got.json().value("entries").toArray()[0].toObject().value("current").toBool());
		const qint64 entry = got.json().value("entries").toArray()[1].toObject().value("id").toInteger();
		ask("POST", "/api/do", key, {{"do", "toggle"}});
		ASSERT_TRUE(until([&] { return playback.paused(); }));
		ask("POST", "/api/do", key, {{"do", "volume"}, {"db", -12.5}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -12.5; }));
		ask("POST", "/api/do", key, {{"do", "volume"}, {"db", 40}});     // nothing above full
		ASSERT_TRUE(until([&] { return playback.volumeDb() == 0.0; }));
		ask("POST", "/api/do", key, {{"do", "entry"}, {"id", entry}});
		ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));
		ask("POST", "/api/do", key, {{"do", "repeat"}});
		ASSERT_TRUE(until([&] { return playback.repeat() == 1; }));
		ask("POST", "/api/do", key, {{"do", "queue-track"}, {"id", second}});
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 3; }));
		// Playlists: the list, one playlist's entries, played from one of them or queued.
		const qint64 list = library.newPlaylist("Phone list");
		library.addTracksToPlaylist(list, {second, first});
		got = ask("GET", "/api/playlists", key);
		ASSERT_EQ(got.json().value("playlists").toArray().size(), 1);
		EXPECT_EQ(got.json().value("playlists").toArray()[0].toObject().value("name").toString(), "Phone list");
		EXPECT_EQ(got.json().value("playlists").toArray()[0].toObject().value("entries").toInt(), 2);
		got = ask("GET", QStringLiteral("/api/playlist?id=%1").arg(list), key);
		EXPECT_EQ(got.json().value("total").toInt(), 2);
		ASSERT_EQ(got.json().value("list").toArray().size(), 2);
		EXPECT_EQ(got.json().value("list").toArray()[0].toObject().value("title").toString(), "Second");
		EXPECT_TRUE(got.json().value("list").toArray()[0].toObject().value("there").toBool());
		EXPECT_EQ(ask("GET", "/api/playlist?id=987654", key).json().size(), 0);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "playlist"}, {"id", list}, {"index", 1}}).status, 200);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 2 && playback.title() == "First"; }));
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "queue-playlist"}, {"id", list}}).status, 200);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 4; }));
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "playlist"}, {"id", 987654}}).status, 400);
		EXPECT_EQ(playback.queue()->count(), 4);
		ask("POST", "/api/do", key, {{"do", "stop"}});
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		// What is no order, and what is nothing at all.
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "format-the-disk"}}).status, 400);
		EXPECT_EQ(ask("GET", "/api/nothing", key).status, 404);
		EXPECT_EQ(ask("GET", "/../../etc/passwd", key).status, 404);
		// Stations: by their names and numbers, never their addresses; a phone plays only one kept.
		const qint64 kept_station = library.addStation("Phone FM", "http://127.0.0.1:9/never-asked");
		got = ask("GET", "/api/stations", key);
		EXPECT_EQ(got.status, 200);
		ASSERT_EQ(got.json().value("stations").toArray().size(), 1);
		EXPECT_EQ(got.json().value("stations").toArray()[0].toObject().value("name").toString(), "Phone FM");
		EXPECT_EQ(got.json().value("stations").toArray()[0].toObject().value("id").toInteger(), kept_station);
		EXPECT_FALSE(got.body.contains("never-asked"));
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "station"}, {"id", kept_station + 1000}}).status, 400);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "station"}, {"url", "http://203.0.113.5/stream"}}).status, 400);
		EXPECT_FALSE(ask("GET", "/api/state", key).json().value("live").toBool());
		// Where the sound goes: the list, looked for when nobody has looked yet.
		got = ask("GET", "/api/outputs", key);
		EXPECT_EQ(got.status, 200);
		ASSERT_TRUE(until([&] { return !playback.listingOutputs() && playback.outputs()->count() > 0; }, 15000));
		got = ask("GET", "/api/outputs", key);
		EXPECT_GT(got.json().value("outputs").toArray().size(), 0);
		// A phone chooses among those, and names no device or address of its own.
		const QJsonObject listed = got.json().value("outputs").toArray()[0].toObject();
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "output"}, {"kind", "network"}, {"id", "http://203.0.113.5:8080/description.xml"}}).status, 400);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "output"}, {"kind", "direct"}, {"id", "hw:CARD=Nothing,DEV=0"}}).status, 400);
		EXPECT_EQ(ask("POST", "/api/do", key, {{"do", "output"}, {"kind", listed.value("kind").toString()}, {"id", listed.value("id").toString()}}).status, 200);
	}
	// Kept between starts: still on, and the phone still has its key. The figures are new ones.
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		Remote remote(&playback, &library, covers, 0, true);
		EXPECT_TRUE(remote.on());
		EXPECT_EQ(remote.phones(), 1);
		ASSERT_EQ(remote.addresses().size(), 1);
		at = remote.addresses()[0];
		EXPECT_EQ(ask("GET", "/api/state", key).status, 200);
		// The phones are forgotten: the key opens nothing any more.
		remote.forgetPhones();
		EXPECT_EQ(remote.phones(), 0);
		EXPECT_EQ(ask("GET", "/api/state", key).status, 401);
		// Switched off: nobody answers at all.
		remote.setOn(false);
		EXPECT_TRUE(remote.addresses().isEmpty());
		EXPECT_EQ(ask("GET", "/").status, 0);
	}
	// A program that may open nothing on the network (a picture of the app) opens nothing, whatever is kept.
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, {}, nowhere());
		Remote remote(&playback, &library, covers, 0, true, false);
		remote.setOn(true);
		EXPECT_EQ(remote.port(), 0);
		EXPECT_TRUE(remote.addresses().isEmpty());
	}
}

// --- A player on the network -------------------------------------------------------------------------

// Chosen as the output, a player on the network plays what the app plays: found by its
// address, kept between starts, and said in words when it does not do its part. The player
// is the tests' own (fake_renderer.h), on this computer; nothing makes a sound.
// The app closed while a player added by its address is being looked for: what was found comes
// in as the window goes and is let go of. Until 2026-12-11 its answer, carried out in the
// destructor, listed the outputs again on a thread of its own, which the destructor had already
// waited for: std::terminate, the program ended at quitting (S6 of the audit of 2026-12-11).
// A station's address given on the command line is handed over as that address, as one dropped
// on the window or opened from the phone is; a file's name becomes its whole name. Until
// 2026-12-11 every name that did not begin with "file:" was taken for a file in the folder the
// command was given in ("/home/me/http:/radio.example/live"), which played nothing (E2 of the
// audit of 2026-12-11).
TEST(App, AStationsAddressOnTheCommandLineStaysAnAddress) {
	EXPECT_EQ(path_given("http://radio.example:8000/live?listen=1"), "http://radio.example:8000/live?listen=1");
	EXPECT_EQ(path_given("https://radio.example/stream.m3u8"), "https://radio.example/stream.m3u8");
	EXPECT_EQ(path_given(QUrl::fromLocalFile(QDir::current().absoluteFilePath("a b.flac")).toString()), QDir::current().absoluteFilePath("a b.flac"));
	EXPECT_EQ(path_given("music/a.flac"), QDir::current().absoluteFilePath("music/a.flac"));
	EXPECT_EQ(path_given(""), "");
}

TEST(App, QuittingWhileAPlayerIsLookedFor) {
	Shelf shelf("app-quit-adding");
	fake::Renderer device({.name = "Shelf Player"});
	const QString at = QString::fromStdString(device.description());
	for (int i = 0; i < 3; ++i) {
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		playback.addPlayer(at);
	}
	SUCCEED();
}

// A second address is looked at while the first, mistyped, is still being asked: the window does not
// wait for it, nor does quitting. It waited until the first had been given up, some twenty seconds
// where nothing answers at an address, and the window stood still that long.
TEST(App, AddingAnotherPlayerDoesNotWaitForTheFirst) {
	Shelf shelf("app-add-two");
	fake::Renderer device({.name = "Shelf Player"});
	arietta::net::Listener silent;             // takes the connection and never answers
	std::string why;
	ASSERT_TRUE(silent.listen(0, &why, true)) << why;
	const QString typo = QStringLiteral("http://127.0.0.1:%1/").arg(silent.port());
	LibraryStore library(shelf.db);
	auto playback = std::make_unique<Playback>(&library, shelf.state, nowhere());
	QElapsedTimer clock;
	clock.start();
	playback->addPlayer(typo);
	until([] { return false; }, 200);
	clock.restart();
	playback->addPlayer(QString::fromStdString(device.description()));
	EXPECT_LT(clock.elapsed(), 100) << "the window's thread waited for the first look";
	ASSERT_TRUE(until([&] { return playback->message().contains("Found: Shelf Player"); }, 3000)) << playback->message().toStdString();
	// The same address again while it is being asked: no second look at it.
	playback->addPlayer(typo);
	playback->addPlayer(typo);
	until([] { return false; }, 200);
	clock.restart();
	playback.reset();
	EXPECT_LT(clock.elapsed(), 1500) << "quitting waited for a look nobody wants any more";
}

// What a player on the network turned out not to play is kept with it: at the next start it is sent less from the
// beginning, and Settings say so. Choosing there again, the same or another, is a new try.
TEST(App, WhatAPlayerDidNotPlayIsKeptWithIt) {
	Shelf shelf("app-player-less");
	fake::Renderer device({.name = "Shelf Player"});
	const QString at = QString::fromStdString(device.description());
	{
		QFile state(shelf.state);
		ASSERT_TRUE(state.open(QIODevice::WriteOnly));
		const QJsonObject player{{"step", 2}, {"plays", QJsonArray{"WAV, 44.1 kHz, 16 bits"}}, {"noDsd", QJsonArray()}};
		state.write(QJsonDocument(QJsonObject{{"version", 1}, {"output", QJsonObject{{"kind", "network"}, {"id", at}, {"name", "Shelf Player"}, {"player", player}}}}).toJson());
	}
	const auto bits_of_the_next = [&](Playback& playback, qint64 album) {
		const size_t before = device.fetched().size();
		playback.playAlbum(album);
		EXPECT_TRUE(until([&] { return device.fetched().size() > before && device.fetched().back().body.size() > 44; }, 8000));
		const int bits = device.fetched().size() > before ? device.fetched().back().body[34] : 0;
		EXPECT_TRUE(until([&] { return !playback.playing(); }, 12000));
		return bits;
	};
	for (int start = 0; start < 2; ++start) {
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_EQ(playback.outputKind(), "network");
		EXPECT_EQ(playback.sentAtMost(), 0);
		EXPECT_TRUE(playback.sentLess().contains("48 kHz and 16 bits")) << playback.sentLess().toStdString();
		if (start == 0) {
			EXPECT_EQ(bits_of_the_next(playback, library.albums()->value(0, "albumId").toLongLong()), 16);
			continue;                          // (left, and kept)
		}
		QSignalSpy said(&playback, &Playback::sentLessChanged);
		playback.setSentAtMost(0);
		EXPECT_EQ(playback.sentLess(), "");
		EXPECT_GE(said.count(), 1);
		EXPECT_EQ(bits_of_the_next(playback, library.albums()->value(0, "albumId").toLongLong()), 24);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	EXPECT_EQ(playback.sentLess(), "");
}

// The player's own screen shows what plays: its names as the library has them, and the album's picture, small and as a JPEG
// whatever it was. How the tracks are given is a choice, kept with the player like what it was found to do with them.
// The output of the last time stays the one chosen where it does not answer (nothing is played anywhere else unasked), and the
// lists say that it gave no answer: an AirPlay receiver that was switched off looked as if it were there.
TEST(App, AnOutputThatDoesNotAnswerIsSaidToBeSo) {
	Shelf shelf("app-output-away");
	LibraryStore library(shelf.db);
	OutputChoice to;
	to.kind = "airplay", to.id = "192.0.2.7:7000", to.name = "Kitchen";
	Playback playback(&library, shelf.state, to);
	const QVariantList speakers{"pipewire", "a", "Speakers", "", false, false}, kitchen{"airplay", "192.0.2.7:7000", "Kitchen", "", false, false}, other{"cast", "192.0.2.8:8009", "Bedroom", "", false, false};
	const auto away = [&] {
		QStringList names;
		for (int i = 0; i < playback.outputs()->count(); ++i)
			if (playback.outputs()->value(i, "away").toBool()) names << playback.outputs()->value(i, "name").toString();
		return names;
	};
	const auto chosen = [&] {
		for (int i = 0; i < playback.outputs()->count(); ++i)
			if (playback.outputs()->value(i, "chosen").toBool()) return playback.outputs()->value(i, "name").toString();
		return QString();
	};
	playback.showOutputs({speakers}, false);                     // still asking: nothing is known of it
	EXPECT_EQ(away(), QStringList());
	playback.showOutputs({speakers, other}, true);
	EXPECT_EQ(away(), QStringList{"Kitchen"});
	EXPECT_EQ(chosen(), "Kitchen");
	playback.showOutputs({speakers}, false);                     // asked again: as it was until they have answered
	EXPECT_EQ(away(), QStringList{"Kitchen"});
	playback.showOutputs({speakers, kitchen, other}, true);
	EXPECT_EQ(away(), QStringList());
	EXPECT_EQ(chosen(), "Kitchen");
	playback.showOutputs({speakers}, true, false);               // nobody was asked
	EXPECT_EQ(away(), QStringList());
}

TEST(App, APlayerOnTheNetworkShowsWhatPlaysAndItsPicture) {
	Shelf shelf("app-player-shows");
	QImage cover(1000, 800, QImage::Format_ARGB32);
	cover.fill(qRgba(200, 40, 40, 255));
	ASSERT_TRUE(cover.save(QString::fromStdString((shelf.dir / "music" / "App Band - App Album (2020)" / "cover.png").generic_string()), "PNG"));
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	fake::Renderer device({.next = "gapless", .name = "Shelf Player"});
	const QString at = QString::fromStdString(device.description());
	const QString copies = QString::fromStdString((shelf.dir / "copies").generic_string());
	{
		LibraryStore library(shelf.db);
		int row = -1;
		for (int i = 0; i < library.albums()->count(); ++i)
			if (!library.albums()->value(i, "cover").toString().isEmpty()) row = i;
		ASSERT_GE(row, 0);
		OutputChoice to;
		to.kind = "network", to.id = at, to.name = "Shelf Player";
		Playback playback(&library, shelf.state, to);
		playback.setCoverCopies(copies);
		EXPECT_EQ(playback.tracksSent(), "each");
		playback.playAlbum(library.albums()->value(row, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return !device.fetched().empty() && playback.position() > 0.2; }, 8000));
		const std::string described = device.fetched()[0].described;
		EXPECT_NE(described.find("<dc:title>" + playback.title().toStdString()), std::string::npos) << described;
		EXPECT_NE(described.find("<upnp:album>App Album</upnp:album>"), std::string::npos) << described;
		arietta::HttpAnswer picture;
		ASSERT_TRUE(arietta::http_ask("GET", arietta::xml_value(described, "albumArtURI"), {}, {}, picture)) << described;
		EXPECT_EQ(picture.status, 200);
		EXPECT_EQ(picture.headers["content-type"], "image/jpeg");
		const QImage shown = QImage::fromData(QByteArray::fromStdString(picture.body), "JPEG");
		EXPECT_EQ(shown.size(), QSize(480, 384));
		EXPECT_NEAR(qRed(shown.pixel(20, 20)), 200, 6);
		ASSERT_TRUE(until([&] { return !playback.playing(); }, 15000));
		playback.setTracksSent("one");
		EXPECT_EQ(playback.tracksSent(), "one");
		const size_t before = device.fetched().size();
		playback.playAlbum(library.albums()->value(row, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return device.fetched().size() > before; }, 8000));
		EXPECT_NE(device.fetched().back().described.find("<dc:title>Arietta</dc:title>"), std::string::npos) << device.fetched().back().described;
		EXPECT_EQ(device.fetched().back().described.find("albumArtURI"), std::string::npos);
		ASSERT_TRUE(until([&] { return !playback.playing(); }, 15000));
		EXPECT_EQ(device.fetched().size(), before + 1);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	EXPECT_EQ(playback.outputKind(), "network");
	EXPECT_EQ(playback.tracksSent(), "one");
	playback.setTracksSent("nonsense");
	EXPECT_EQ(playback.tracksSent(), "each");
}

TEST(App, PlaysToAPlayerOnTheNetwork) {
	Shelf shelf("app-network");
	fake::Renderer device({.name = "Shelf Player"});
	const QString at = QString::fromStdString(device.description());
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		// Added by its address: looked for, found, and in the list of outputs from then on.
		playback.addPlayer(" " + at + " ");
		ASSERT_TRUE(until([&] { return playback.message().contains("Found: Shelf Player"); })) << playback.message().toStdString();
		ASSERT_TRUE(until([&] {
			for (int i = 0; i < playback.outputs()->count(); ++i)
				if (playback.outputs()->value(i, "kind").toString() == "network") return true;
			return false;
		}));
		int row = -1;
		for (int i = 0; i < playback.outputs()->count(); ++i)
			if (playback.outputs()->value(i, "kind").toString() == "network") row = i;
		EXPECT_EQ(playback.outputs()->value(row, "name").toString(), "Shelf Player");
		EXPECT_EQ(playback.outputs()->value(row, "outputId").toString(), at);
		EXPECT_TRUE(playback.outputs()->value(row, "detail").toString().contains("a player on the network")) << playback.outputs()->value(row, "detail").toString().toStdString();
		EXPECT_FALSE(playback.outputs()->value(row, "chosen").toBool());
		EXPECT_TRUE(playback.outputs()->value(row, "added").toBool());           // so the page offers to take it out again
		// Added again: said to be there already, and there once.
		playback.addPlayer(at);
		ASSERT_TRUE(until([&] { return playback.message().contains("already"); })) << playback.message().toStdString();
		EXPECT_EQ(playback.message(), "Shelf Player is in the list of outputs already.");
		ASSERT_TRUE(until([&] { return !playback.listingOutputs(); }));
		int network_rows = 0;
		for (int i = 0; i < playback.outputs()->count(); ++i) network_rows += playback.outputs()->value(i, "kind").toString() == "network";
		EXPECT_EQ(network_rows, 1);
		// Nothing was sent to it by being found and listed.
		EXPECT_TRUE(device.orders().empty());
		// Chosen while music plays: the music goes on there.
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.2; }));
		playback.chooseOutput("network", at);
		EXPECT_EQ(playback.outputKind(), "network");
		ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("to Shelf Player over the network"); }, 8000)) << playback.pathText().toStdString();
		EXPECT_FALSE(playback.bitPerfect());
		EXPECT_TRUE(playback.exactWhy().contains("Arietta changes the sound on its way (8 kHz resampled to 44.1 kHz")) << playback.exactWhy().toStdString();      // these files are of a rate no player takes
		ASSERT_TRUE(until([&] { return !playback.playing(); }, 12000));
		EXPECT_EQ(playback.message().contains("did not"), false) << playback.message().toStdString();
		const std::vector<fake::Renderer::Fetch> fetched = device.fetched();
		ASSERT_FALSE(fetched.empty());
		EXPECT_EQ(fetched.back().kind, "audio/wav");
		EXPECT_NEAR((double)fetched.back().body.size(), 44 + 44100 * 6, 100);     // the second of the two short tracks, by itself, and what it became for it
		EXPECT_NE(fetched.back().described.find("<dc:title>Second</dc:title>"), std::string::npos) << fetched.back().described;
		EXPECT_EQ(device.state(), "STOPPED");
		EXPECT_EQ(fetched.back().body[34], 24);
		// Sent at most 48 kHz and 16 bits, by the listener's word.
		playback.setSentAtMost(48);
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return device.fetched().size() > fetched.size() && device.fetched().back().body.size() > 44; }, 8000));
		EXPECT_EQ(device.fetched().back().body[34], 16);
		ASSERT_TRUE(until([&] { return !playback.playing(); }, 12000));
		// A file it is sent as it is: what is certain is said first, what is not once, and the sentence below the steps
		// does not say the last step again. Not lit all the same.
		std::vector<uint8_t> noise(44100 * 4 * 4);
		for (size_t i = 0; i < noise.size(); ++i) noise[i] = (uint8_t)(i * 7 + i / 311 % 13);
		playback.open({QUrl::fromLocalFile(QString::fromStdString(test_files::write_file("network-as-it-is.wav", test_files::wav(2, 44100, 16, noise))))});
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.3; }, 8000));
		EXPECT_TRUE(playback.devicePath().startsWith("every sample unchanged to Shelf Player over the network (WAV, 44.1 kHz, 16 bits); ")) << playback.devicePath().toStdString();
		EXPECT_TRUE(playback.exactWhy().endsWith("The player is sent exactly that. What it hands to its loudspeakers only the player knows, so they are not lit.")) << playback.exactWhy().toStdString();
		EXPECT_FALSE(playback.exactWhy().contains(playback.devicePath()));
		EXPECT_FALSE(playback.bitPerfect());
		EXPECT_FALSE(playback.pathText().contains("bit-perfect"));
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }, 8000));
	}
	// At the next start it is the output still, by its name, though nobody has asked it anything yet.
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_EQ(playback.outputKind(), "network");
		EXPECT_EQ(playback.outputId(), at);
		EXPECT_EQ(playback.sentAtMost(), 48);
		playback.listOutputs();
		ASSERT_TRUE(until([&] { return !playback.listingOutputs(); }));
		bool listed = false;
		for (int i = 0; i < playback.outputs()->count(); ++i)
			listed = listed || (playback.outputs()->value(i, "kind").toString() == "network" && playback.outputs()->value(i, "name").toString() == "Shelf Player" && playback.outputs()->value(i, "chosen").toBool());
		EXPECT_TRUE(listed);
		// Taken out of the list again; the one in use stays in it while it is in use.
		playback.forgetPlayer(at);
		ASSERT_TRUE(until([&] { return !playback.listingOutputs(); }));
		playback.chooseOutput("none", "");
		playback.listOutputs();
		ASSERT_TRUE(until([&] { return !playback.listingOutputs(); }));
		for (int i = 0; i < playback.outputs()->count(); ++i) EXPECT_NE(playback.outputs()->value(i, "kind").toString(), "network");
		// An address at which there is no player: said.
		playback.addPlayer("http://127.0.0.1:9/nothing.xml");
		ASSERT_TRUE(until([&] { return playback.message().contains("No player was found"); })) << playback.message().toStdString();
	}
	// A player that does not take what it is sent: said when the music is to go there, in its words and ours.
	{
		fake::Renderer picky({.takes = false, .name = "Picky"});
		LibraryStore library(shelf.db);
		OutputChoice choice;
		choice.kind = "network";
		choice.id = QString::fromStdString(picky.description());
		choice.name = "Picky";
		choice.given = true;
		Playback playback(&library, {}, choice);
		playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
		ASSERT_TRUE(until([&] { return playback.message().contains("Picky did not take what it was sent"); }, 12000)) << playback.message().toStdString();
	}
}

// An output on the network that takes the connection and says nothing is chosen, and playing begun:
// another output, another setting of it and quitting wait for none of its answers. Until
// 2026-12-24 the window stood still until the last of them was given up (an endpoint: 14.8 s).
namespace {

// Something on the network that takes a connection and never says a word (a computer that hangs,
// or another program at that port), or, silent == false, a port nobody listens at, which refuses
// at once.
struct Mute {
	QTcpServer server;
	QString at;
	explicit Mute(bool silent = true) {
		server.listen(QHostAddress::LocalHost, 0);
		at = QStringLiteral("127.0.0.1:%1").arg(server.serverPort());
		if (!silent) server.close();
	}
	QString id(const QString& kind) const { return kind == QLatin1String("network") ? QStringLiteral("http://%1/description.xml").arg(at) : at; }
};

// Does `deed` in the window's thread, as a click does, and says for how long that thread did
// nothing else: the longest pause between two ticks of a clock of its own.
double stood_still(const std::function<void()>& deed) {
	QElapsedTimer since;
	qint64 longest = 0;
	bool done = false;
	QTimer tick;
	tick.setTimerType(Qt::PreciseTimer);
	QObject::connect(&tick, &QTimer::timeout, [&] {
		longest = std::max(longest, since.restart());
	});
	since.start();
	tick.start(10);
	QTimer::singleShot(50, [&] {
		deed();
		done = true;
	});
	until([&] { return done; }, 60000);
	const qint64 to = longest;
	until([&] { return longest != to || since.elapsed() > 100; }, 200);
	return (double)std::max(longest, since.elapsed()) / 1000.0;
}

struct Unanswered : testing::TestWithParam<const char*> {};

}  // namespace

TEST_P(Unanswered, AnotherOutputIsChosenAtOnce) {
	const QString kind = QString::fromLatin1(GetParam());
	Shelf shelf("app-unanswered");
	LibraryStore library(shelf.db);
	Mute mute;
	Playback playback(&library, shelf.state, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.chooseOutput(kind, mute.id(kind));
	ASSERT_EQ(playback.outputKind(), kind);
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return mute.server.hasPendingConnections(); })) << "Arietta never asked it";
	until([] { return false; }, 300);
	const double still = stood_still([&] { playback.chooseOutput("none", ""); });
	std::printf("    %-8s takes the connection, says nothing: another output chosen, the window stood still for %.2f s\n", GetParam(), still);
	int times = 0;
	until([&] {
		while (mute.server.nextPendingConnection()) ++times;
		return false;
	}, 100);
	std::printf("             (it was asked by %d connections, one after the other)\n", times);
	EXPECT_EQ(playback.outputKind(), "none");
	EXPECT_LT(still, 1.0);
}

// The same way with one that refuses at once: what the choice itself costs.
TEST_P(Unanswered, OneThatRefusesHoldsNothingUp) {
	const QString kind = QString::fromLatin1(GetParam());
	Shelf shelf("app-refused");
	LibraryStore library(shelf.db);
	Mute gone(false);
	Playback playback(&library, shelf.state, nowhere());
	playback.chooseOutput(kind, gone.id(kind));
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	until([] { return false; }, 300);
	const double still = stood_still([&] { playback.chooseOutput("none", ""); });
	std::printf("    %-8s refuses at once: another output chosen, the window stood still for %.2f s\n", GetParam(), still);
	EXPECT_LT(still, 1.0);
}

TEST_P(Unanswered, QuittingDoesNotWaitForIt) {
	const QString kind = QString::fromLatin1(GetParam());
	Shelf shelf("app-unanswered-quit");
	LibraryStore library(shelf.db);
	Mute mute;
	auto playback = std::make_unique<Playback>(&library, shelf.state, nowhere());
	playback->chooseOutput(kind, mute.id(kind));
	playback->playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return mute.server.hasPendingConnections(); })) << "Arietta never asked it";
	// (An endpoint just chosen is looked at beside the player, for three seconds: not what is asked here.)
	until([] { return false; }, kind == QLatin1String("endpoint") ? 3300 : 300);
	QElapsedTimer clock;
	clock.start();
	playback.reset();                              // as run() in main.cpp ends
	std::printf("    %-8s takes the connection, says nothing: quitting took %.2f s\n", GetParam(), (double)clock.elapsed() / 1000.0);
	EXPECT_LT(clock.elapsed(), 1000);
}

INSTANTIATE_TEST_SUITE_P(App, Unanswered, testing::Values("endpoint", "cast", "network", "airplay"), [](const auto& i) { return std::string(i.param); });

// A setting of the output in use makes its session anew the same way.
TEST(App, ASettingOfAnOutputThatDoesNotAnswerIsTakenAtOnce) {
	Shelf shelf("app-unanswered-setting");
	LibraryStore library(shelf.db);
	Mute mute;
	Playback playback(&library, shelf.state, nowhere());
	playback.chooseOutput("airplay", mute.at);
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return mute.server.hasPendingConnections(); }));
	until([] { return false; }, 300);
	const double still = stood_still([&] { playback.setAirplayDelay(1.0); });
	std::printf("    airplay  takes the connection, says nothing: its delay changed, the window stood still for %.2f s\n", still);
	EXPECT_LT(still, 1.0);
}

// A Google Cast device and an AirPlay receiver, each added by its address and played to: the
// stand-ins of the engine's tests, so nothing real is asked.
TEST(App, PlaysToGoogleCastAndAirPlay) {
	Shelf shelf("app-cast-airplay");
	fake::AirPlay receiver;
	const QString airplay_at = QStringLiteral("127.0.0.1:%1").arg(receiver.device().port);
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	const auto row_of = [&](const QString& kind) {
		for (int i = 0; i < playback.outputs()->count(); ++i)
			if (playback.outputs()->value(i, "kind").toString() == kind) return i;
		return -1;
	};
	// An AirPlay receiver: no UPnP player and no Cast device answers there, AirPlay does.
	playback.addPlayer(airplay_at);
	ASSERT_TRUE(until([&] { return playback.message().contains("Found: AirPlay receiver at 127.0.0.1"); }, 20000)) << playback.message().toStdString();
	ASSERT_TRUE(until([&] { return row_of("airplay") >= 0; }));
	EXPECT_EQ(playback.outputs()->value(row_of("airplay"), "outputId").toString(), airplay_at);
	EXPECT_TRUE(playback.outputs()->value(row_of("airplay"), "detail").toString().contains("AirPlay on the network")) << playback.outputs()->value(row_of("airplay"), "detail").toString().toStdString();
	playback.chooseOutput("airplay", airplay_at);
	EXPECT_EQ(playback.outputKind(), "airplay");
	// How long after it is sent the receiver plays it: half a second unless chosen, kept with the output.
	EXPECT_EQ(playback.airplayDelay(), 0.5);
	playback.setAirplayDelay(0.25);
	EXPECT_EQ(playback.airplayDelay(), 0.25);
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("by AirPlay"); }, 8000)) << playback.pathText().toStdString();
	EXPECT_FALSE(playback.bitPerfect());
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 15000));
	size_t heard = 0;
	const std::vector<int16_t> samples = receiver.heard();
	for (const int16_t s : samples) heard += s != 0;
	EXPECT_GT(heard, 44100u);                      // the two short tracks, resampled to 44.1 kHz for it
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
	EXPECT_EQ(receiver.latency(), 11025u);         // a quarter second
#if ARIETTA_HAVE_OPENSSL
	// A Google Cast device.
	fake::Cast cast;
	const QString cast_at = QStringLiteral("127.0.0.1:%1").arg(cast.device().port);
	playback.addPlayer(cast_at);
	ASSERT_TRUE(until([&] { return playback.message().contains("Found: Cast device at 127.0.0.1"); }, 20000)) << playback.message().toStdString();
	ASSERT_TRUE(until([&] { return row_of("cast") >= 0; }));
	EXPECT_TRUE(playback.outputs()->value(row_of("cast"), "detail").toString().contains("Google Cast on the network")) << playback.outputs()->value(row_of("cast"), "detail").toString().toStdString();
	playback.chooseOutput("cast", cast_at);
	EXPECT_EQ(playback.outputKind(), "cast");
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("by Google Cast"); }, 8000)) << playback.pathText().toStdString();
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 15000));
	const std::vector<fake::Renderer::Fetch> fetched = cast.player().fetched();
	ASSERT_FALSE(fetched.empty());
	EXPECT_EQ(fetched.back().kind, "audio/wav");
	EXPECT_TRUE(cast.faults().empty()) << cast.faults()[0];
	playback.setSentAtMost(48);
	EXPECT_EQ(playback.sentAtMost(), 48);
	playback.chooseOutput("airplay", airplay_at);
	EXPECT_EQ(playback.airplayDelay(), 0.25);      // as it was left with that output
	EXPECT_EQ(playback.sentAtMost(), 0);
	playback.chooseOutput("cast", cast_at);
	EXPECT_EQ(playback.sentAtMost(), 48);
	playback.chooseOutput("airplay", airplay_at);
#endif
}

// From a network player to an AirPlay receiver (one device is often both) and back in the middle of a track: it goes on there.
TEST(App, FromANetworkPlayerToAirPlayAndBackWhileItPlays) {
	Shelf shelf("app-network-airplay");
	shelf.put("App Band - App Album (2020)/01 - First.wav", 40);
	shelf.put("App Band - App Album (2020)/02 - Second.wav", 40);
	{
		arietta::Library again(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(again, options);
	}
	fake::Renderer player;
	fake::AirPlay receiver;
	const QString network_at = QString::fromStdString(player.player().description);
	const QString airplay_at = QStringLiteral("127.0.0.1:%1").arg(receiver.device().port);
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const auto on = [&](const QString& kind, const QString& words) {
		return until([&] { return playback.outputKind() == kind && playback.playing() && !playback.paused() && playback.pathText().contains(words); }, 10000);
	};
	const auto moves = [&] {
		const double at = playback.position();
		return until([&] { return playback.position() > at + 0.6; }, 8000);
	};
	playback.chooseOutput("network", network_at);
	playback.playAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.5; }, 10000)) << playback.message().toStdString();
	for (int round = 0; round < 2; ++round) {
		playback.chooseOutput("airplay", airplay_at);
		ASSERT_TRUE(on("airplay", "by AirPlay")) << playback.pathText().toStdString() << " " << playback.message().toStdString();
		EXPECT_TRUE(moves());
		if (round) playback.next();             // left right after a jump, the second time
		playback.chooseOutput("network", network_at);
		ASSERT_TRUE(until([&] { return playback.playing() && player.state() == "PLAYING"; }, 10000)) << playback.message().toStdString();
		EXPECT_TRUE(moves());
	}
	EXPECT_FALSE(playback.message().contains("did not answer")) << playback.message().toStdString();
	EXPECT_TRUE(player.faults().empty()) << player.faults()[0];
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
}

// An endpoint of Arietta's own: added by its address, chosen, refused until paired (with words
// that say how), paired by its figures, and then played to, the way there in the path line and
// the bars lit where the endpoint's own output is exact.
TEST(App, PlaysToAnEndpointOfAriettasOwn) {
	Shelf shelf("app-endpoint");
	auto heard = std::make_shared<fake::State>();
	heard->exact = true;
	heard->caps.name = "DAC beside it";
	heard->caps.rates = {8000, 44100, 48000};       // the test album's rate: nothing to resample
	heard->caps.max_bits = 24;
	heard->caps.channels = 2;
	arietta::endpoint::Server::Options o;
	o.name = "Study";
	o.port = 0;
	o.only_here = true;
	o.keys_file = (shelf.dir / "endpoint-keys").generic_string();
	o.make_output = [heard](std::string*) -> std::unique_ptr<arietta::Output> { return std::make_unique<fake::Output>(heard); };
	arietta::endpoint::Server endpoint(o);
	std::string error;
	ASSERT_TRUE(endpoint.start(&error)) << error;
	const QString at = QStringLiteral("127.0.0.1:%1").arg(endpoint.port());
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	const auto row_of = [&](const QString& kind) {
		for (int i = 0; i < playback.outputs()->count(); ++i)
			if (playback.outputs()->value(i, "kind").toString() == kind) return i;
		return -1;
	};
	// One of an older release is there: that is said, and what to do, not that nothing was found of any kind.
	{
		namespace endpoint_ = arietta::endpoint;
		arietta::net::Listener listener;
		ASSERT_TRUE(listener.listen(0, &error, true)) << error;
		std::thread older([&] {
			arietta::net::Stream s = listener.accept(5000);
			arietta::wire::Writer w;
			w.u16(endpoint_::kVersion - 1);
			w.bytes(endpoint.id().data(), 16);
			w.text("Attic");
			w.bytes(endpoint_::random_nonce().data(), 32);
			endpoint_::send(s, endpoint_::Kind::Challenge, w, 2000);
			s.finish(500);
		});
		playback.addPlayer(QStringLiteral("127.0.0.1:%1").arg(listener.port()));
		EXPECT_TRUE(until([&] { return playback.message().contains("an endpoint of an older release than this Arietta"); }, 5000)) << playback.message().toStdString();
		older.join();
	}
	// Added by its address and not paired: its figures are asked for there and then (`toPair`,
	// the field under the address), naming it; until 2026-12-13 the field was further down the
	// page, for whichever endpoint was in use, and came only once it was chosen.
	playback.addPlayer(at);
	ASSERT_TRUE(until([&] { return playback.message().contains("Found: Study, an endpoint of Arietta's own. Type the six figures it shows"); }, 20000))
	    << playback.message().toStdString();
	EXPECT_EQ(playback.toPair().value("id").toString(), at);
	EXPECT_EQ(playback.toPair().value("name").toString(), "Study");
	ASSERT_TRUE(until([&] { return row_of("endpoint") >= 0; }));
	EXPECT_EQ(playback.outputs()->value(row_of("endpoint"), "outputId").toString(), at);
	EXPECT_TRUE(playback.outputs()->value(row_of("endpoint"), "added").toBool());
	// Wrong figures, before it is chosen: said, and it still waits for them.
	const std::string right = endpoint.figures();
	playback.pairEndpoint(right == "000000" ? "000001" : "000000");
	ASSERT_TRUE(until([&] { return playback.message().contains("Not paired") && !playback.pairing(); }, 10000)) << playback.message().toStdString();
	EXPECT_TRUE(playback.message().contains("not the figures this endpoint shows")) << playback.message().toStdString();
	EXPECT_EQ(playback.toPair().value("id").toString(), at);
	playback.chooseOutput("endpoint", at);
	EXPECT_EQ(playback.outputKind(), "endpoint");
	// Not paired yet: said, nothing played.
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.message().contains("has not been paired with this Arietta yet"); }, 10000)) << playback.message().toStdString();
	EXPECT_TRUE(heard->snapshot().empty());
	EXPECT_EQ(playback.toPair().value("id").toString(), at);
	playback.pairEndpoint(QString::fromStdString(right));
	ASSERT_TRUE(until([&] { return playback.message().contains("Paired with Study: Arietta plays to it from now on"); }, 10000)) << playback.message().toStdString();
	EXPECT_TRUE(playback.toPair().isEmpty());
	EXPECT_TRUE(std::filesystem::exists(shelf.dir / "endpoints"));   // beside the library
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("on Arietta's endpoint \"Study\""); }, 10000)) << playback.pathText().toStdString();
	EXPECT_TRUE(playback.bitPerfect()) << playback.pathText().toStdString() << " / " << playback.exactWhy().toStdString();
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 20000));
	const auto streams = heard->snapshot();
	ASSERT_FALSE(streams.empty());
	size_t bytes = 0;
	for (const auto& s : streams) bytes += s.heard.size();
	EXPECT_EQ(bytes, 40000u);                      // both tracks whole: 2.5 s of 8 kHz in 16 bits
	// Pairing again does nothing but say so (a second connection would take the endpoint over).
	playback.pairEndpoint(QString::fromStdString(endpoint.figures()));
	ASSERT_TRUE(until([&] { return playback.message().contains("paired with Study already"); }, 10000)) << playback.message().toStdString();

	// Another endpoint, added and paired without being chosen: the one in use stays, and the
	// words say where to choose it. Chosen then, it asks for nothing.
	o.name = "Kitchen";
	o.keys_file = (shelf.dir / "kitchen-keys").generic_string();
	arietta::endpoint::Server kitchen(o);
	ASSERT_TRUE(kitchen.start(&error)) << error;
	const QString kitchen_at = QStringLiteral("127.0.0.1:%1").arg(kitchen.port());
	playback.addPlayer(kitchen_at);
	ASSERT_TRUE(until([&] { return playback.toPair().value("id").toString() == kitchen_at; }, 20000)) << playback.message().toStdString();
	EXPECT_EQ(playback.toPair().value("name").toString(), "Kitchen");
	playback.pairEndpoint(QString::fromStdString(kitchen.figures()));
	ASSERT_TRUE(until([&] { return playback.message().contains("Paired with Kitchen. Choose it in the list of outputs"); }, 10000)) << playback.message().toStdString();
	EXPECT_TRUE(playback.toPair().isEmpty());
	EXPECT_EQ(playback.outputKind(), "endpoint");
	playback.chooseOutput("endpoint", kitchen_at);
	until([] { return false; }, 500);   // its look
	EXPECT_TRUE(playback.toPair().isEmpty());
}

// --- Looking an album up -----------------------------------------------------------------------------

namespace {

using arietta::LookupRelease;


}  // namespace

// An album looked up: asked for by its title and artist, the editions found judged by their
// tracks, the names of the best taken track for track, and its front cover kept as the album's.
// How far a scan has got, for the strip every page shows while it runs: unknown (-1) while the
// folders are listed, then the share of the files read, never going back, and unknown again after.
TEST(App, AScanSaysHowFarItHasGot) {
	Shelf shelf("app-scan-progress");
	for (int a = 0; a < 20; ++a)
		for (int t = 1; t <= 15; ++t) shelf.put("Band " + std::to_string(a) + " - Album (2020)/" + std::to_string(t) + " - Song.wav", 0.01);
	LibraryStore library(shelf.db);
	std::vector<double> seen;
	QObject::connect(&library, &LibraryStore::scanChanged, [&] { if (library.scanning()) seen.push_back(library.scanProgress()); });
	library.rescan();
	EXPECT_TRUE(library.scanning());
	EXPECT_EQ(library.scanProgress(), -1);
	library.waitForScan();
	EXPECT_FALSE(library.scanning());
	EXPECT_EQ(library.scanProgress(), -1);
	double last = 0;
	for (const double p : seen) {
		EXPECT_TRUE(p == -1 || (p >= 0 && p <= 1)) << p;
		if (p < 0) continue;
		EXPECT_GE(p, last);
		last = p;
	}
}

TEST(App, MissingPicturesUseOnlyCloseMatchesAndCanBeStopped) {
	Shelf shelf("app-missing-pictures");
	shelf.put("Other Band - Wrong (2020)/01 - Other.wav", 6);
	shelf.put("Same Band - Has Art (2021)/01 - Cover.wav", 3);
	const auto folder = shelf.dir / "music" / "Same Band - Has Art (2021)";
	QFile cover(QString::fromStdString((folder / "cover.png").generic_string()));
	ASSERT_TRUE(cover.open(QIODevice::WriteOnly));
	cover.write(a_picture(8));
	cover.close();
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	ASSERT_EQ(library.missingPictures().size(), 2u);
	FakeCatalogue catalogue;
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?")) return {200, R"({"releases":[{"id":"test","title":"App Album","artist-credit":[{"name":"App Band"}],"track-count":2}]})"};
		if (path.startsWith("/ws/2/release/test?")) return {200, R"({"id":"test","title":"App Album","artist-credit":[{"name":"App Band"}],
			"cover-art-archive":{"front":true},"media":[{"position":1,"tracks":[{"position":1,"title":"First","length":1500},{"position":2,"title":"Second","length":1000}]}]})"};
		if (path == "/caa/release/test/front-1200") return {200, a_picture(8)};
		return {404, {}};
	};
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(20);
	lookup.fetchMissingPictures();
	ASSERT_TRUE(lookup.fetchingPictures());
	lookup.stopPictures();
	until([] { return false; }, 150);
	EXPECT_FALSE(lookup.fetchingPictures());
	EXPECT_EQ(library.missingPictures().size(), 2u);
	EXPECT_EQ(catalogue.asked_for("/caa/"), 0);
	lookup.fetchMissingPictures();
	lookup.clear();   // the individual lookup is independent
	ASSERT_TRUE(until([&] { return !lookup.fetchingPictures(); }, 10000));
	library.waitForScan();
	EXPECT_TRUE(lookup.pictureProgress().contains("1 of 2")) << lookup.pictureProgress().toStdString();
	EXPECT_EQ(catalogue.asked_for("/caa/"), 1);
	ASSERT_EQ(library.missingPictures().size(), 1u);
	EXPECT_EQ(library.lookupAlbum(library.missingPictures().front(), nullptr).title, "Wrong");
}

TEST(App, CatalogueGatewayFailuresAreRetriedAndExplained) {
	Shelf shelf("app-lookup-gateway");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	FakeCatalogue catalogue;
	int attempts = 0;
	catalogue.answer = [&](const QString&) -> std::pair<int, QByteArray> {
		if (++attempts == 2) return {200, R"({"releases":[]})"};
		return {502, "Bad Gateway"};
	};
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(20);
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 5000));
	EXPECT_EQ(attempts, 2);
	EXPECT_FALSE(lookup.failed());
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 5000));
	EXPECT_EQ(attempts, 7);
	EXPECT_TRUE(lookup.failed());
	EXPECT_TRUE(lookup.said().contains("HTTP 502"));
}

// A question the catalogue was too busy for is asked again later; if another lookup has begun by
// then, it is not asked again at all: its answer belonged to what was looked up before, and was
// taken as the new one's (a CD taken out and another put in got the first one's names, and kept
// them).
TEST(App, AQuestionAskedAgainBelongsToItsOwnLookup) {
	Shelf shelf("app-lookup-again");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	FakeCatalogue catalogue;
	const auto edition = [](const char* id, const char* title) {
		return QByteArray(R"json({"count": 1, "releases": [{"id": ")json") + id + R"json(", "score": 100, "title": ")json" + title +
		       R"json(", "track-count": 2, "artist-credit": [{"name": "App Band"}], "media": [{"format": "CD", "track-count": 2}]}]})json";
	};
	const auto tracks = [](const char* id, const char* title) {
		return QByteArray(R"json({"id": ")json") + id + R"json(", "title": ")json" + title + R"json(", "artist-credit": [{"name": "App Band"}],
			"cover-art-archive": {"front": false}, "media": [{"position": 1, "format": "CD", "tracks": [
			{"position": 1, "title": "One", "length": 1500}, {"position": 2, "title": "Two", "length": 1000}]}]})json";
	};
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?") && path.contains("Before")) return {200, edition("ed-before", "Before")};
		if (path.startsWith("/ws/2/release/?") && path.contains("Now")) return {200, edition("ed-now", "Now")};
		if (path.startsWith("/ws/2/release/ed-before?")) return {200, tracks("ed-before", "Before")};
		if (path.startsWith("/ws/2/release/ed-now?")) return {200, tracks("ed-now", "Now")};
		return {404, "nothing"};
	};
	const QString kept = QString::fromStdString((shelf.dir / "passing").generic_string());
	Lookup lookup(&library, kept);
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(250);
	catalogue.busy_first = 1;
	lookup.find(album, "Before", "App Band");
	ASSERT_TRUE(until([&] { return catalogue.asked.size() == 1; }, 5000));
	until([] { return false; }, 60);                                   // its "busy" taken in
	lookup.find(album, "Now", "App Band");
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000)) << lookup.said().toStdString();
	until([] { return false; }, 800);                                  // time for a question asked again
	EXPECT_EQ(catalogue.asked_for("/ws/2/release/?query=release%3A%22Before"), 1);
	const QVariantList editions = lookup.editions();
	ASSERT_EQ(editions.size(), 1);
	EXPECT_EQ(editions[0].toMap().value("id").toString(), "ed-now");
}

// An answer larger than any the lookup takes is let go of as it comes, not held whole first: a
// picture of 64 MiB was read into memory to the end and then thrown away (and an endless one
// would have been held for ever).
// How long the lookup waits after "busy": the catalogue's Retry-After in seconds, but no more than
// ten minutes (a number of seconds times a thousand overflowed an int above 2,147,483 s and came
// out negative: asked again at once, against the service's word).
// The pictures a lookup fetched to show are passing files: those older than a day are taken away
// when it starts (every CD put in and every edition looked at left one, up to 24 MiB, for ever).
// A picture the listener keeps is copied elsewhere; nothing else in the folder is touched.
TEST(App, ALookupTakesAwayThePicturesItFetchedBefore) {
	Shelf shelf("app-lookup-passing");
	LibraryStore library(shelf.db);
	const fs::path passing = shelf.dir / "passing";
	fs::create_directories(passing);
	const auto put = [&](const std::string& name, std::chrono::hours age) {
		std::ofstream(passing / name) << "picture";
		fs::last_write_time(passing / name, fs::file_time_type::clock::now() - age);
	};
	put("looked-up-0123456789abcdef.jpg", std::chrono::hours(49));
	put("looked-up-fedcba9876543210.png", std::chrono::hours(25));
	put("looked-up-1111111111111111.jpg", std::chrono::hours(1));
	put("somebody-elses.jpg", std::chrono::hours(100));
	Lookup lookup(&library, QString::fromStdString(passing.generic_string()));
	EXPECT_FALSE(fs::exists(passing / "looked-up-0123456789abcdef.jpg"));
	EXPECT_FALSE(fs::exists(passing / "looked-up-fedcba9876543210.png"));
	EXPECT_TRUE(fs::exists(passing / "looked-up-1111111111111111.jpg")) << "one that may be on the screen";
	EXPECT_TRUE(fs::exists(passing / "somebody-elses.jpg"));
}

TEST(App, ALookupWaitsAsLongAsTheCatalogueSaysWithinReason) {
	EXPECT_EQ(Lookup::retry_after_ms("2", 1100, 0), 2000);
	EXPECT_EQ(Lookup::retry_after_ms("", 1100, 0), 1100);
	EXPECT_EQ(Lookup::retry_after_ms("0", 1100, 2), 3300);
	EXPECT_EQ(Lookup::retry_after_ms("3000000", 1100, 0), 600000);
	EXPECT_EQ(Lookup::retry_after_ms("3000000", 1100, 4), 3000000);
	EXPECT_EQ(Lookup::retry_after_ms("-5", 1100, 0), 1100);
	EXPECT_EQ(Lookup::retry_after_ms("99999999999999", 1100, 0), 600000);
	EXPECT_EQ(Lookup::retry_after_ms("Wed, 21 Oct 2026 07:28:00 GMT", 1100, 0), 1100);
}

TEST(App, ALookupLetsGoOfAnAnswerTooLargeAsItComes) {
	Shelf shelf("app-lookup-large");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	FakeCatalogue catalogue;
	const QByteArray found = R"json({"releases": [{"id": "ed-right", "score": 100, "title": "App Album", "track-count": 2,
		"artist-credit": [{"name": "App Band"}], "media": [{"format": "CD", "track-count": 2}]}]})json";
	const QByteArray right = R"json({"id": "ed-right", "title": "App Album", "artist-credit": [{"name": "App Band"}], "cover-art-archive": {"front": true},
		"media": [{"position": 1, "tracks": [{"position": 1, "title": "One", "length": 1500}, {"position": 2, "title": "Two", "length": 1000}]}]})json";
	const QByteArray huge(64 << 20, 'x');
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?")) return {200, found};
		if (path.startsWith("/ws/2/release/ed-right?")) return {200, right};
		if (path == "/caa/release/ed-right/front-1200") return {200, huge};
		return {404, "nothing"};
	};
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(50);
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy() && catalogue.asked_for("/caa/release/ed-right/front-1200") == 1; }, 20000)) << lookup.said().toStdString();
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 20000));
	EXPECT_TRUE(lookup.chosen().value("picture").toString().isEmpty());
	ASSERT_TRUE(until([&] { return catalogue.sent.size() >= 3; }, 5000));
	const qint64 taken = catalogue.sent.at(2);
	const qint64 unread = catalogue.sent_to_one_who_reads_nothing("/caa/release/ed-right/front-1200");
	if (unread < 0 || unread > (qint64(40) << 20))
		std::printf("(what was sent says nothing of what was read here: %lld bytes to a reader that read nothing)\n", (long long)unread);
	else
		EXPECT_LT(taken, qint64(40) << 20) << "the whole picture was taken";
}

// A picture that broke off on its way shows its upper part, and was kept as the album's for good.
TEST(App, HalfAPictureIsNoPicture) {
	Shelf shelf("app-lookup-half");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	const auto jpeg = [](int side) {
		QImage image(side, side, QImage::Format_RGB32);
		for (int y = 0; y < side; ++y)
			for (int x = 0; x < side; ++x) image.setPixel(x, y, qRgb((x * 37 + y * 11) % 256, (x * y) % 256, (y * 53) % 256));
		QByteArray bytes;
		QBuffer to(&bytes);
		image.save(&to, "JPG", 90);
		return bytes;
	};
	const QByteArray broken = jpeg(200), whole = jpeg(100);
	ASSERT_FALSE(QImage::fromData(broken.left(broken.size() / 3)).isNull()) << "half of it shows: that is the point";
	FakeCatalogue catalogue;
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?"))
			return {200, R"json({"releases": [{"id": "ed-right", "score": 100, "title": "App Album", "track-count": 2, "artist-credit": [{"name": "App Band"}], "media": [{"format": "CD", "track-count": 2}]}]})json"};
		if (path.startsWith("/ws/2/release/ed-right?"))
			return {200, R"json({"id": "ed-right", "title": "App Album", "artist-credit": [{"name": "App Band"}], "cover-art-archive": {"front": true},
				"media": [{"position": 1, "tracks": [{"position": 1, "title": "One", "length": 1500}, {"position": 2, "title": "Two", "length": 1000}]}]})json"};
		if (path == "/caa/release/ed-right/front-1200") return {200, broken};
		if (path == "/caa/release/ed-right/front") return {200, whole};
		return {404, "nothing"};
	};
	catalogue.only = [](const QString& path, qsizetype size) { return path.endsWith("front-1200") ? size / 3 : size; };
	QLocale::setDefault(QLocale(QLocale::German, QLocale::Austria));
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(20);
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy() && !lookup.chosen().value("picture").toString().isEmpty(); }, 10000)) << lookup.said().toStdString();
	QLocale::setDefault(QLocale(QLocale::English));
	QFile kept(lookup.chosen().value("picture").toString());
	ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
	EXPECT_EQ(kept.readAll(), whole);
	// And nobody is told what language the computer speaks.
	for (const FakeCatalogue::Asked& a : catalogue.asked) EXPECT_EQ(a.language, "en") << a.path.toStdString();
	// The names themselves, half of them: said, not shown.
	catalogue.only = [](const QString&, qsizetype size) { return size / 2; };
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_TRUE(lookup.failed());
}

TEST(App, AnAlbumIsLookedUp) {
	Shelf shelf("app-lookup");
	LibraryStore library(shelf.db);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	const QVariantList own = library.albumNames(album).value("tracks").toList();
	ASSERT_EQ(own.size(), 2);

	FakeCatalogue catalogue;
	const QByteArray picture = a_picture(8);
	const QByteArray found = R"json({"created": "now", "count": 3, "offset": 0, "releases": [
		{"id": "ed-long", "score": 100, "title": "App Album", "status": "Official", "date": "2021", "country": "XE", "track-count": 5,
		 "artist-credit": [{"name": "App Band"}], "release-group": {"id": "rg-1", "primary-type": "Album"}, "media": [{"format": "CD", "track-count": 5}]},
		{"id": "ed-right", "score": 95, "title": "App Album", "status": "Official", "date": "2020-03-01", "country": "DE", "track-count": 2,
		 "artist-credit": [{"name": "App Band"}], "release-group": {"id": "rg-1", "primary-type": "Album"}, "media": [{"format": "CD", "track-count": 2}],
		 "label-info": [{"catalog-number": "MU 1", "label": {"name": "Made Up Records"}}]},
		{"id": "ed-other", "score": 60, "title": "Another Album", "date": "1980", "track-count": 2, "artist-credit": [{"name": "Somebody"}], "media": [{"format": "12\" Vinyl", "track-count": 2}]},
		{"score": 100, "title": "An entry without a name of its own"}, 17, "not an edition"]})json";
	const QByteArray right = R"json({"id": "ed-right", "title": "App Album", "status": "Official", "date": "2020-03-01", "country": "DE",
		"artist-credit": [{"name": "App Band"}], "cover-art-archive": {"front": true, "count": 2},
		"release-group": {"id": "rg-1", "first-release-date": "1999-10-01", "genres": [{"name": "test music", "count": 3}, {"name": "silence", "count": 7}]},
		"label-info": [{"catalog-number": "MU 1", "label": {"name": "Made Up Records"}}],
		"media": [{"position": 1, "format": "CD", "track-count": 2, "tracks": [
			{"position": 1, "number": "1", "title": "The First Song", "length": 1500, "artist-credit": [{"name": "App Band", "joinphrase": " & "}, {"name": "A Guest"}]},
			{"position": 2, "number": "2", "title": "", "length": null, "recording": {"title": "The Second Song", "length": 1000}}]}]})json";
	const QByteArray longer = R"json({"id": "ed-long", "title": "App Album", "date": "2021", "country": "XE", "artist-credit": [{"name": "App Band"}], "cover-art-archive": {"front": false},
		"release-group": {"id": "rg-1"}, "media": [{"position": 1, "format": "CD", "tracks": [
			{"position": 1, "title": "Intro", "length": 30000}, {"position": 2, "title": "First", "length": 1500}, {"position": 3, "title": "Middle", "length": 90000},
			{"position": 4, "title": "Second", "length": 1000}, {"position": 5, "title": "Outro", "length": 20000}]}]})json";
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/release/?")) return {200, found};
		if (path.startsWith("/ws/2/release/ed-right?")) return {200, right};
		if (path.startsWith("/ws/2/release/ed-long?")) return {200, longer};
		if (path == "/caa/release/ed-right/front-1200") return {200, picture};
		return {404, "nothing"};
	};

	const QString kept = QString::fromStdString((shelf.dir / "passing").generic_string());
	Lookup lookup(&library, kept);
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(250);
	// Nothing is asked until the listener asks.
	until([] { return false; }, 150);
	EXPECT_TRUE(catalogue.asked.isEmpty());
	EXPECT_FALSE(lookup.busy());
	EXPECT_TRUE(lookup.editions().isEmpty());

	// The catalogue is busy at first (it often is): asked again, and then it answers.
	catalogue.busy_first = 1;
	lookup.find(album);
	EXPECT_TRUE(lookup.busy());
	EXPECT_TRUE(lookup.said().contains("App Album")) << lookup.said().toStdString();
	ASSERT_TRUE(until([&] { return !lookup.busy() && !lookup.chosen().value("picture").toString().isEmpty(); }, 10000)) << lookup.said().toStdString();
	EXPECT_EQ(lookup.chosen().value("pictureUrl").toUrl(), QUrl::fromLocalFile(lookup.chosen().value("picture").toString()));
	EXPECT_FALSE(lookup.failed());
	// What was sent: the album's title and artist as a question, and that it is Arietta who asks.
	ASSERT_EQ(catalogue.asked.size(), 4);
	EXPECT_EQ(catalogue.asked[0].path, "/ws/2/release/?query=release%3A%22App%20Album%22%20AND%20artist%3A%22App%20Band%22&fmt=json&limit=25");
	EXPECT_TRUE(catalogue.asked[0].agent.startsWith("Arietta/")) << catalogue.asked[0].agent.toStdString();
	EXPECT_EQ(catalogue.asked_for("/ws/2/release/?"), 2);        // once in vain
	// Then the likeliest edition is asked for its tracks (which edition the listener has is told
	// by their lengths). They fit exactly, so no other is asked about; and last its picture.
	EXPECT_EQ(catalogue.asked[2].path, "/ws/2/release/ed-right?inc=recordings+artist-credits+release-groups+labels+genres&fmt=json");
	EXPECT_EQ(catalogue.asked[3].path, "/caa/release/ed-right/front-1200");
	// One question at a time, and no sooner after the one before than the catalogue's rules allow.
	for (int i = 1; i < catalogue.asked.size(); ++i) EXPECT_GE(catalogue.asked[i].at - catalogue.asked[i - 1].at, 230) << i;

	// The editions, the one that fits the listener's two tracks first.
	QVariantList editions = lookup.editions();
	ASSERT_EQ(editions.size(), 3);
	EXPECT_EQ(editions[0].toMap().value("id").toString(), "ed-right");
	EXPECT_TRUE(editions[0].toMap().value("chosen").toBool());
	EXPECT_EQ(editions[0].toMap().value("line").toString(), QString::fromUtf8("2020  \u00b7  DE  \u00b7  CD  \u00b7  Made Up Records"));
	EXPECT_EQ(editions[0].toMap().value("words").toString(), "2 tracks, as yours; lengths within 1 second");
	EXPECT_GT(editions[0].toMap().value("fit").toInt(), editions[1].toMap().value("fit").toInt());
	EXPECT_EQ(editions[1].toMap().value("id").toString(), "ed-long");
	EXPECT_EQ(editions[1].toMap().value("line").toString(), QString::fromUtf8("2021  \u00b7  Europe  \u00b7  CD"));
	EXPECT_EQ(editions[1].toMap().value("words").toString(), "5 tracks (yours has 2)");
	EXPECT_EQ(editions[2].toMap().value("id").toString(), "ed-other");
	// What it says the album is.
	QVariantMap chosen = lookup.chosen();
	EXPECT_EQ(chosen.value("id").toString(), "ed-right");
	EXPECT_EQ(chosen.value("title").toString(), "App Album");
	EXPECT_EQ(chosen.value("artist").toString(), "App Band");
	EXPECT_EQ(chosen.value("year").toString(), "1999");          // of the album's first edition
	EXPECT_EQ(chosen.value("genre").toString(), "Silence; Test Music");
	QVariantList tracks = chosen.value("tracks").toList();
	ASSERT_EQ(tracks.size(), 2);
	EXPECT_EQ(tracks[0].toMap().value("trackId").toLongLong(), own[0].toMap().value("trackId").toLongLong());
	EXPECT_TRUE(tracks[0].toMap().value("found").toBool());
	EXPECT_EQ(tracks[0].toMap().value("number").toInt(), 1);
	EXPECT_EQ(tracks[0].toMap().value("title").toString(), "The First Song");
	EXPECT_EQ(tracks[0].toMap().value("artist").toString(), "App Band; A Guest");         // two artists, as the library takes several
	EXPECT_EQ(tracks[1].toMap().value("title").toString(), "The Second Song");
	EXPECT_EQ(tracks[1].toMap().value("artist").toString(), "App Band");
	// Its front cover, fetched to where passing files go.
	const QString fetched = chosen.value("picture").toString();
	EXPECT_TRUE(fetched.startsWith(kept)) << fetched.toStdString();
	EXPECT_EQ(chosen.value("pictureSize").toString(), QString::fromUtf8("8 \u00d7 8"));
	{
		QFile file(fetched);
		ASSERT_TRUE(file.open(QIODevice::ReadOnly));
		EXPECT_EQ(file.readAll(), picture);
	}
	// Kept: a file beside the library, and the album's picture after the scan.
	EXPECT_EQ(library.coverFileOfAlbum(album), "");
	ASSERT_TRUE(lookup.keepPicture(album));
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && !library.coverFileOfAlbum(album).isEmpty(); }));
	EXPECT_TRUE(library.coverFileOfAlbum(album).startsWith(QString::fromStdString((shelf.dir / "pictures").generic_string()))) << library.coverFileOfAlbum(album).toStdString();
	EXPECT_TRUE(QFile::exists(library.coverFileOfAlbum(album)));

	// Another edition looked at: its tracks are asked for, each of the listener's is the one of its five it is most like, and it has no picture.
	lookup.setPause(0);
	lookup.choose("ed-long");
	ASSERT_TRUE(until([&] { return !lookup.busy() && lookup.chosen().value("id").toString() == "ed-long"; }, 10000));
	chosen = lookup.chosen();
	tracks = chosen.value("tracks").toList();
	ASSERT_EQ(tracks.size(), 2);
	EXPECT_EQ(tracks[0].toMap().value("number").toInt(), 2);
	EXPECT_EQ(tracks[1].toMap().value("number").toInt(), 4);
	EXPECT_EQ(chosen.value("picture").toString(), "");
	EXPECT_FALSE(lookup.pictureComing());
	EXPECT_FALSE(lookup.keepPicture(album));
	EXPECT_EQ(catalogue.asked.last().path, "/caa/release-group/rg-1/front");            // the edition has none of its own: the album's, whatever the edition, at either size (none either)
	EXPECT_EQ(catalogue.asked_for("/caa/release-group/rg-1/"), 2);
	EXPECT_EQ(catalogue.asked_for("/caa/release/ed-long/"), 0);
	EXPECT_EQ(lookup.editions()[1].toMap().value("words").toString(), "5 tracks (yours has 2); lengths within 1 second");
	// One whose tracks the catalogue would not give: said, and the others are still there.
	lookup.choose("ed-other");
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_TRUE(lookup.failed());
	EXPECT_EQ(lookup.editions().size(), 3);
	// Back to the first: nothing needs asking but the picture.
	const int before = catalogue.asked_for("/ws/2/");
	lookup.choose("ed-right");
	ASSERT_TRUE(until([&] { return !lookup.busy() && !lookup.chosen().value("picture").toString().isEmpty(); }, 10000));
	EXPECT_EQ(catalogue.asked_for("/ws/2/"), before);
	lookup.choose("no such edition");
	EXPECT_EQ(lookup.chosen().value("id").toString(), "ed-right");

	// No edition fits exactly: the likeliest are looked at one after the other, and the best of
	// those is settled on, though one that was not looked into might promise more by its title.
	{
		FakeCatalogue many;
		QByteArray listed = R"json({"releases": [)json";
		for (int i = 0; i < 8; ++i)
			listed += QStringLiteral(R"json(%1{"id": "ed-%2", "score": %3, "title": "App Album", "date": "20%4", "track-count": 2, "artist-credit": [{"name": "App Band"}], "media": [{"format": "CD", "track-count": 2}]})json")
			              .arg(i ? "," : "").arg(i).arg(100 - i).arg(10 + i).toUtf8();
		listed += "]}";
		many.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
			if (path.startsWith("/ws/2/release/?")) return {200, listed};
			// Each edition's tracks are a little off the listener's, the fourth least of all.
			for (int i = 0; i < 8; ++i)
				if (path.startsWith(QStringLiteral("/ws/2/release/ed-%1?").arg(i)))
					return {200, QStringLiteral(R"json({"id": "ed-%1", "title": "App Album", "artist-credit": [{"name": "App Band"}], "media": [{"position": 1, "format": "CD", "tracks": [
						{"position": 1, "title": "First", "length": %2}, {"position": 2, "title": "Second", "length": %3}]}], "cover-art-archive": {"front": true}})json").arg(i).arg(i == 3 ? 6500 : 21500 + 1000 * i).arg(1000).toUtf8()};
			// An older picture: the archive has it as it was uploaded, and no copy at the size asked for first.
			if (path == "/caa/release/ed-3/front") return {200, picture};
			if (path == "/caa/release/ed-3/front-1200") return {200, "<html>no such size</html>"};
			return {404, "nothing"};
		};
		Lookup other(&library, kept);
		other.setAddresses(many.address() + "/ws/2", many.address() + "/caa");
		other.setPause(0);
		other.find(album);
		EXPECT_TRUE(other.said().contains("App Album"));
		ASSERT_TRUE(until([&] { return !other.busy() && !other.chosen().isEmpty() && !other.pictureComing(); }, 10000)) << other.said().toStdString();
		EXPECT_EQ(many.asked_for("/ws/2/release/ed-"), 5);          // five of the eight, and not one more
		EXPECT_EQ(other.chosen().value("id").toString(), "ed-3");
		const QVariantList listed_now = other.editions();
		ASSERT_EQ(listed_now.size(), 8);
		EXPECT_EQ(listed_now[0].toMap().value("id").toString(), "ed-3");
		EXPECT_EQ(listed_now[0].toMap().value("words").toString(), "2 tracks, as yours; lengths within 5 seconds");
		EXPECT_TRUE(listed_now[1].toMap().value("words").toString().contains("lengths differ by up to")) << listed_now[1].toMap().value("words").toString().toStdString();
		EXPECT_EQ(listed_now[5].toMap().value("words").toString(), "2 tracks, as yours");          // not looked into
		EXPECT_FALSE(other.chosen().value("picture").toString().isEmpty());                         // found at the second place it was looked for
		EXPECT_EQ(many.asked_for("/caa/release/ed-3/front"), 2);
	}

	// Asked by other words, typed on the page.
	lookup.find(album, "Some \"Other\" Title", " Somebody Else ");
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_TRUE(catalogue.asked_for("/ws/2/release/?query=release%3A%22Some%20%5C%22Other%5C%22%20Title%22%20AND%20artist%3A%22Somebody%20Else%22") == 1) << catalogue.asked.last().path.toStdString();

	// Nothing of that name: said, and no fault.
	catalogue.answer = [&](const QString&) -> std::pair<int, QByteArray> { return {200, R"json({"count": 0, "releases": []})json"}; };
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_FALSE(lookup.failed());
	EXPECT_TRUE(lookup.said().contains("knows no album")) << lookup.said().toStdString();
	EXPECT_TRUE(lookup.editions().isEmpty());
	// An answer that is no answer; a catalogue that stays busy; one that is not there.
	catalogue.answer = [&](const QString&) -> std::pair<int, QByteArray> { return {200, "<html>come back later</html>"}; };
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_TRUE(lookup.failed());
	catalogue.busy_first = 100;
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
	EXPECT_TRUE(lookup.failed());
	EXPECT_TRUE(lookup.said().contains("too busy")) << lookup.said().toStdString();
	catalogue.close();
	lookup.find(album);
	// Under Wine a refused connection is never reported to Qt (as with WSAPoll in net_windows.cpp),
	// so the question ends by its own time limit, 20 s. Windows itself says it after two seconds.
#ifdef _WIN32
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 25000));
#else
	ASSERT_TRUE(until([&] { return !lookup.busy(); }, 10000));
#endif
	EXPECT_TRUE(lookup.failed());
	EXPECT_TRUE(lookup.said().contains("could not be reached")) << lookup.said().toStdString();
	lookup.find(987654);
	EXPECT_TRUE(lookup.failed());
	lookup.clear();
	EXPECT_FALSE(lookup.failed());
	EXPECT_EQ(lookup.said(), "");

	// Whatever shape an entry has, it is read without a fault.
	EXPECT_EQ(release_from(QJsonObject()).id, "");
	const LookupRelease odd = release_from(QJsonDocument::fromJson(R"json({"id": 5, "title": ["x"], "artist-credit": "nobody", "media": [7, {"tracks": "none", "position": "first"}, {"tracks": [3, {"length": "long"}]}],
		"release-group": [], "label-info": {}, "genres": [1, {"name": 2}], "score": "ninety", "track-count": "many"})json").object());
	EXPECT_EQ(odd.title, "");
	EXPECT_EQ(odd.discs, 3);
	EXPECT_EQ(odd.tracklist.size(), 2u);
}

// The same against the real catalogue, for whoever wants to know that it still answers as it
// did: asks the internet, so only when told to (ARIETTA_TEST_ONLINE=1). The album is one whose
// name is no secret; its tracks here are silence of the right lengths.
TEST(App, TheRealCatalogueAnswers) {
	if (qEnvironmentVariable("ARIETTA_TEST_ONLINE").isEmpty()) GTEST_SKIP() << "set ARIETTA_TEST_ONLINE=1 to ask the real catalogue";
	const fs::path dir = test_files::temp_dir() / "app-online";
	fs::remove_all(dir);
	const fs::path folder = dir / "music" / "Miles Davis - Kind of Blue (1959)";
	fs::create_directories(folder);
	const std::pair<const char*, double> tracks[] = {{"01 - so what.wav", 545}, {"02 - freddie freeloader.wav", 576}, {"03 - blue in green.wav", 329}, {"04 - all blues.wav", 693}, {"05 - flamenco sketches.wav", 566}};
	for (const auto& [name, seconds] : tracks) {
		const Bytes wav = test_files::wav(1, 8000, 16, Bytes((size_t)(seconds * 8000) * 2, 0));
		std::FILE* f = std::fopen((folder / name).generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(wav.data(), 1, wav.size(), f);
		std::fclose(f);
	}
	const QString db = QString::fromStdString((dir / "library.db").generic_string());
	{
		arietta::Library made(db.toStdString());
		made.add_root((dir / "music").generic_string());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(made, options);
	}
	LibraryStore library(db);
	ASSERT_EQ(library.albums()->count(), 1);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	Lookup lookup(&library, QString::fromStdString((dir / "passing").generic_string()));
	lookup.find(album);
	ASSERT_TRUE(until([&] { return !lookup.busy() && !lookup.pictureComing(); }, 90000));
	ASSERT_FALSE(lookup.failed()) << lookup.said().toStdString();
	const QVariantList editions = lookup.editions();
	ASSERT_FALSE(editions.isEmpty()) << lookup.said().toStdString();
	std::printf("  %s\n", qPrintable(lookup.said()));
	for (const QVariant& e : editions)
		std::printf("  %3d  %s · %s  |  %s  |  %s\n", e.toMap().value("fit").toInt(), qPrintable(e.toMap().value("title").toString()), qPrintable(e.toMap().value("artist").toString()),
		            qPrintable(e.toMap().value("line").toString()), qPrintable(e.toMap().value("words").toString()));
	const QVariantMap chosen = lookup.chosen();
	std::printf("  looked at: %s by %s, %s, %s; picture %s %s\n", qPrintable(chosen.value("title").toString()), qPrintable(chosen.value("artist").toString()), qPrintable(chosen.value("year").toString()),
	            qPrintable(chosen.value("genre").toString()), qPrintable(chosen.value("pictureSize").toString()), chosen.value("picture").toString().isEmpty() ? "(none)" : "fetched");
	EXPECT_GE(editions[0].toMap().value("fit").toInt(), 80);
	EXPECT_TRUE(editions[0].toMap().value("words").toString().startsWith("5 tracks, as yours")) << editions[0].toMap().value("words").toString().toStdString();
	EXPECT_EQ(chosen.value("title").toString(), "Kind of Blue");
	EXPECT_EQ(chosen.value("artist").toString(), "Miles Davis");
	EXPECT_EQ(chosen.value("year").toString(), "1959");
	const QVariantList named = chosen.value("tracks").toList();
	ASSERT_EQ(named.size(), 5);
	for (const QVariant& t : named) std::printf("    %d  %s  (%s)\n", t.toMap().value("number").toInt(), qPrintable(t.toMap().value("title").toString()), qPrintable(t.toMap().value("artist").toString()));
	EXPECT_EQ(named[0].toMap().value("title").toString(), "So What");
	EXPECT_EQ(named[4].toMap().value("title").toString(), "Flamenco Sketches");
	// Its front cover: a picture, and of a size worth having.
	const QImage picture(chosen.value("picture").toString());
	EXPECT_FALSE(picture.isNull());
	EXPECT_GE(picture.width(), 400);
}

// What is put into the queue is said: the queue itself is on another page, and a button that
// seems to do nothing gets pressed again ("Queue" was pressed on an album's page and
// nothing seemed to happen but a number at the far end of the window).
TEST(App, WhatGoesIntoTheQueueIsSaid) {
	Shelf shelf("app-queue-said");
	const fs::path stray = shelf.dir / "elsewhere" / "Some Singer - Loose Songs" / "07 - Stray.wav";
	fs::create_directories(stray.parent_path());
	fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	library.openAlbum(album);
	const qint64 first = library.albumTracks()->value(0, "trackId").toLongLong();
	EXPECT_EQ(playback.message(), "");
	playback.queueAlbum(album, false);
	EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cApp Album\u201d (2 tracks) added to the end of the queue."));
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	playback.queueTrack(first, true);
	EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cFirst\u201d will play next."));
	playback.queueTrack(first, false);
	EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cFirst\u201d added to the end of the queue."));
	playback.queueAlbum(album, true);
	EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cApp Album\u201d (2 tracks) will play next."));
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 6; }));
	// Nothing there to add: nothing said.
	playback.dismissMessage();
	playback.queueAlbum(987654, false);
	playback.queueTrack(987654, true);
	EXPECT_EQ(playback.message(), "");
	// Music from outside, handed over for the end of the queue (a drop on the window).
	playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))}, 1);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 7; }));
	EXPECT_EQ(playback.message(), QString::fromUtf8("\u201cStray\u201d added to the end of the queue."));
	// It is a notice, not a fault: it goes by itself.
	playback.setNoteTime(60);
	playback.queueTrack(first, false);
	EXPECT_FALSE(playback.message().isEmpty());
	ASSERT_TRUE(until([&] { return playback.message().isEmpty(); }, 2000));
	EXPECT_FALSE(playback.playing());                           // and putting things into the queue starts nothing
}

// What is listened to goes into the library's record, and the page about listening has its
// numbers from there.
TEST(App, WhatIsListenedToIsNoted) {
	Shelf shelf("app-listening");
	shelf.put("App Band - App Album (2020)/03 - Long.wav", 12);
	const fs::path stray = shelf.dir / "elsewhere" / "Some Singer - Loose Songs" / "07 - Stray.wav";
	fs::create_directories(stray.parent_path());
	fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 1; }));
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	int noted = 0;
	QObject::connect(&library, &LibraryStore::listeningChanged, &library, [&] { ++noted; });

	// Nothing yet, and the page says so with nothing.
	QVariantMap n = library.listening(3);
	EXPECT_EQ(n.value("seconds").toDouble(), 0);
	EXPECT_TRUE(n.value("bars").toList().isEmpty());
	EXPECT_TRUE(n.value("recent").toList().isEmpty());
	EXPECT_EQ(n.value("sinceText").toString(), "");
	EXPECT_EQ(n.value("played").toInt(), 0);
	EXPECT_EQ(n.value("all").toInt(), 3);

	// Two tracks to their ends (a second and a half, and a second), and a moment of the third.
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.position() > 0.3; }, 8000));
	playback.stop();
	ASSERT_TRUE(until([&] { return noted == 2 && !playback.playing(); }));
	n = library.listening(0);
	EXPECT_NEAR(n.value("seconds").toDouble(), 2.5, 0.3);
	EXPECT_EQ(n.value("plays").toInt(), 2);
	EXPECT_EQ(n.value("tracks").toInt(), 2);                    // a moment of something is not listening to it
	EXPECT_EQ(n.value("albums").toInt(), 1);
	EXPECT_EQ(n.value("artists").toInt(), 1);
	EXPECT_EQ(n.value("days").toInt(), 1);
	EXPECT_EQ(n.value("timeText").toString(), "under a minute");
	EXPECT_FALSE(n.value("sinceText").toString().isEmpty());
	EXPECT_DOUBLE_EQ(n.value("losslessShare").toDouble(), 1.0);
	EXPECT_EQ(n.value("barsBy").toString(), "days");
	QVariantList bars = n.value("bars").toList();
	ASSERT_EQ(bars.size(), 7);                                   // today and the six days before it
	EXPECT_EQ(bars[0].toMap().value("seconds").toDouble(), 0);
	EXPECT_NEAR(bars[6].toMap().value("seconds").toDouble(), 2.5, 0.3);
	EXPECT_EQ(bars[6].toMap().value("text").toString(), "under a minute");
	const auto sum = [](const QVariantList& values) {
		double all = 0;
		for (const QVariant& v : values) all += v.toDouble();
		return all;
	};
	ASSERT_EQ(n.value("hours").toList().size(), 24);
	ASSERT_EQ(n.value("weekdays").toList().size(), 7);
	EXPECT_NEAR(sum(n.value("hours").toList()), 2.5, 0.3);
	EXPECT_NEAR(sum(n.value("weekdays").toList()), 2.5, 0.3);
	ASSERT_EQ(n.value("artistList").toList().size(), 1);
	EXPECT_EQ(n.value("artistList").toList()[0].toMap().value("name").toString(), "App Band");
	EXPECT_GT(n.value("artistList").toList()[0].toMap().value("id").toLongLong(), 0);
	ASSERT_EQ(n.value("albumList").toList().size(), 1);
	EXPECT_EQ(n.value("albumList").toList()[0].toMap().value("name").toString(), "App Album");
	EXPECT_EQ(n.value("albumList").toList()[0].toMap().value("id").toLongLong(), album);
	ASSERT_EQ(n.value("trackList").toList().size(), 2);
	EXPECT_EQ(n.value("trackList").toList()[0].toMap().value("plays").toInt(), 1);
	QVariantList recent = n.value("recent").toList();
	ASSERT_EQ(recent.size(), 2);
	EXPECT_EQ(recent[0].toMap().value("title").toString(), "Second");      // the latest first
	EXPECT_EQ(recent[1].toMap().value("title").toString(), "First");
	EXPECT_TRUE(recent[0].toMap().value("when").toString().startsWith("today "));
	EXPECT_TRUE(recent[0].toMap().value("counted").toBool());
	EXPECT_TRUE(recent[0].toMap().value("there").toBool());
	EXPECT_EQ(recent[0].toMap().value("albumId").toLongLong(), album);
	EXPECT_EQ(n.value("played").toInt(), 2);
	EXPECT_EQ(n.value("all").toInt(), 3);
	// The other stretches of time: a bar a day for thirty days, a bar a month for twelve months.
	EXPECT_EQ(library.listening(1).value("bars").toList().size(), 30);
	n = library.listening(2);
	EXPECT_EQ(n.value("bars").toList().size(), 12);
	EXPECT_EQ(n.value("barsBy").toString(), "months");
	EXPECT_EQ(n.value("plays").toInt(), 2);

	// Music that is not the library's is listened to as well: under the names it was shown by.
	playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))});
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Stray"; }));
	ASSERT_TRUE(until([&] { return noted == 3 && !playback.playing(); }, 8000));
	n = library.listening(3);
	EXPECT_EQ(n.value("tracks").toInt(), 3);
	EXPECT_EQ(n.value("artists").toInt(), 2);
	EXPECT_EQ(n.value("bars").toList().size(), 1);              // everything there is: one day so far
	recent = n.value("recent").toList();
	ASSERT_EQ(recent.size(), 3);
	EXPECT_EQ(recent[0].toMap().value("title").toString(), "Stray");
	EXPECT_EQ(recent[0].toMap().value("artist").toString(), "Some Singer");
	EXPECT_EQ(recent[0].toMap().value("album").toString(), "Loose Songs");
	EXPECT_FALSE(recent[0].toMap().value("there").toBool());
	EXPECT_EQ(recent[0].toMap().value("albumId").toLongLong(), 0);

	// The listener wants no record kept: nothing more is noted (plays are counted as ever).
	playback.setSetting("history", false);
	playback.playAlbum(album, 1);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Second"; }));
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.position() > 0.2; }, 8000));
	playback.stop();
	ASSERT_TRUE(until([&] {
		arietta::Library check(shelf.db.toStdString());
		arietta::TrackRow t;
		return check.track(library.albumNames(album).value("tracks").toList()[1].toMap().value("trackId").toLongLong(), t) && t.play_count == 2;
	}));
	EXPECT_EQ(noted, 3);
	EXPECT_EQ(library.listening(3).value("plays").toInt(), 3);
	// Forgotten: the record is empty; what the tracks' own counts say is another matter.
	library.forgetListening();
	EXPECT_EQ(noted, 4);
	n = library.listening(3);
	EXPECT_EQ(n.value("seconds").toDouble(), 0);
	EXPECT_TRUE(n.value("recent").toList().isEmpty());
	EXPECT_EQ(n.value("played").toInt(), 2);

	EXPECT_EQ(LibraryStore::lengthText(0), "nothing");
	EXPECT_EQ(LibraryStore::lengthText(20), "under a minute");
	EXPECT_EQ(LibraryStore::lengthText(600), "10 min");
	EXPECT_EQ(LibraryStore::lengthText(3600), "1 h");
	EXPECT_EQ(LibraryStore::lengthText(7500), "2 h 5 min");
	EXPECT_EQ(LibraryStore::lengthText(360000), "100 h");
}

// What the bar above the player says: what went wrong stays until it is acknowledged, what is
// only worth knowing goes by itself (a notice about a conversion once stood there
// long after the conversion had ended).
TEST(App, WhatIsOnlyWorthKnowingGoesByItself) {
	Shelf shelf("app-notices");
	const fs::path profiles = shelf.dir / "downloads" / "Some Headphones";
	fs::create_directories(profiles);
	const auto write = [&](const char* name, const char* content) {
		QFile file(QString::fromStdString((profiles / name).generic_string()));
		EXPECT_TRUE(file.open(QIODevice::WriteOnly));
		file.write(content);
		return QUrl::fromLocalFile(file.fileName());
	};
	const QUrl with_a_stranger = write("Some Headphones ParametricEQ.txt", "Filter 1: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\nFilter 2: ON XX Fc 100 Hz Gain 1 dB Q 1\n");
	const QUrl none = write("notes.txt", "this is not a profile\n");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	playback.setNoteTime(250);
	int changes = 0;
	QObject::connect(&playback, &Playback::messageChanged, [&] { ++changes; });
	// Worth knowing: said, and gone a moment later without anybody's doing.
	ASSERT_TRUE(playback.importEq(with_a_stranger));
	EXPECT_TRUE(playback.message().contains("One line of the profile")) << playback.message().toStdString();
	ASSERT_TRUE(until([&] { return playback.message().isEmpty(); }, 2000));
	EXPECT_EQ(changes, 2);
	// Something that went wrong: it stays ...
	EXPECT_FALSE(playback.importEq(none));
	EXPECT_TRUE(playback.message().contains("no filters")) << playback.message().toStdString();
	QCoreApplication::processEvents(QEventLoop::AllEvents, 600);
	until([] { return false; }, 600);
	EXPECT_TRUE(playback.message().contains("no filters"));
	// ... also when it takes the place of something that would have gone by itself ...
	playback.dismissMessage();
	playback.removeEq("Some Headphones");
	ASSERT_TRUE(playback.importEq(with_a_stranger));
	EXPECT_FALSE(playback.importEq(none));
	until([] { return false; }, 600);
	EXPECT_TRUE(playback.message().contains("no filters"));
	// ... until it is acknowledged.
	playback.dismissMessage();
	EXPECT_EQ(playback.message(), "");
}

// Things about the app itself are kept with the queue, by name.
TEST(App, KeepsItsOwnSettings) {
	Shelf shelf("app-settings");
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		EXPECT_FALSE(playback.setting("notes", false).toBool());
		EXPECT_EQ(playback.setting("nothing", 7).toInt(), 7);
		QStringList told;
		QObject::connect(&playback, &Playback::settingChanged, [&](const QString& name) { told.push_back(name); });
		playback.setSetting("notes", true);
		playback.setSetting("notes", true);                       // nothing new: nothing said
		playback.setSetting("word", "tray");
		EXPECT_EQ(told, (QStringList{"notes", "word"}));
		EXPECT_TRUE(playback.setting("notes", false).toBool());
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	EXPECT_TRUE(playback.setting("notes", false).toBool());
	EXPECT_EQ(playback.setting("word").toString(), "tray");
}

// One Arietta per listener: a second start hands what it was asked for to the one that runs.
// Where the window opens (window_place.h): as it was left, fitted to the screens there are now.
TEST(App, TheWindowOpensAsItWasLeft) {
	const QRect laptop(0, 0, 1366, 728), big(0, 0, 2560, 1400), right_of_it(2560, 0, 1920, 1040);
	// A first start: 1280 by 800 where that fits in nine tenths of the screen, the system places it.
	WindowStart s = window_start({}, {big}, true);
	EXPECT_EQ(s.size, QSize(1280, 800));
	EXPECT_FALSE(s.at);
	EXPECT_FALSE(s.maximized);
	s = window_start({}, {laptop}, true);
	EXPECT_EQ(s.size, QSize(1229, 655));
	s = window_start({}, {QRect(0, 0, 1093, 590)}, true);      // 1366 by 768 at 125 %, less the task bar
	EXPECT_EQ(s.size, QSize(983, 560));                         // never below the least size
	// As it was left: its size, its place, maximized or not.
	s = window_start(window_kept(QRect(100, 80, 1500, 900), true, true), {big}, true);
	EXPECT_EQ(s.size, QSize(1500, 900));
	ASSERT_TRUE(s.at);
	EXPECT_EQ(*s.at, QPoint(100, 80));
	EXPECT_TRUE(s.maximized);
	// On the second screen while it is there; moved in where it would stick out.
	s = window_start(window_kept(QRect(3000, 100, 1200, 800), true, false), {big, right_of_it}, true);
	EXPECT_EQ(*s.at, QPoint(3000, 100));
	s = window_start(window_kept(QRect(3700, 500, 1200, 800), true, false), {big, right_of_it}, true);
	ASSERT_TRUE(s.at);
	EXPECT_EQ(*s.at, QPoint(2560 + 1920 - 1200, 1040 - 800));
	// That screen gone: the size fitted to the one there is, the place left to the system.
	s = window_start(window_kept(QRect(3000, 100, 1800, 1000), true, false), {laptop}, true);
	EXPECT_FALSE(s.at);
	EXPECT_EQ(s.size, QSize(1366, 728));
	// Where a program may not place its windows (Wayland), or the place was never known: the size alone.
	s = window_start(window_kept(QRect(100, 80, 1500, 900), true, false), {big}, false);
	EXPECT_FALSE(s.at);
	EXPECT_EQ(s.size, QSize(1500, 900));
	s = window_start(window_kept(QRect(0, 0, 1500, 900), false, true), {big}, true);
	EXPECT_FALSE(s.at);
	EXPECT_TRUE(s.maximized);
	// No screen known (a picture drawn offscreen): as asked.
	EXPECT_EQ(window_start({}, {}, true).size, QSize(1280, 800));
}

// What an Arietta before 0.2 kept in the user's folder on Windows (the folders of Linux there)
// is moved beside the library once: the state and the queue, the copies of pictures; what is
// there already is left as it is, and the folders left empty go.
TEST(App, WhatAnOlderAriettaKeptInTheUsersFolderIsBroughtAlong) {
	const fs::path dir = test_files::temp_dir() / "app-older-folders";
	fs::remove_all(dir);
	const auto put = [](const fs::path& file, const std::string& text) {
		fs::create_directories(file.parent_path());
		std::ofstream(file) << text;
	};
	const auto read = [](const fs::path& file) {
		std::ifstream in(file);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const fs::path home = dir / "home", local = dir / "local" / "Arietta";
	put(home / ".local" / "state" / "arietta" / "session.json", "{\"old\": 1}");
	put(home / ".local" / "state" / "arietta" / "session.json.queue", "queue");
	put(home / ".local" / "share" / "something-else" / "file", "not ours");
	put(home / ".cache" / "arietta" / "covers" / "a.jpg", "picture");
	const QString state = QString::fromStdString((local / "session.json").generic_string());
	const QString cache = QString::fromStdString((local / "cache").generic_string());
	const QString said = bring_along_older_folders(QString::fromStdString(home.generic_string()), state, cache);
	EXPECT_TRUE(said.contains("the queue and the settings were moved")) << said.toStdString();
	EXPECT_TRUE(said.contains("the copies of pictures were moved")) << said.toStdString();
	EXPECT_EQ(read(local / "session.json"), "{\"old\": 1}");
	EXPECT_EQ(read(local / "session.json.queue"), "queue");
	EXPECT_EQ(read(local / "cache" / "covers" / "a.jpg"), "picture");
	EXPECT_FALSE(fs::exists(home / ".local" / "state"));
	EXPECT_FALSE(fs::exists(home / ".cache"));
	EXPECT_TRUE(fs::exists(home / ".local" / "share" / "something-else" / "file"));   // not Arietta's: left
	// Once only: an old folder that comes again later (an old Arietta started once more) does not
	// take the place of what is kept now.
	put(home / ".local" / "state" / "arietta" / "session.json", "{\"older\": 1}");
	EXPECT_TRUE(bring_along_older_folders(QString::fromStdString(home.generic_string()), state, cache).isEmpty());
	EXPECT_EQ(read(local / "session.json"), "{\"old\": 1}");
	EXPECT_TRUE(fs::exists(home / ".local" / "state" / "arietta" / "session.json"));
	// Where they are kept by default.
	const QByteArray state_before = qgetenv("XDG_STATE_HOME"), cache_before = qgetenv("XDG_CACHE_HOME");
	qputenv("XDG_STATE_HOME", "/somewhere/state");
	qputenv("XDG_CACHE_HOME", "/somewhere/cache");
	EXPECT_EQ(default_state_file(), "/somewhere/state/arietta/session.json");
	EXPECT_EQ(cache_folder(), "/somewhere/cache/arietta");
	qunsetenv("XDG_STATE_HOME");
	qunsetenv("XDG_CACHE_HOME");
#ifdef _WIN32
	EXPECT_EQ(default_state_file(), QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA")) + "/Arietta/session.json");
	EXPECT_EQ(cache_folder(), QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA")) + "/Arietta/cache");
#else
	EXPECT_EQ(default_state_file(), QDir::homePath() + "/.local/state/arietta/session.json");
	EXPECT_EQ(cache_folder(), QDir::homePath() + "/.cache/arietta");
#endif
	if (!state_before.isNull()) qputenv("XDG_STATE_HOME", state_before);
	if (!cache_before.isNull()) qputenv("XDG_CACHE_HOME", cache_before);
}

// Files opened together in a file manager that starts the program once for each (Explorer):
// each start hands one file over with "together", and what comes within half a second of the
// last is taken as one, in the order of the names (numbers as numbers), whatever order the
// starts came in. Played one by one, the last would have taken the others' place.
TEST(App, FilesOpenedTogetherAreTakenAsOne) {
	Shelf shelf("app-together");
	const fs::path folder = shelf.dir / "elsewhere" / "Some Singer - Loose Songs";
	fs::create_directories(folder);
	const fs::path some = shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav";
	for (const char* name : {"1 - Alpha.wav", "2 - Beta.wav", "10 - Gamma.wav", "3 - Delta.wav", "4 - Epsilon.wav"}) fs::copy_file(some, folder / name);
	const auto path = [&](const char* name) { return QString::fromStdString((folder / name).generic_string()); };
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	int shown = 0;
	const RemoteDoors doors{[&](const QString&) { ++shown; }, [] {}, QString()};
	const auto open = [&](const char* name, int how) {
		carry_out(playback, {{"do", "open"}, {"paths", QJsonArray{path(name)}}, {"how", how}, {"together", true}}, doors);
		QElapsedTimer clock;
		clock.start();
		while (clock.elapsed() < 120) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
	};
	const auto titles = [&] {
		QStringList all;
		for (int i = 0; i < playback.queue()->count(); ++i) all.push_back(playback.queue()->value(i, "title").toString());
		return all;
	};
	open("10 - Gamma.wav", 0);
	open("4 - Epsilon.wav", 1);                                   // another group: to the queue's end
	open("1 - Alpha.wav", 0);
	open("2 - Beta.wav", 0);
	open("3 - Delta.wav", 1);
	EXPECT_EQ(shown, 3);                                          // the window comes forward for music to be heard now
	EXPECT_FALSE(playback.playing());                             // nothing yet: more may come
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 5 && playback.playing(); }));
	EXPECT_EQ(titles(), (QStringList{"Alpha", "Beta", "Gamma", "Delta", "Epsilon"}));
	EXPECT_EQ(playback.title(), "Alpha");
	// Without "together", each is taken by itself, as before: the last one played takes the place of the others.
	carry_out(playback, {{"do", "open"}, {"paths", QJsonArray{path("2 - Beta.wav")}}, {"how", 0}}, doors);
	carry_out(playback, {{"do", "open"}, {"paths", QJsonArray{path("1 - Alpha.wav")}}, {"how", 0}}, doors);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 1 && playback.title() == "Alpha"; }));
	playback.stop();
}

// A start that comes while the last Arietta ends (it may wait up to two seconds for a server to take
// the last play, and goes round in a loop of events for that) is not answered by it any more: it
// waits until that one has gone and is the one itself. Answered, a file opened then was lost.
TEST(App, AStartWhileTheLastOneEndsWaitsForItsPlace) {
	const fs::path run = test_files::temp_dir() / "app-ending";
	fs::remove_all(run);
	fs::create_directories(run);
	fs::permissions(run, fs::perms::owner_all);
#ifdef _WIN32
	const char* const place = "TMP";      // (as in the test below)
#else
	const char* const place = "XDG_RUNTIME_DIR";
#endif
	const QByteArray before = qgetenv(place);
	qputenv(place, QByteArray::fromStdString(run.generic_string()));
	const QString state = QString::fromStdString((run / "state.json").generic_string());
	{
		auto ending = std::make_unique<Instance>(state);
		ASSERT_TRUE(ending->claim());
		int answered = 0;
		ASSERT_TRUE(ending->serve([&](const QJsonObject&) { return QJsonObject{{"ok", ++answered > 0}}; }));
		ending->stopServing();
		EXPECT_FALSE(Instance(state).claim());             // its queue is not another's yet
		Instance next(state);
		Instance::Outcome came = Instance::Outcome::Failed;
		QJsonObject answer;
		std::unique_ptr<QThread> asking(QThread::create([&] { came = next.hand_over({{"do", "open"}}, &answer); }));
		asking->start();
		EXPECT_FALSE(until([&] { return asking->isFinished(); }, 700));
		ending.reset();
		EXPECT_TRUE(until([&] { return asking->isFinished(); }, 8000));
		asking->wait();
		EXPECT_EQ(came, Instance::Outcome::Became);
		EXPECT_EQ(answered, 0);
		EXPECT_TRUE(next.serve([](const QJsonObject&) { return QJsonObject{{"ok", true}}; }));
	}
	before.isNull() ? qunsetenv(place) : qputenv(place, before);
}

TEST(App, ASecondStartHandsOverToTheOneThatRuns) {
	Shelf shelf("app-instance");
	// The lock and the socket lie where the system keeps such things for a user's programs: here, in a folder of the test's own.
	const fs::path run = shelf.dir / "run";
	fs::create_directories(run);
	fs::permissions(run, fs::perms::owner_all);
	const QByteArray run_before = qgetenv("XDG_RUNTIME_DIR");
	qputenv("XDG_RUNTIME_DIR", QByteArray::fromStdString(run.generic_string()));
#ifdef _WIN32
	// There the locks lie in the user's folder for passing things, and a socket is a pipe, not a file.
	const QByteArray tmp_before = qgetenv("TMP");
	qputenv("TMP", QByteArray::fromStdString(run.generic_string()));
	const qsizetype sockets = 0;
#else
	const qsizetype sockets = 1;
#endif
	const fs::path stray = shelf.dir / "elsewhere" / "Some Singer - Loose Songs" / "07 - Stray.wav";
	fs::create_directories(stray.parent_path());
	fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		Instance first(shelf.state);
		ASSERT_TRUE(first.claim());
		Instance second(shelf.state);
		EXPECT_FALSE(second.claim());                             // the same file for the queue: the same Arietta
		Instance other(shelf.state + ".other");
		EXPECT_TRUE(other.claim());                               // another file: a player of its own
		QString shown;
		bool quit = false;
		const RemoteDoors doors{[&](const QString& token) { shown = token.isEmpty() ? QStringLiteral("(no token)") : token; }, [&] { quit = true; }, QStringLiteral("1000:5")};
		ASSERT_TRUE(first.serve([&](const QJsonObject& request) { return carry_out(playback, request, doors); }));
		// Asked from another thread, as another program would; answered here.
		const auto ask = [&](const QJsonObject& request) {
			QJsonObject answer;
			QString error;
			bool came = false;
			std::unique_ptr<QThread> asking(QThread::create([&] { came = Instance::ask(shelf.state, request, &answer, &error, 5000); }));
			asking->start();
			EXPECT_TRUE(until([&] { return asking->isFinished(); }, 8000));
			asking->wait();
			EXPECT_TRUE(came) << error.toStdString();
			return answer;
		};
		QJsonObject a = ask({{"do", "what"}});
		EXPECT_TRUE(a.value("ok").toBool());
		EXPECT_FALSE(a.value("playing").toBool());
		EXPECT_EQ(describe_what(a), "Nothing plays.\n");
		// A start of the same program says so, and nothing is made of it; a start of another one
		// (Arietta was built or installed anew while this one ran) is told that the old one is
		// what runs, and so is the listener, in the window.
		a = ask({{"do", "what"}, {"program", "1000:5"}});
		EXPECT_FALSE(a.value("other").toBool());
		EXPECT_TRUE(playback.message().isEmpty()) << playback.message().toStdString();
		a = ask({{"do", "what"}, {"program", "1200:9"}});
		EXPECT_TRUE(a.value("ok").toBool());
		EXPECT_TRUE(a.value("other").toBool());
		EXPECT_TRUE(playback.message().contains("this one is still the old one. Quit it (Ctrl+Q) and start Arietta again")) << playback.message().toStdString();
		playback.dismissMessage();
		EXPECT_FALSE(program_mark().isEmpty());
		// A file to play now: the window comes forward with it, with the proof that the listener asked.
		a = ask({{"do", "open"}, {"paths", QJsonArray{QString::fromStdString(stray.generic_string())}}, {"how", 0}, {"token", "proof-1"}});
		EXPECT_TRUE(a.value("ok").toBool());
		EXPECT_EQ(shown, "proof-1");
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Stray"; }));
		a = ask({{"do", "what"}});
		EXPECT_TRUE(a.value("playing").toBool());
		EXPECT_EQ(a.value("title").toString(), "Stray");
		EXPECT_EQ(a.value("artist").toString(), "Some Singer");
		EXPECT_EQ(a.value("queue").toInt(), 1);
		EXPECT_TRUE(describe_what(a).startsWith("Playing: Stray\n  Some Singer · Loose Songs\n")) << describe_what(a).toStdString();
		// To the queue's end: nothing comes forward, what plays goes on.
		shown.clear();
		ask({{"do", "open"}, {"paths", QJsonArray{QString::fromStdString((shelf.dir / "music").generic_string())}}, {"how", 1}});
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 3; }));
		EXPECT_EQ(shown, "");
		EXPECT_EQ(playback.title(), "Stray");
		ask({{"do", "pause"}});
		ASSERT_TRUE(until([&] { return playback.paused(); }));
		ask({{"do", "pause"}});                                   // paused already: stays so
		ask({{"do", "play"}});
		ASSERT_TRUE(until([&] { return !playback.paused(); }));
		ask({{"do", "play-pause"}});
		ASSERT_TRUE(until([&] { return playback.paused(); }));
		ask({{"do", "next"}});
		ASSERT_TRUE(until([&] { return playback.title() == "First"; }));
		// The queue, and what plays in it.
		a = ask({{"do", "queue"}});
		EXPECT_EQ(a.value("entries").toArray().size(), 3);
		EXPECT_EQ(a.value("index").toInt(), 1);
		const QString lines = describe_queue(a);
		EXPECT_TRUE(lines.startsWith("  1. Stray \u00b7 Some Singer \u00b7 Loose Songs (")) << lines.toStdString();
		EXPECT_TRUE(lines.contains("\n\u25b6 2. First \u00b7 App Band \u00b7 App Album (")) << lines.toStdString();
		// A jump from where it is, and to a place; what is no place is said.
		ask({{"do", "seek"}, {"to", "+1"}});
		ASSERT_TRUE(until([&] { return std::fabs(playback.position() - 1.0) < 0.01; })) << playback.position();
		ask({{"do", "seek"}, {"to", "0:00.5"}});
		ASSERT_TRUE(until([&] { return std::fabs(playback.position() - 0.5) < 0.01; })) << playback.position();
		a = ask({{"do", "seek"}, {"to", "soon"}});
		EXPECT_FALSE(a.value("ok").toBool());
		EXPECT_TRUE(a.value("error").toString().contains("is no place")) << a.value("error").toString().toStdString();
		// The volume, as the keys turn it, or to a level.
		ask({{"do", "volume"}, {"to", "-12"}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -12.0; }));
		ask({{"do", "volume"}, {"to", "up"}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -9.0; }));
		ask({{"do", "volume"}, {"to", "down"}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -12.0; }));
		ask({{"do", "volume"}, {"to", "mute"}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() <= -100.0; }));
		ask({{"do", "volume"}, {"to", "mute"}});
		ASSERT_TRUE(until([&] { return playback.volumeDb() == -12.0; }));
		EXPECT_FALSE(ask({{"do", "volume"}, {"to", "6"}}).value("ok").toBool());   // nothing louder than full
		// A rating of what plays, in the library.
		ask({{"do", "rate"}, {"marks", 4}});
		EXPECT_EQ(library.ratingOf(playback.trackId()), 8);
		EXPECT_FALSE(ask({{"do", "rate"}, {"marks", 9}}).value("ok").toBool());
		// Shuffling and repeating.
		ask({{"do", "shuffle"}, {"to", "albums"}});
		ASSERT_TRUE(until([&] { return playback.shuffleMode() == 2; }));
		ask({{"do", "shuffle"}, {"to", "off"}});
		ASSERT_TRUE(until([&] { return playback.shuffleMode() == 0; }));
		ask({{"do", "repeat"}, {"to", "track"}});
		ASSERT_TRUE(until([&] { return playback.repeat() == 2; }));
		ask({{"do", "repeat"}, {"to", "off"}});
		ASSERT_TRUE(until([&] { return playback.repeat() == 0; }));
		EXPECT_FALSE(ask({{"do", "shuffle"}, {"to", "sideways"}}).value("ok").toBool());
		// The speed of what plays.
		if (arietta::speed_available()) {
			ask({{"do", "speed"}, {"to", "1.5"}});
			ASSERT_TRUE(until([&] { return playback.speed() == 1.5; }));
			ask({{"do", "speed"}, {"to", "faster"}});
			ASSERT_TRUE(until([&] { return playback.speed() == 1.6; }));
			ask({{"do", "speed"}, {"to", "as-recorded"}});
			ASSERT_TRUE(until([&] { return !playback.speedOn(); }));
			EXPECT_FALSE(ask({{"do", "speed"}, {"to", "9"}}).value("ok").toBool());
		}
		ask({{"do", "show"}});
		EXPECT_EQ(shown, "(no token)");
		ask({{"do", "stop"}});
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		a = ask({{"do", "dance"}});
		EXPECT_FALSE(a.value("ok").toBool());
		EXPECT_TRUE(a.value("error").toString().contains("dance"));
		EXPECT_FALSE(quit);
		ask({{"do", "quit"}});
		EXPECT_TRUE(quit);
		// One that holds the lock and does not answer (it hangs, or is still starting): said, after the time given.
		QString error;
		QElapsedTimer clock;
		clock.start();
		EXPECT_FALSE(Instance::ask(shelf.state + ".other", {{"do", "what"}}, nullptr, &error, 400));
		EXPECT_TRUE(error.contains("does not answer")) << error.toStdString();
		EXPECT_GE(clock.elapsed(), 350);
		EXPECT_EQ(QDir(QString::fromStdString(run.generic_string())).entryList(QDir::Files | QDir::System).size(), 2 + sockets);      // two locks, one socket
	}
	// Gone: its place is free again, and nothing of it is left lying.
	EXPECT_EQ(QDir(QString::fromStdString(run.generic_string())).entryList(QDir::Files | QDir::System).size(), 0);
	{
		Instance again(shelf.state);
		EXPECT_TRUE(again.claim());
	}

	// A start that finds the place taken does not know who took it: the Arietta that runs, one
	// that is still starting, or another start that only looked and is about to leave.
	const QJsonObject request{{"do", "what"}};
	const auto hand_over_while = [&](Instance& second, int ms, const std::function<void()>& meanwhile) {
		Instance::Outcome outcome = Instance::Outcome::Failed;
		QJsonObject answer;
		QString error;
		std::unique_ptr<QThread> asking(QThread::create([&] { outcome = second.hand_over(request, &answer, &error, ms); }));
		asking->start();
		until([] { return false; }, 300);
		meanwhile();
		EXPECT_TRUE(until([&] { return asking->isFinished(); }, 8000));
		asking->wait();
		return std::tuple(outcome, answer, error);
	};
	{
		// One that is starting: it listens a moment later, and gets the request then.
		Instance starting(shelf.state), second(shelf.state);
		ASSERT_TRUE(starting.claim());
		ASSERT_FALSE(second.claim());
		int asked = 0;
		const auto [outcome, answer, error] = hand_over_while(second, 5000, [&] {
			EXPECT_TRUE(starting.serve([&](const QJsonObject&) {
				++asked;
				return QJsonObject{{"ok", true}, {"title", "late but there"}};
			}));
		});
		EXPECT_EQ(outcome, Instance::Outcome::Answered) << error.toStdString();
		EXPECT_EQ(answer.value("title").toString(), "late but there");
		EXPECT_EQ(asked, 1);
	}
	{
		// One that only looked, and leaves: the second start takes the place itself, and nobody was asked anything.
		auto looker = std::make_unique<Instance>(shelf.state);
		Instance second(shelf.state);
		ASSERT_TRUE(looker->claim());
		ASSERT_FALSE(second.claim());
		const auto [outcome, answer, error] = hand_over_while(second, 5000, [&] { looker.reset(); });
		EXPECT_EQ(outcome, Instance::Outcome::Became);
		Instance third(shelf.state);
		EXPECT_FALSE(third.claim());                              // the second one holds it now
	}
	{
		// One that neither listens nor leaves: said, after the time given.
		Instance stuck(shelf.state), second(shelf.state);
		ASSERT_TRUE(stuck.claim());
		const auto [outcome, answer, error] = hand_over_while(second, 700, [] {});
		EXPECT_EQ(outcome, Instance::Outcome::Failed);
		EXPECT_TRUE(error.contains("does not answer")) << error.toStdString();
	}
#ifdef _WIN32
	if (tmp_before.isEmpty()) qunsetenv("TMP");
	else qputenv("TMP", tmp_before);
#endif
	if (run_before.isEmpty()) qunsetenv("XDG_RUNTIME_DIR");
	else qputenv("XDG_RUNTIME_DIR", run_before);
}

#if ARIETTA_HAVE_QTDBUS
namespace {

// A session bus of the test's own on which a call starts nothing. `dbus-daemon --session` reads
// the system's service files and starts whatever service a call names, with the surroundings of
// whoever runs the tests: a call to the file managers' interface on such a bus opened the
// desktop's file manager on the screen of the computer the tests ran on (2026-12-09). This one's
// configuration names no place for services, so a call to a name nobody holds is refused at once.
// `address` is empty where there is no dbus-daemon.
struct QuietBus {
	QTemporaryDir dir;
	QProcess process;
	QString address;
	QuietBus() {
		const QString daemon = QStandardPaths::findExecutable("dbus-daemon");
		if (daemon.isEmpty() || !dir.isValid()) return;
		const QString config = dir.filePath("bus.conf");
		QFile file(config);
		if (!file.open(QIODevice::WriteOnly)) return;
		file.write("<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\"\n"
		           " \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
		           "<busconfig><type>session</type><listen>unix:dir=" + dir.path().toUtf8() + "</listen><auth>EXTERNAL</auth>\n"
		           "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy>"
		           "</busconfig>\n");
		file.close();
		process.start(daemon, {"--config-file=" + config, "--nofork", "--print-address"});
		if (process.waitForStarted() && process.waitForReadyRead(5000)) address = QString::fromUtf8(process.readLine()).trimmed();
	}
	~QuietBus() {
		process.terminate();
		process.waitForFinished(3000);
	}
};

}  // namespace

namespace {

// The desktop's notification service, played by the test on a session bus of the test's own.
class FakeNotes : public QDBusVirtualObject {
public:
	struct Note {
		QString app, icon, summary, body;
		uint replaces = 0;
		QVariantMap hints;
		int ms = 0;
	};
	QList<Note> notes;
	bool markup = true;
	uint next_id = 41;
	QString introspect(const QString&) const override { return {}; }
	bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
		if (message.interface() != "org.freedesktop.Notifications") return false;
		if (message.member() == "GetCapabilities") {
			connection.send(message.createReply(QVariant(markup ? QStringList{"body", "body-markup"} : QStringList{"body"})));
			return true;
		}
		if (message.member() == "Notify" && message.arguments().size() == 8) {
			const QVariantList in = message.arguments();
			Note note;
			note.app = in[0].toString();
			note.replaces = in[1].toUInt();
			note.icon = in[2].toString();
			note.summary = in[3].toString();
			note.body = in[4].toString();
			note.hints = qdbus_cast<QVariantMap>(in[6]);
			note.ms = in[7].toInt();
			notes.push_back(note);
			connection.send(message.createReply(QVariant::fromValue<uint>(next_id++)));
			return true;
		}
		return false;
	}
};

}  // namespace

namespace {
// What a desktop offers against going to sleep, played by the test: KDE's way, GNOME's or the portal's.
class FakeDesktopsSleep : public QDBusVirtualObject {
public:
	QStringList asked;                 // each request in the order it came
	QSet<QString> held;                // what is not let go of
	uint next = 70;
	int late_ms = 0;
	QString introspect(const QString&) const override { return {}; }
	bool handleMessage(const QDBusMessage& m, const QDBusConnection& c) override {
		const QVariantList a = m.arguments();
		if (m.member() == "Inhibit") {
			const QString key = QString::number(++next);
			QVariant back = next;
			if (m.interface() == "org.freedesktop.PowerManagement.Inhibit" && m.signature() == "ss") asked << "power " + a[0].toString() + " " + a[1].toString();
			else if (m.interface() == "org.gnome.SessionManager" && m.signature() == "susu") asked << QString("session %1 %2 %3").arg(a[0].toString(), a[2].toString()).arg(a[3].toUInt());
			else if (m.interface() == "org.freedesktop.portal.Inhibit" && m.signature() == "sua{sv}") {
				asked << QString("portal %1").arg(a[1].toUInt());
				back = QVariant::fromValue(QDBusObjectPath("/org/freedesktop/portal/desktop/request/" + key));
			} else return false;
			held << key;
			if (late_ms) QTimer::singleShot(late_ms, this, [c, r = m.createReply(back)] { c.send(r); });
			else c.send(m.createReply(back));
			return true;
		}
		const bool request = m.interface() == "org.freedesktop.portal.Request" && m.member() == "Close";
		if (!request && m.member() != "UnInhibit" && m.member() != "Uninhibit") return false;
		if (!request && (m.member() == "UnInhibit") != (m.interface() == "org.freedesktop.PowerManagement.Inhibit")) return false;
		held.remove(request ? m.path().section('/', -1) : QString::number(a[0].toUInt()));
		c.send(m.createReply());
		return true;
	}
};
}  // namespace

// Each desktop is asked in its own way, about sleep alone, and let go of whatever it held.
TEST(App, EachDesktopIsAskedNotToGoToSleep) {
	QuietBus bus;
	if (bus.address.isEmpty()) GTEST_SKIP() << "no dbus-daemon to make a session bus of the test's own";
	struct Case {
		const char *service, *path, *asked;
		bool flatpak;
	};
	const QString id = ARIETTA_APP_ID;
	const Case cases[] = {{"org.freedesktop.PowerManagement", "/org/freedesktop/PowerManagement", "power %1 Why", false},
	                      {"org.gnome.SessionManager", "/org/gnome/SessionManager", "session %1 Why 4", false},
	                      {"org.freedesktop.portal.Desktop", "/org/freedesktop/portal", "portal 4", false},
	                      {"org.freedesktop.portal.Desktop", "/org/freedesktop/portal", "portal 4", true}};
	int n = 0;
	for (const Case& it : cases) {
		SCOPED_TRACE(it.asked);
		const QString a = QString("desk-sleep-%1").arg(n), b = QString("ours-sleep-%1").arg(n), other = QString("other-sleep-%1").arg(n);
		++n;
		{
			QDBusConnection desk = QDBusConnection::connectToBus(bus.address, a);
			QDBusConnection ours = QDBusConnection::connectToBus(bus.address, b);
			ASSERT_TRUE(desk.isConnected() && ours.isConnected());
			FakeDesktopsSleep service;
			ASSERT_TRUE(desk.registerVirtualObject(it.path, &service, QDBusConnection::SubPath));
			ASSERT_TRUE(desk.registerService(it.service));
			const QString asked = QString(it.asked).contains("%1") ? QString(it.asked).arg(id) : QString(it.asked);
			AwakeOnTheBus hold(ours, it.flatpak);
			hold.hold("Why");
			ASSERT_TRUE(until([&] { return service.held.size() == 1; }));
			EXPECT_EQ(service.asked, QStringList{asked});
			QTest::qWait(50);
			hold.release();
			EXPECT_TRUE(until([&] { return service.held.isEmpty(); }));

			// Let go of before the desktop has answered: its answer is let go of when it comes.
			service.late_ms = 80;
			hold.hold("Why");
			ASSERT_TRUE(until([&] { return service.asked.size() == 2; }));
			hold.release();
			EXPECT_TRUE(until([&] { return service.held.isEmpty(); }));
			service.late_ms = 0;

			// The desktop's service begins anew and has forgotten: it is asked again.
			hold.hold("Why");
			ASSERT_TRUE(until([&] { return service.held.size() == 1; }));
			QTest::qWait(50);
			ASSERT_TRUE(desk.unregisterService(it.service));
			service.held.clear();
			ASSERT_TRUE(desk.registerService(it.service));
			EXPECT_TRUE(until([&] { return service.held.size() == 1; }));
			QTest::qWait(50);
			EXPECT_GE(service.asked.size(), 4);            // (once more where it was back before it was seen to be gone)
			EXPECT_EQ(service.held.size(), 1);
			// And nothing is left when Arietta goes.
			hold.release();
			EXPECT_TRUE(until([&] { return service.held.isEmpty(); }));
			desk.unregisterService(it.service);
		}
		QDBusConnection::disconnectFromBus(a);
		QDBusConnection::disconnectFromBus(b);
	}
	// The service that held is gone, and does not come back: the next one is asked, and a third that comes meanwhile is not.
	{
		QDBusConnection desk = QDBusConnection::connectToBus(bus.address, "desk-sleep-gone");
		QDBusConnection ours = QDBusConnection::connectToBus(bus.address, "ours-sleep-gone");
		FakeDesktopsSleep power, portal;
		ASSERT_TRUE(desk.registerVirtualObject("/org/freedesktop/PowerManagement", &power, QDBusConnection::SubPath));
		ASSERT_TRUE(desk.registerVirtualObject("/org/freedesktop/portal", &portal, QDBusConnection::SubPath));
		ASSERT_TRUE(desk.registerService("org.freedesktop.PowerManagement") && desk.registerService("org.freedesktop.portal.Desktop"));
		AwakeOnTheBus hold(ours, false);
		hold.hold("Why");
		ASSERT_TRUE(until([&] { return power.held.size() == 1; }));
		QTest::qWait(50);
		EXPECT_TRUE(portal.asked.isEmpty());
		ASSERT_TRUE(desk.unregisterService("org.freedesktop.PowerManagement"));
		EXPECT_TRUE(until([&] { return portal.held.size() == 1; }));
		QTest::qWait(50);
		ASSERT_TRUE(desk.registerService("org.freedesktop.PowerManagement"));
		QTest::qWait(100);
		EXPECT_EQ(power.asked.size(), 1);
		EXPECT_EQ(portal.asked.size(), 1);
		hold.release();
		EXPECT_TRUE(until([&] { return portal.held.isEmpty(); }));
	}
	QDBusConnection::disconnectFromBus("desk-sleep-gone");
	QDBusConnection::disconnectFromBus("ours-sleep-gone");
	// A desktop that offers none of it: nothing happens.
	{
		QDBusConnection ours = QDBusConnection::connectToBus(bus.address, "ours-sleep-none");
		AwakeOnTheBus hold(ours, false);
		hold.hold("Why");
		QTest::qWait(100);
		hold.release();
	}
	QDBusConnection::disconnectFromBus("ours-sleep-none");
}

// A note from the desktop when another track begins, if the listener wants it.
TEST(App, ANoteWhenATrackBegins) {
	QuietBus bus;
	if (bus.address.isEmpty()) GTEST_SKIP() << "no dbus-daemon to make a session bus of the test's own";
	const QString address = bus.address;
	{
		QDBusConnection desk = QDBusConnection::connectToBus(address, "the-desktop");
		QDBusConnection ours = QDBusConnection::connectToBus(address, "arietta");
		ASSERT_TRUE(desk.isConnected() && ours.isConnected());
		FakeNotes service;
		ASSERT_TRUE(desk.registerVirtualObject("/org/freedesktop/Notifications", &service));
		ASSERT_TRUE(desk.registerService("org.freedesktop.Notifications"));

		Shelf shelf("app-notes");
		const fs::path stray = shelf.dir / "elsewhere" / "Tom & Jerry - Cat <3 Mouse" / "01 - You & I.wav";
		fs::create_directories(stray.parent_path());
		fs::copy_file(shelf.dir / "music" / "App Band - App Album (2020)" / "01 - First.wav", stray);
		LibraryStore library(shelf.db);
		Playback playback(&library, {}, nowhere());
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		TrackNotes notes(&playback, ours);
		notes.setDelay(60);
		QImage mark(3, 2, QImage::Format_ARGB32);
		mark.fill(QColor(200, 30, 20, 255));
		notes.setOwnPicture(mark);
		bool in_front = false;
		notes.setInFront([&] { return in_front; });
		const auto quiet_for = [&](int ms) { until([] { return false; }, ms); };

		// Off, as it is until the listener switches it on: nothing is sent.
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "First"; }));
		quiet_for(250);
		EXPECT_EQ(service.notes.size(), 0);
		// Switched on while something plays: no note for that (the listener is at the settings).
		notes.setEnabled(true);
		quiet_for(250);
		EXPECT_EQ(service.notes.size(), 0);
		// The next track: a note.
		playback.next();
		ASSERT_TRUE(until([&] { return service.notes.size() == 1; }));
		EXPECT_EQ(service.notes[0].app, "Arietta");
		EXPECT_EQ(service.notes[0].icon, ARIETTA_APP_ID);
		EXPECT_EQ(service.notes[0].summary, "Second");
		EXPECT_EQ(service.notes[0].body, "App Band\nApp Album");
		EXPECT_EQ(service.notes[0].replaces, 0u);
		EXPECT_EQ(service.notes[0].hints.value("desktop-entry").toString(), ARIETTA_APP_ID);
		EXPECT_TRUE(service.notes[0].hints.value("transient").toBool());
		EXPECT_EQ(service.notes[0].hints.value("urgency").userType(), (int)QMetaType::UChar);
		EXPECT_EQ(service.notes[0].hints.value("urgency").toInt(), 1);          // of the usual importance: what is marked low, desktops may leave out
		EXPECT_FALSE(service.notes[0].hints.contains("image-path"));             // this album has no picture ...
		{
			// ... so the note carries Arietta's own mark, point for point (without one the desktop shows its sign for "nothing": a blank sheet).
			ASSERT_TRUE(service.notes[0].hints.contains("image-data"));
			const QDBusArgument sent = service.notes[0].hints.value("image-data").value<QDBusArgument>();
			EXPECT_EQ(sent.currentSignature(), "(iiibiiay)");
			int width = 0, height = 0, stride = 0, bits = 0, channels = 0;
			bool alpha = false;
			QByteArray data;
			sent.beginStructure();
			sent >> width >> height >> stride >> alpha >> bits >> channels >> data;
			sent.endStructure();
			EXPECT_EQ(width, 3);
			EXPECT_EQ(height, 2);
			EXPECT_EQ(stride, 12);
			EXPECT_TRUE(alpha);
			EXPECT_EQ(bits, 8);
			EXPECT_EQ(channels, 4);
			ASSERT_EQ(data.size(), 24);
			EXPECT_EQ(data.left(4), QByteArray::fromHex("c81e14ff"));          // red, green, blue, opacity
			EXPECT_EQ(data.right(4), QByteArray::fromHex("c81e14ff"));
		}
		EXPECT_GT(service.notes[0].ms, 0);
		// Several tracks in quick succession are one note, about the one that stays; it takes the place of the note before.
		notes.setDelay(400);
		playback.previous();
		ASSERT_TRUE(until([&] { return playback.title() == "First"; }));
		playback.next();
		ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));
		playback.previous();
		ASSERT_TRUE(until([&] { return service.notes.size() == 2; }));
		quiet_for(600);
		ASSERT_EQ(service.notes.size(), 2);
		EXPECT_EQ(service.notes[1].summary, "First");
		EXPECT_EQ(service.notes[1].replaces, 41u);
		notes.setDelay(60);
		// While the window is in front it says the same already: no note.
		in_front = true;
		playback.next();
		ASSERT_TRUE(until([&] { return playback.title() == "Second"; }));
		quiet_for(300);
		EXPECT_EQ(service.notes.size(), 2);
		in_front = false;
		// A pause and its end are not another track.
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.paused(); }));
		playback.togglePause();
		ASSERT_TRUE(until([&] { return !playback.paused(); }));
		quiet_for(300);
		EXPECT_EQ(service.notes.size(), 2);
		// Names with signs that mean something to a service that reads its text as markup are written out for it ...
		playback.open({QUrl::fromLocalFile(QString::fromStdString(stray.generic_string()))});
		ASSERT_TRUE(until([&] { return service.notes.size() == 3; }));
		EXPECT_EQ(service.notes[2].summary, "You & I");
		EXPECT_EQ(service.notes[2].body, "Tom &amp; Jerry\nCat &lt;3 Mouse");
		// ... and left as they are for one that does not.
		notes.setEnabled(false);
		service.markup = false;
		notes.setEnabled(true);
		quiet_for(200);
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		playback.togglePause();                                   // "play": the same track again, after a stop, is worth a note
		ASSERT_TRUE(until([&] { return service.notes.size() == 4; }));
		EXPECT_EQ(service.notes[3].body, "Tom & Jerry\nCat <3 Mouse");
		// Off again: silence.
		notes.setEnabled(false);
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.title() == "First"; }));
		quiet_for(300);
		EXPECT_EQ(service.notes.size(), 4);
		notes.showOne();
		quiet_for(200);
		EXPECT_EQ(service.notes.size(), 4);
		// The one note for the moment the listener switches notes on: about what plays, though the window is in front ...
		in_front = true;
		notes.setEnabled(true);
		notes.showOne();
		ASSERT_TRUE(until([&] { return service.notes.size() == 5; }));
		EXPECT_EQ(service.notes[4].summary, "First");
		EXPECT_EQ(service.notes[4].body, "App Band\nApp Album");
		// ... and if nothing plays, one that says what such notes are.
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
		notes.showOne();
		ASSERT_TRUE(until([&] { return service.notes.size() == 6; }));
		EXPECT_EQ(service.notes[5].summary, "Arietta");
		EXPECT_TRUE(service.notes[5].body.contains("when a track begins")) << service.notes[5].body.toStdString();
	}
	QDBusConnection::disconnectFromBus("the-desktop");
	QDBusConnection::disconnectFromBus("arietta");
}

namespace {

// A file manager on the test's own bus: what it is asked to show.
class FakeFileManager : public QDBusVirtualObject {
public:
	QStringList asked;                 // "ShowItems file:///..." or "ShowFolders file:///..."
	QString introspect(const QString&) const override { return {}; }
	bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
		if (message.interface() != "org.freedesktop.FileManager1" || message.arguments().size() != 2) return false;
		asked.push_back(message.member() + " " + message.arguments()[0].toStringList().join(","));
		connection.send(message.createReply());
		return true;
	}
};

}  // namespace

// "Show the file" and "Show the folder": the file managers' common interface is asked, and where
// none answers the folder is opened as the desktop opens folders.
TEST(App, AFileShownInTheFileManager) {
	QuietBus bus;
	if (bus.address.isEmpty()) GTEST_SKIP() << "no dbus-daemon to make a session bus of the test's own";
	const QString address = bus.address;
	{
		Shelf shelf("app-show");
		LibraryStore library(shelf.db);
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		const QString folder = QString::fromStdString((shelf.dir / "music" / "App Band - App Album (2020)").generic_string());
		EXPECT_EQ(library.folderOf(album), folder);
		library.openAlbum(album);
		const qint64 track = library.albumTracks()->value(0, "trackId").toLongLong();
		EXPECT_EQ(library.fileOf(track), folder + "/01 - First.wav");
		EXPECT_EQ(library.fileOf(0), "");

		QDBusConnection desk = QDBusConnection::connectToBus(address, "the-file-manager");
		QDBusConnection ours = QDBusConnection::connectToBus(address, "arietta-show");
		ASSERT_TRUE(desk.isConnected() && ours.isConnected());
		QStringList otherwise;
		const auto opened = [&](const QString& where) { otherwise.push_back(where); };
		// Nobody answers yet: the folder, the desktop's way.
		show_in_file_manager(library.fileOf(track), false, ours, opened);
		ASSERT_TRUE(until([&] { return otherwise.size() == 1; }));
		EXPECT_EQ(otherwise[0], folder);
		FakeFileManager files;
		ASSERT_TRUE(desk.registerVirtualObject("/org/freedesktop/FileManager1", &files));
		ASSERT_TRUE(desk.registerService("org.freedesktop.FileManager1"));
		show_in_file_manager(library.fileOf(track), false, ours, opened);
		show_in_file_manager(library.folderOf(album), true, ours, opened);
		ASSERT_TRUE(until([&] { return files.asked.size() == 2; }));
		EXPECT_EQ(files.asked[0], "ShowItems " + QUrl::fromLocalFile(folder + "/01 - First.wav").toString());
		EXPECT_EQ(files.asked[1], "ShowFolders " + QUrl::fromLocalFile(folder).toString());
		EXPECT_EQ(otherwise.size(), 1);
		desk.unregisterService("org.freedesktop.FileManager1");
		QDBusConnection::disconnectFromBus("the-file-manager");
		QDBusConnection::disconnectFromBus("arietta-show");
	}
}
#endif

// When the app has closed, the library is one file again: nothing is left waiting beside it to be
// written in (which is what an app that did not close its library properly leaves behind).
TEST(App, ClosingLeavesTheLibraryInOneFile) {
	Shelf shelf("app-tidy");
	const fs::path db = shelf.dir / "fresh.db";
	{
		LibraryStore library(QString::fromStdString(db.generic_string()));
		CoverProvider covers(db.generic_string());
		Playback playback(&library, {}, nowhere());
		library.addFolder(QUrl::fromLocalFile(QString::fromStdString((shelf.dir / "music").generic_string())));
		library.waitForScan();
		ASSERT_EQ(library.albums()->count(), 1);
		const qint64 album = library.albums()->value(0, "albumId").toLongLong();
		covers.load(album, QSize(64, 64));
		library.openAlbum(album);
		library.search("fir");
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.2; }));
		EXPECT_TRUE(fs::exists(db.generic_string() + "-wal"));
	}
	EXPECT_FALSE(fs::exists(db.generic_string() + "-wal"));
	EXPECT_TRUE(fs::exists(db));
}

#if ARIETTA_HAVE_CDIO
// An audio CD in a drive (here an image in a stand-in drive): it is seen, its tracks are listed with
// the names it carries, MusicBrainz is asked by the disc's name at once, and what it says (of the
// second disc of a set: this one) goes over the disc's own names, also in the queue of what was
// put there before the answer came. The names are kept: the disc put in again asks nobody.
TEST(App, ACdInTheDrive) {
	Shelf shelf("app-cd");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-cd", {{"Song One", "", 600}, {"Song Two", "", 450}, {"Song Three", "Guest", 750}}, "Disc Text Title", "Test Band");
	arietta::CdDisc disc;
	ASSERT_TRUE(arietta::read_cd(image.cue, disc));
	const QString id = QString::fromStdString(disc.id);
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));

	FakeCatalogue catalogue;
	const QByteArray picture = a_picture(8);
	const QByteArray release = QStringLiteral(R"json({"releases": [{"id": "rel-set", "title": "Made Up Album", "status": "Official", "date": "2001", "country": "XE",
		"artist-credit": [{"name": "Test Band"}], "cover-art-archive": {"front": true}, "release-group": {"id": "rg-set", "first-release-date": "1998-04-01"},
		"media": [
			{"position": 1, "format": "CD", "track-count": 2, "discs": [{"id": "someOtherDiscId"}], "tracks": [
				{"position": 1, "title": "Elsewhere", "length": 1600}, {"position": 2, "title": "Not Here", "length": 1200}]},
			{"position": 2, "format": "CD", "track-count": 3, "discs": [{"id": "%1"}], "tracks": [
				{"position": 1, "title": "The First", "length": 8000},
				{"position": 2, "title": "The Second", "length": 6000},
				{"position": 3, "title": "The Third", "length": 10000, "artist-credit": [{"name": "Test Band", "joinphrase": " with "}, {"name": "A Guest"}]}]}]}]})json").arg(id).toUtf8();
	bool known = true;
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (known && path.startsWith("/ws/2/discid/" + id + "?")) return {200, release};
		if (path == "/caa/release/rel-set/front-1200") return {200, picture};
		return {404, "{\"error\": \"Not Found\"}"};
	};
	const QString passing = QString::fromStdString((shelf.dir / "passing").generic_string());
	const QString kept = QString::fromStdString((shelf.dir / "discs").generic_string());
	Lookup lookup(&library, passing);
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(0);
	Playback playback(&library, {}, nowhere());
	playback.setNoteTime(50);
	{
		Discs discs(&playback, &lookup, kept, true);
		EXPECT_TRUE(discs.supported());
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		ASSERT_EQ(discs.tracks().size(), 3);
		EXPECT_EQ(discs.title(), "Disc Text Title");
		EXPECT_EQ(discs.tracks()[0].toMap().value("title").toString(), "Song One");
		EXPECT_EQ(discs.tracks()[2].toMap().value("artist").toString(), "Guest");
		EXPECT_EQ(discs.namesFrom(), "the disc");
		// Played before the catalogue answered: the disc's own names first.
		discs.play(0);
		{
			const arietta::SessionState now = playback.session().state();
			ASSERT_EQ(now.queue.size(), 3u);
			EXPECT_EQ(now.queue[0].title, "Song One");
			EXPECT_EQ(now.queue[0].album, "Disc Text Title");
			EXPECT_EQ(now.queue[2].artist, "Guest");
		}
		ASSERT_TRUE(until([&] { return playback.playing(); }));
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz" && !discs.picture().isEmpty(); }));
		EXPECT_EQ(discs.title(), "Made Up Album");
		EXPECT_EQ(discs.artist(), "Test Band");
		EXPECT_EQ(discs.year(), "1998");
		EXPECT_EQ(discs.tracks()[0].toMap().value("title").toString(), "The First");
		EXPECT_EQ(discs.tracks()[2].toMap().value("title").toString(), "The Third");
		EXPECT_EQ(discs.tracks()[2].toMap().value("artist").toString(), "Test Band; A Guest");
		EXPECT_EQ(discs.ripNames().disc, 2);                           // the second disc of two: a rip says so
		EXPECT_EQ(discs.ripNames().discs, 2);
		EXPECT_TRUE(QFile::exists(QUrl(discs.picture()).toLocalFile()));
		EXPECT_TRUE(QUrl(discs.picture()).toLocalFile().startsWith(kept));
		// Asked by the disc's name and its table, nothing else.
		ASSERT_EQ(catalogue.asked_for("/ws/2/discid/"), 1);
		const QString asked = catalogue.asked[0].path;
		EXPECT_TRUE(asked.contains("toc=1+3+"));
		EXPECT_TRUE(catalogue.asked[0].agent.startsWith("Arietta/"));
		// The queue and the bar have the names now, and the picture.
		ASSERT_TRUE(until([&] { return playback.title() == "The First"; }));
		EXPECT_EQ(playback.albumTitle(), "Made Up Album");
		EXPECT_EQ(playback.queue()->value(1, "title").toString(), "The Second");
		EXPECT_EQ(playback.cover(), discs.picture());
		EXPECT_EQ(playback.coverFile(), QUrl(discs.picture()).toLocalFile());
		ASSERT_TRUE(until([&] { return discs.heard() == 0; }));
		playback.stop();
		ASSERT_TRUE(until([&] { return !playback.playing(); }));
	}
	{
		// The same disc again: the names kept, nobody asked.
		known = false;
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		EXPECT_EQ(discs.namesFrom(), "MusicBrainz");
		EXPECT_EQ(discs.title(), "Made Up Album");
		EXPECT_FALSE(discs.picture().isEmpty());
		EXPECT_EQ(discs.ripNames().disc, 2);
		EXPECT_EQ(discs.ripNames().discs, 2);
		EXPECT_EQ(catalogue.asked_for("/ws/2/discid/"), 1);
		// Asked again on purpose: the catalogue knows it no more, and says so; the names stay what they were.
		discs.lookUp();
		ASSERT_TRUE(until([&] { return !discs.lookingUp() && discs.said() == "MusicBrainz does not know this disc."; }));
		EXPECT_EQ(discs.title(), "Made Up Album");
		// The disc taken out.
		fs::rename(image.cue, image.cue + ".out");
		discs.lookNow();
		EXPECT_FALSE(discs.present());
		EXPECT_EQ(discs.state(), "");
		fs::rename(image.cue + ".out", image.cue);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
}

// A queue of a CD's tracks kept from before: its cover is there with it, in the bar and in "Go on", before a drive
// was looked at and also where the disc is in none. (The picture was given to what is heard only, and after a start
// the song only waits; and it was forgotten with the disc taken out, though its tracks stay in the queue.)
TEST(App, ACdsPictureIsThereWithItsQueue) {
	Shelf shelf("app-cd-picture");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-cd-picture", {{"One", "", 600}, {"Two", "", 450}, {"Three", "", 750}});
	arietta::CdDisc disc;
	ASSERT_TRUE(arietta::read_cd(image.cue, disc));
	const QString id = QString::fromStdString(disc.id);
	FakeCatalogue catalogue;
	const auto edition = [&](const char* rel) {
		return QStringLiteral(R"json({"id": "%1", "title": "Album %1", "status": "Official", "date": "2001", "country": "XE", "artist-credit": [{"name": "Test Band"}],
			"cover-art-archive": {"front": true}, "release-group": {"id": "rg-%1"}, "media": [{"position": 1, "format": "CD", "track-count": 3, "discs": [{"id": "%2"}], "tracks": [
				{"position": 1, "title": "The First", "length": 8000}, {"position": 2, "title": "The Second", "length": 6000}, {"position": 3, "title": "The Third", "length": 10000}]}]})json")
		    .arg(QLatin1String(rel), id);
	};
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/discid/")) return {200, ("{\"releases\": [" + edition("rel-a") + ", " + edition("rel-b") + ", " + edition("rel-c") + "]}").toUtf8()};
		if (path == "/caa/release/rel-a/front-1200") return {200, a_picture(8)};
		if (path == "/caa/release/rel-b/front-1200") return {200, a_picture(9)};
		return {404, "{\"error\": \"Not Found\"}"};
	};
	const QString kept = QString::fromStdString((shelf.dir / "discs").generic_string());
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(0);
	const auto kept_pictures = [&] { return QDir(kept).entryList({id + ".*"}, QDir::Files).filter(".json").size() == 1 ? QDir(kept).entryList({id + ".*"}, QDir::Files).size() - 1 : -1; };
	QString picture;
	{
		qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
		Playback playback(&library, shelf.state, nowhere());
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz" && !discs.picture().isEmpty(); }));
		// Another edition of the same disc has another picture: at another address, or whoever keeps pictures by
		// their addresses goes on showing the one before. Only the last one is kept.
		const QString first = discs.pictureFile();
		EXPECT_EQ(QUrl(discs.picture()).toLocalFile(), first);
		const QString other = discs.title() == "Album rel-a" ? "rel-b" : "rel-a";
		// (One without a picture has none, and not the one before's.)
		discs.choose("rel-c");
		ASSERT_TRUE(until([&] { return discs.title() == "Album rel-c" && !discs.lookingUp(); }));
		EXPECT_TRUE(discs.pictureFile().isEmpty());
		EXPECT_TRUE(discs.ripNames().picture.empty());
		discs.choose(other);
		ASSERT_TRUE(until([&] { return !discs.pictureFile().isEmpty() && discs.pictureFile() != first; }));
		EXPECT_EQ(kept_pictures(), 1);
		picture = discs.pictureFile();
		EXPECT_TRUE(QFile::exists(picture));
		discs.play(1);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.discTrack() == 1; }));
		EXPECT_EQ(playback.discId(), id);
		EXPECT_EQ(playback.coverFile(), picture);
		// Taken out while it plays: what is in the queue keeps its picture.
		qputenv("ARIETTA_CD_DRIVES", "");
		discs.lookNow();
		ASSERT_FALSE(discs.present());
		EXPECT_EQ(playback.coverFile(), picture);
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.paused(); }));
	}
	{
		// Started again, with no disc in the drive.
		Playback playback(&library, shelf.state, nowhere());
		ASSERT_TRUE(until([&] { return playback.waiting() && playback.discTrack() == 1; }));
		EXPECT_EQ(playback.cover(), "");
		int said = 0;
		QObject::connect(&playback, &Playback::progressChanged, [&] { ++said; });
		Discs discs(&playback, &lookup, kept, true);
		EXPECT_EQ(playback.coverFile(), picture);                  // at once
		EXPECT_EQ(playback.waitingSong().value("cover").toString(), QUrl::fromLocalFile(picture).toString());
		EXPECT_GT(said, 0);                                        // (Home reads its song anew at this)
		EXPECT_EQ(playback.discId(), id);
		discs.lookNow();
		EXPECT_FALSE(discs.present());
		EXPECT_EQ(playback.coverFile(), picture);
		// The disc put in: the same. Then the listener says that these are not its names: nor is it its picture.
		qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		EXPECT_EQ(playback.coverFile(), picture);
		discs.noneOfThese();
		EXPECT_EQ(playback.cover(), "");
		EXPECT_EQ(playback.coverFile(), "");
		EXPECT_EQ(kept_pictures(), 0);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
	for (const char* end : {".cue", ".bin"}) fs::remove(fs::path(image.cue).replace_extension(end));
}

// A disc MusicBrainz does not know: it answers with albums that only have as many tracks of
// about the same lengths, which may be anything (a listener's disc got an album of another
// country by itself, kept for good). None is taken until one is chosen; names chosen and kept can
// be taken back ("Not this album"), and "None of these" is kept for the disc, so it asks nobody.
TEST(App, ACdMusicBrainzOnlyGuessesAt) {
	Shelf shelf("app-cd-guess");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-cd-guess", {{"Song One", "", 600}, {"Song Two", "", 450}, {"Song Three", "", 750}}, "Disc Text Title", "Test Band");
	arietta::CdDisc disc;
	ASSERT_TRUE(arietta::read_cd(image.cue, disc));
	const QString id = QString::fromStdString(disc.id);
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	FakeCatalogue catalogue;
	auto edition = [](const char* rel, const char* title, const char* artist) {
		return QStringLiteral(R"json({"id": "%1", "title": "%2", "status": "Official", "date": "2009", "country": "JP",
			"artist-credit": [{"name": "%3"}], "release-group": {"id": "rg-%1"},
			"media": [{"position": 1, "format": "CD", "track-count": 3, "discs": [{"id": "anotherDiscAltogether"}], "tracks": [
				{"position": 1, "title": "Far Away", "length": 8100}, {"position": 2, "title": "Not It", "length": 5900},
				{"position": 3, "title": "Nor This", "length": 10100}]}]})json").arg(rel, title, artist);
	};
	const QByteArray guesses = ("{\"releases\": [" + edition("rel-a", "Wrong One", "Someone Else") + ", " + edition("rel-b", "Wrong Two", "Another") + "]}").toUtf8();
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/discid/" + id + "?")) return {200, guesses};
		return {404, "{\"error\": \"Not Found\"}"};
	};
	const QString passing = QString::fromStdString((shelf.dir / "passing").generic_string());
	const QString kept = QString::fromStdString((shelf.dir / "discs").generic_string());
	const QString kept_file = kept + "/" + id + ".json";
	Lookup lookup(&library, passing);
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(0);
	Playback playback(&library, {}, nowhere());
	auto chosen = [](const Discs& d) {
		for (const QVariant& e : d.editions())
			if (e.toMap().value("chosen").toBool()) return e.toMap().value("id").toString();
		return QString();
	};
	{
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		ASSERT_TRUE(until([&] { return catalogue.asked_for("/ws/2/discid/") == 1 && !discs.lookingUp() && discs.editions().size() == 2; }));
		// Listed, not taken: the disc keeps its own names, and nothing is kept for it.
		EXPECT_EQ(chosen(discs), "");
		EXPECT_FALSE(discs.editions()[0].toMap().value("thisDisc").toBool());
		EXPECT_EQ(discs.namesFrom(), "the disc");
		EXPECT_EQ(discs.title(), "Disc Text Title");
		EXPECT_TRUE(discs.said().startsWith("MusicBrainz does not know this disc.")) << discs.said().toStdString();
		EXPECT_FALSE(QFile::exists(kept_file));
		// The listener chooses one (the wrong one, as it turns out): its names, kept.
		discs.choose("rel-a");
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz"; }));
		EXPECT_EQ(discs.title(), "Wrong One");
		EXPECT_EQ(discs.tracks()[0].toMap().value("title").toString(), "Far Away");
		EXPECT_TRUE(QFile::exists(kept_file));
	}
	{
		// Put in again: the names kept come back, nobody asked; and they can be taken back.
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		EXPECT_EQ(discs.title(), "Wrong One");
		EXPECT_EQ(catalogue.asked_for("/ws/2/discid/"), 1);
		discs.queue(false);
		ASSERT_TRUE(until([&] { return playback.session().state().queue.size() == 3; }));
		EXPECT_EQ(playback.session().state().queue[0].album, "Wrong One");
		discs.otherNames();
		EXPECT_EQ(discs.title(), "Disc Text Title");
		EXPECT_EQ(discs.namesFrom(), "the disc");
		EXPECT_FALSE(QFile::exists(kept_file));
		EXPECT_EQ(playback.session().state().queue[0].title, "Song One");
		EXPECT_EQ(playback.session().state().queue[0].album, "Disc Text Title");
		ASSERT_TRUE(until([&] { return catalogue.asked_for("/ws/2/discid/") == 2 && !discs.lookingUp() && discs.editions().size() == 2; }));
		EXPECT_EQ(chosen(discs), "");
		EXPECT_EQ(discs.title(), "Disc Text Title");
		// None of these: the disc's own names stay, and that is kept.
		discs.choose("none");
		EXPECT_EQ(discs.title(), "Disc Text Title");
		EXPECT_EQ(discs.namesFrom(), "the disc");
		EXPECT_TRUE(discs.editions().isEmpty());
		EXPECT_EQ(discs.said(), "You said that none of the albums MusicBrainz has is this disc.");
		EXPECT_TRUE(QFile::exists(kept_file));
	}
	{
		// Put in again: nobody asked, the disc's own names. Asked on purpose, the albums are listed
		// again, none taken.
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		EXPECT_EQ(discs.title(), "Disc Text Title");
		EXPECT_EQ(discs.said(), "You said that none of the albums MusicBrainz has is this disc.");
		EXPECT_EQ(catalogue.asked_for("/ws/2/discid/"), 2);
		discs.lookUp();
		ASSERT_TRUE(until([&] { return catalogue.asked_for("/ws/2/discid/") == 3 && !discs.lookingUp() && discs.editions().size() == 2; }));
		EXPECT_EQ(chosen(discs), "");
		EXPECT_EQ(discs.title(), "Disc Text Title");
	}
	{
		// A disc MusicBrainz does know (this very disc is on an edition): taken by itself, as
		// before; and "Not this album" lists it again without taking it.
		const QByteArray known = QStringLiteral(R"json({"releases": [{"id": "rel-known", "title": "Right One", "status": "Official", "date": "2001",
			"artist-credit": [{"name": "Test Band"}], "release-group": {"id": "rg-known"},
			"media": [{"position": 1, "format": "CD", "track-count": 3, "discs": [{"id": "%1"}], "tracks": [
				{"position": 1, "title": "First", "length": 8000}, {"position": 2, "title": "Second", "length": 6000},
				{"position": 3, "title": "Third", "length": 10000}]}]}]})json").arg(id).toUtf8();
		catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
			if (path.startsWith("/ws/2/discid/" + id + "?")) return {200, known};
			return {404, "{\"error\": \"Not Found\"}"};
		};
		QFile::remove(kept_file);
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz"; }));
		EXPECT_EQ(discs.title(), "Right One");
		discs.otherNames();
		ASSERT_TRUE(until([&] { return !discs.lookingUp() && discs.editions().size() == 1; }));
		EXPECT_EQ(chosen(discs), "");
		EXPECT_TRUE(discs.editions()[0].toMap().value("thisDisc").toBool());
		EXPECT_EQ(discs.title(), "Disc Text Title");
		discs.choose("rel-known");
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz"; }));
		EXPECT_EQ(discs.title(), "Right One");
	}
	qputenv("ARIETTA_CD_DRIVES", "");
}

// A CD's names typed by the listener: over what MusicBrainz said (its picture goes with them),
// kept for the disc, given to the queue and to a rip; the disc put in again has them and asks
// nobody, and a look at MusicBrainz asked for then takes nothing by itself.
TEST(App, ACdsNamesTypedByHand) {
	Shelf shelf("app-cd-typed");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-cd-typed", {{"Song One", "", 600}, {"Song Two", "", 450}, {"Song Three", "", 750}}, "Disc Text Title", "Test Band");
	arietta::CdDisc disc;
	ASSERT_TRUE(arietta::read_cd(image.cue, disc));
	const QString id = QString::fromStdString(disc.id);
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	FakeCatalogue catalogue;
	const QByteArray picture = a_picture(8);
	const QByteArray known = QStringLiteral(R"json({"releases": [{"id": "rel-mb", "title": "MusicBrainz Says", "status": "Official", "date": "2001",
		"artist-credit": [{"name": "Somebody"}], "cover-art-archive": {"front": true}, "release-group": {"id": "rg-mb"},
		"media": [{"position": 1, "format": "CD", "track-count": 3, "discs": [{"id": "%1"}], "tracks": [
			{"position": 1, "title": "First", "length": 8000}, {"position": 2, "title": "Second", "length": 6000},
			{"position": 3, "title": "Third", "length": 10000}]}]}]})json").arg(id).toUtf8();
	catalogue.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/ws/2/discid/" + id + "?")) return {200, known};
		if (path == "/caa/release/rel-mb/front-1200") return {200, picture};
		return {404, "{\"error\": \"Not Found\"}"};
	};
	const QString passing = QString::fromStdString((shelf.dir / "passing").generic_string());
	const QString kept = QString::fromStdString((shelf.dir / "discs").generic_string());
	Lookup lookup(&library, passing);
	lookup.setAddresses(catalogue.address() + "/ws/2", catalogue.address() + "/caa");
	lookup.setPause(0);
	Playback playback(&library, {}, nowhere());
	const QVariantMap typed{{"title", " Typed Album "}, {"artist", "Typed Band"}, {"year", "2007"}, {"genre", "Pop"},
	                        {"tracks", QVariantList{QVariantMap{{"title", "One"}, {"artist", ""}}, QVariantMap{{"title", "Two"}, {"artist", "Guest"}},
	                                                QVariantMap{{"title", ""}, {"artist", ""}}}}};
	{
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(until([&] { return discs.namesFrom() == "MusicBrainz" && !discs.picture().isEmpty(); }));
		discs.queue(false);
		ASSERT_TRUE(until([&] { return playback.session().state().queue.size() == 3; }));
		// Not as many tracks as the disc has: nothing.
		QVariantMap two = typed;
		two["tracks"] = typed.value("tracks").toList().mid(0, 2);
		EXPECT_EQ(discs.discId(), id);
		EXPECT_FALSE(discs.setNames(two, id));
		EXPECT_EQ(discs.title(), "MusicBrainz Says");
		ASSERT_TRUE(discs.setNames(typed, id));
		EXPECT_EQ(discs.namesFrom(), "you");
		EXPECT_EQ(discs.title(), "Typed Album");
		EXPECT_EQ(discs.year(), "2007");
		EXPECT_TRUE(discs.picture().isEmpty());
		EXPECT_EQ(discs.tracks()[1].toMap().value("artist").toString(), "Guest");
		EXPECT_EQ(discs.tracks()[2].toMap().value("title").toString(), "Track 3");
		EXPECT_EQ(discs.names().value("tracks").toList()[2].toMap().value("title").toString(), "");
		EXPECT_EQ(discs.names().value("tracks").toList()[0].toMap().value("artist").toString(), "");
		EXPECT_EQ(discs.names().value("tracks").toList()[1].toMap().value("artist").toString(), "Guest");
		EXPECT_EQ(discs.said(), "Kept for this disc, and given to a rip of it.");
		const arietta::SessionState now = playback.session().state();
		EXPECT_EQ(now.queue[0].title, "One");
		EXPECT_EQ(now.queue[0].album, "Typed Album");
		EXPECT_EQ(now.queue[0].artist, "Typed Band");
		EXPECT_EQ(now.queue[2].title, "Track 3");
		const arietta::RipNames rip = discs.ripNames();
		EXPECT_EQ(rip.album, "Typed Album");
		EXPECT_EQ(rip.album_artist, "Typed Band");
		EXPECT_EQ(rip.genre, "Pop");
		EXPECT_EQ(rip.tracks[1].artist, "Guest");
		EXPECT_TRUE(rip.musicbrainz_disc.empty());
		EXPECT_TRUE(rip.musicbrainz_release.empty());
		EXPECT_TRUE(rip.picture.empty());
	}
	{
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		EXPECT_EQ(discs.namesFrom(), "you");
		EXPECT_EQ(discs.title(), "Typed Album");
		EXPECT_EQ(discs.tracks()[0].toMap().value("title").toString(), "One");
		EXPECT_EQ(catalogue.asked_for("/ws/2/discid/"), 1);
		discs.lookUp();
		ASSERT_TRUE(until([&] { return catalogue.asked_for("/ws/2/discid/") == 2 && !discs.lookingUp() && discs.editions().size() == 1; }));
		EXPECT_FALSE(discs.editions()[0].toMap().value("chosen").toBool());
		EXPECT_EQ(discs.title(), "Typed Album");
	}
	// Names typed for one disc and kept once another of as many tracks is in the drive are not
	// that one's: they were kept as its names for good (its queue entries, a rip and the disc put
	// in again had them).
	{
		const cd_test::Disc other = cd_test::write_disc("app-cd-typed-other", {{"Other One", "", 500}, {"Other Two", "", 520}, {"Other Three", "", 640}}, "Other Disc", "Other Band");
		arietta::CdDisc other_disc;
		ASSERT_TRUE(arietta::read_cd(other.cue, other_disc));
		Discs discs(&playback, &lookup, kept, true);
		discs.lookNow();
		ASSERT_TRUE(discs.present());
		QVariantMap again = discs.names();
		again["title"] = "Typed For The First";
		qputenv("ARIETTA_CD_DRIVES", QByteArray(other.cue.c_str()));
		discs.lookNow();
		ASSERT_TRUE(until([&] { return discs.title() == "Other Disc"; })) << discs.title().toStdString();
		EXPECT_EQ(discs.discId().toStdString(), other_disc.id);
		EXPECT_FALSE(discs.setNames(again, id));
		EXPECT_EQ(discs.title().toStdString(), "Other Disc");
		EXPECT_FALSE(fs::exists(shelf.dir / "discs" / (other_disc.id + ".json")));
		fs::remove(other.cue);
		fs::remove(fs::path(other.cue).replace_extension(".bin"));
	}
	qputenv("ARIETTA_CD_DRIVES", "");
}

// The CD in the drive ripped from the window: checked against AccurateRip (which the test
// serves, made from the disc's own samples), each track a file with its names, a cue sheet and a
// log; the disc does not play meanwhile.
TEST(App, ACdIsRipped) {
	Shelf shelf("app-rip");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-rip", {{"Song One", "", 600}, {"Song Two", "", 470}, {"Song Three", "Guest", 750}}, "Disc Text Title", "Test Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	std::unique_ptr<arietta::RipDrive> drive = arietta::open_rip_drive(image.cue);
	ASSERT_TRUE(drive);
	const arietta::CdToc toc = drive->toc();
	drive.reset();
	const arietta::AccurateRipId id = arietta::accuraterip_id(toc);
	std::string bin;
	auto put32 = [&](uint32_t v) {
		for (int i = 0; i < 4; ++i) bin += (char)(v >> (8 * i));
	};
	bin += (char)3;
	put32(id.id1);
	put32(id.id2);
	put32(id.cddb);
	const std::vector<size_t> sectors{600, 470, 750};
	for (size_t i = 0; i < 3; ++i) {
		const uint8_t* s = image.all.data() + image.starts[i] * 2352;
		const arietta::AccurateRipCrc crc = arietta::accuraterip_crc(s, (int64_t)sectors[i] * 588, i == 0, i == 2);
		bin += (char)7;
		put32(crc.v1);
		put32(arietta::accuraterip_crc450(s + 450 * 2352));
	}
	const QString ar_path = QString::fromStdString(id.url()).mid(QStringLiteral("http://www.accuraterip.com").size());
	FakeCatalogue databases;
	databases.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path == ar_path) return {200, QByteArray(bin.data(), (qsizetype)bin.size())};
		return {404, "Not Found"};
	};
	const QString passing = QString::fromStdString((shelf.dir / "passing").generic_string());
	Lookup lookup(&library, passing);
	Playback playback(&library, {}, nowhere());
	Discs discs(&playback, &lookup, QString(), false);
	discs.lookNow();
	ASSERT_TRUE(discs.present());
	const std::string memory = (shelf.dir / "drives.txt").generic_string();
	Ripper ripper(&discs, &playback, QString::fromStdString(memory), true);
	ripper.setAddresses(databases.address() + "/accuraterip/", databases.address() + "/ctdb/");
	const QString out = QString::fromStdString((shelf.dir / "rips").generic_string());
	ripper.start({{"folder", QUrl::fromLocalFile(out).toString()}, {"kind", "flac"}});
	EXPECT_EQ(ripper.state().value("state").toString(), "working");
	EXPECT_TRUE(discs.ripping());
	discs.play(0);
	EXPECT_EQ(playback.session().state().queue.size(), 0u);
	ASSERT_TRUE(until([&] { return ripper.state().value("state").toString() != "working"; }, 60000));
	const QVariantMap st = ripper.state();
	ASSERT_EQ(st.value("state").toString(), "done") << st.value("problem").toString().toStdString();
	EXPECT_FALSE(discs.ripping());
	EXPECT_EQ(st.value("folder").toString(), out + "/Test Band/Disc Text Title");
	const QVariantList results = st.value("results").toList();
	ASSERT_EQ(results.size(), 3);
	for (int i = 0; i < 3; ++i) {
		EXPECT_EQ(results[i].toMap().value("verdict").toString(), "accurate") << i;
		EXPECT_EQ(results[i].toMap().value("ar").toInt(), 7);
	}
	EXPECT_EQ(results[2].toMap().value("title").toString(), "Song Three");
	// The files: the disc's samples, with the disc's names.
	const std::string third = (out + "/Test Band/Disc Text Title/03 Song Three.flac").toStdString();
	ASSERT_TRUE(fs::exists(third));
	arietta::TrackRef ref;
	ref.path = third;
	const std::unique_ptr<arietta::Source> source = arietta::open_source(ref);
	const Bytes got = test_files::read_all(*source);
	EXPECT_TRUE(got == Bytes(image.all.begin() + (ptrdiff_t)image.starts[2] * 2352, image.all.begin() + (ptrdiff_t)(image.starts[2] + 750) * 2352));
	arietta::Tags tags;
	ASSERT_TRUE(arietta::read_tags(third, tags));
	EXPECT_EQ(tags.artists, std::vector<std::string>{"Guest"});
	EXPECT_EQ(tags.album, "Disc Text Title");
	EXPECT_EQ(tags.album_artists, std::vector<std::string>{"Test Band"});
	EXPECT_TRUE(fs::exists((out + "/Test Band/Disc Text Title/Disc Text Title.cue").toStdString()));
	EXPECT_TRUE(st.value("log").toString().contains("3 of 3 tracks accurate"));
	EXPECT_EQ(st.value("summary").toString(), "No errors: every track proved accurate.");
	EXPECT_EQ(st.value("databases").toString(), "asked");
	EXPECT_TRUE(until([&] { return playback.message().contains("3 of 3"); }));
	// AccurateRip was asked by the table of contents, and said who asks.
	ASSERT_EQ(databases.asked_for(ar_path), 1);
	EXPECT_TRUE(databases.asked_for("/ctdb/lookup2.php?") == 1);
	for (const auto& a : databases.asked) EXPECT_TRUE(a.agent.startsWith("Arietta/"));
	// Read once, without the databases (a damaged disc the drive reads slowly): no track read a
	// second time, each one "read once"; the pace and the time left said on the way.
	const QString again = QString::fromStdString((shelf.dir / "rips-once").generic_string());
	ripper.start({{"folder", QUrl::fromLocalFile(again).toString()}, {"kind", "flac"}, {"check", false}, {"once", true}});
	EXPECT_TRUE(ripper.state().value("once").toBool());
	double pace = 0;
	ASSERT_TRUE(until([&] {
		pace = std::max(pace, ripper.state().value("pace").toDouble());
		return ripper.state().value("state").toString() != "working";
	}, 60000));
	ASSERT_EQ(ripper.state().value("state").toString(), "done") << ripper.state().value("problem").toString().toStdString();
	EXPECT_GT(pace, 0);
	for (const QVariant& r : ripper.state().value("results").toList()) EXPECT_EQ(r.toMap().value("verdict").toString(), "once");
	EXPECT_TRUE(ripper.state().value("log").toString().contains("Read once, as chosen, from track 1 on"));
	EXPECT_EQ(ripper.state().value("databases").toString(), "off");
	EXPECT_EQ(ripper.state().value("disc").toString(), discs.discId());
	EXPECT_TRUE(ripper.state().value("log").toString().contains("0 of 3 tracks accurate, 3 read once"));
	// Nothing was proven: the headline does not say "No errors" (it did).
	EXPECT_EQ(ripper.state().value("summary").toString(),
	          "No sector was left in doubt, but none of the 3 tracks could be proved accurate by the databases: a sector the drive gives wrongly without saying so is not seen.");
	// Switched while nothing rips: nothing.
	ripper.readOnce(false);
	EXPECT_TRUE(ripper.state().value("once").toBool());
	// It plays again.
	discs.play(0);
	EXPECT_EQ(playback.session().state().queue.size(), 3u);
	playback.stop();
	qputenv("ARIETTA_CD_DRIVES", "");
}

// The thread that watches the drives hands over what it saw by way of the window's events, so a look
// made meanwhile (lookNow) is taken first. The older one must not undo it: nobody would put that
// right, since the thread too goes by the later one from then on. (Seen on GitHub's Fedora on
// 2026-12-24: the older look had misread the disc, and the window took it for gone.)
TEST(App, AnOlderLookAtTheDrivesDoesNotUndoALaterOne) {
	Shelf shelf("app-cd-older-look");
	LibraryStore library(shelf.db);
	const cd_test::Disc first = cd_test::write_disc("app-cd-older-look", {{"Song One", "", 300}}, "The First Disc", "Test Band");
	const cd_test::Disc second = cd_test::write_disc("app-cd-later-look", {{"Song One", "", 450}}, "The Second Disc", "Test Band");
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	Playback playback(&library, {}, nowhere());
	for (const bool taken_out : {false, true}) {
		SCOPED_TRACE(taken_out ? "the later look sees no disc" : "the later look sees another disc");
		qputenv("ARIETTA_CD_DRIVES", QByteArray(first.cue.c_str()));
		Discs discs(&playback, &lookup, QString(), false);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the thread has looked: its answer waits for the window
		EXPECT_FALSE(discs.present());
		qputenv("ARIETTA_CD_DRIVES", taken_out ? QByteArray() : QByteArray(second.cue.c_str()));
		discs.lookNow();
		EXPECT_EQ(discs.title(), taken_out ? QString() : QStringLiteral("The Second Disc"));
		QElapsedTimer clock;
		clock.start();
		while (clock.elapsed() < 100) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);   // now that answer comes
		EXPECT_EQ(discs.title(), taken_out ? QString() : QStringLiteral("The Second Disc"));
		EXPECT_EQ(discs.present(), !taken_out);
	}
	qputenv("ARIETTA_CD_DRIVES", "");
}

// Quitting while a drive takes seconds to answer (a slow drive spinning up) does not wait for it.
// Until 2026-12-06 it did, and the music played on meanwhile.
TEST(App, QuittingDoesNotWaitForASlowDrive) {
	Shelf shelf("app-cd-slow");
	LibraryStore library(shelf.db);
	const cd_test::Disc image = cd_test::write_disc("app-cd-slow", {{"Song One", "", 600}}, "Slow Disc", "Test Band");
	qputenv("ARIETTA_CD_DRIVES", QByteArray(image.cue.c_str()));
	qputenv("ARIETTA_CD_SLOW_TABLE", QByteArray("3000"));
	Lookup lookup(&library, QString::fromStdString((shelf.dir / "passing").generic_string()));
	Playback playback(&library, {}, nowhere());
	double took = 0;
	{
		auto discs = std::make_unique<Discs>(&playback, &lookup, QString(), false);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the watcher is inside the slow read now
		const auto from = std::chrono::steady_clock::now();
		discs.reset();
		took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
	}
	qunsetenv("ARIETTA_CD_SLOW_TABLE");
	qputenv("ARIETTA_CD_DRIVES", "");
	EXPECT_LT(took, 1.0) << "going took " << took << " s";
	std::this_thread::sleep_for(std::chrono::milliseconds(3000));   // the let-go thread ends, touching nothing of ours
}
#endif

int main(int argc, char** argv) {
	// ARIETTA_TEST_SCREEN=1: on the screen the surroundings name (a hidden one: xvfb-run), for what needs a graphics card.
	if (qEnvironmentVariableIsEmpty("ARIETTA_TEST_SCREEN")) qputenv("QT_QPA_PLATFORM", "offscreen");
	// Other players' records are looked for in a folder of the tests' own, never in the home folder.
	if (qEnvironmentVariableIsEmpty("ARIETTA_OTHER_PLAYERS_HOME")) qputenv("ARIETTA_OTHER_PLAYERS_HOME", QByteArray::fromStdString((test_files::temp_dir() / "no-home").generic_string()));
	// No test looks at the computer's own optical drives (a disc in one is its owner's): none is
	// there but the images a test names itself, which takes them away by setting this empty again.
	qputenv("ARIETTA_CD_DRIVES", "");
	QApplication app(argc, argv);
	std::setlocale(LC_NUMERIC, "C");                              // as the app does (see main.cpp)
	Languages english(QStringLiteral("en"));                      // as the app has: English, with its counted words
	load_typeface();
	::testing::InitGoogleTest(&argc, argv);
	const int result = RUN_ALL_TESTS();
	// There is no app.exec() here. Give the last offscreen window's Qt Quick
	// paint devices their deferred deletion before the application goes away.
	QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	return result;
}

// The report about the output in use: made in a thread, with what the app plays and how, and no
// title or file name in it (the listener hands it on).
TEST(App, AReportAboutTheOutputNamesNoMusic) {
	Shelf shelf("app-report");
	shelf.put("App Band - App Album (2020)/01 - Secret Title.wav", 6);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.playAlbum(album, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.3; }));
	playback.makeReport();
	EXPECT_TRUE(playback.reporting());
	ASSERT_TRUE(until([&] { return !playback.reporting(); }));
	const QString report = playback.report();
	EXPECT_TRUE(report.startsWith("Arietta ")) << report.toStdString();
	EXPECT_TRUE(report.contains("In the app (Qt ")) << report.toStdString();
	EXPECT_TRUE(report.contains("Playing: ")) << report.toStdString();
	EXPECT_TRUE(playback.eventsText().contains("source "));
	EXPECT_TRUE(playback.eventsText().contains("sent "));
	EXPECT_TRUE(report.contains("Playback events across outputs"));
	const QString path = QString::fromStdString((shelf.dir / "report.txt").generic_string());
	ASSERT_TRUE(playback.saveReport(QUrl::fromLocalFile(path)));
	QFile saved(path);
	ASSERT_TRUE(saved.open(QIODevice::ReadOnly));
	EXPECT_EQ(saved.readAll(), report.toUtf8());
	EXPECT_TRUE(report.contains("The way to the device: ")) << report.toStdString();
	EXPECT_FALSE(report.contains("Secret Title")) << report.toStdString();
	EXPECT_FALSE(report.contains("App Album")) << report.toStdString();
	EXPECT_FALSE(report.contains(QString::fromStdString(shelf.dir.generic_string()))) << report.toStdString();
	playback.stop();
}

#ifdef ARIETTA_FAKE_ALSA_PLUGIN
// "DSD over PCM" said of the system's default output is a word about the device that is the default
// then: it is kept with that device's name, and an older state file, which names none, asks for it
// again (the words went to whatever was the default later, which played them as noise).
TEST(App, DsdOverPcmOnTheDefaultOutputIsForOneDevice) {
	Shelf shelf("app-dop-default");
	// No PipeWire here, and ALSA's default device a stand-in of the tests' own: nothing is played.
	const QByteArray run_before = qgetenv("PIPEWIRE_RUNTIME_DIR"), remote_before = qgetenv("PIPEWIRE_REMOTE");
	const fs::path nothing = shelf.dir / "no-pipewire";
	fs::create_directories(nothing);
	qputenv("PIPEWIRE_RUNTIME_DIR", QByteArray::fromStdString(nothing.generic_string()));
	qunsetenv("PIPEWIRE_REMOTE");
	FakeDevices devices("app-dop-default", "");
	const std::string gone = devices.path("gone");                   // while it is there the device is not
	devices.as_default("{ type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  gone_file \"" + gone + "\" }");
	const arietta::DeviceCaps now = arietta::default_output_now();
	ASSERT_FALSE(now.id.empty());
	const auto state_with = [&](const char* output, const char* outputs) {
		QFile file(shelf.state);
		EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
		file.write(QByteArray(R"({"version":1,"queue":[],"index":-1,"position":0,"volumeDb":0,"repeat":0,"loudness":0,"output":)") + output + R"(,"outputs":)" + outputs + "}");
	};
	const auto kept = [&] {
		QFile file(shelf.state);
		EXPECT_TRUE(file.open(QIODevice::ReadOnly));
		return QJsonDocument::fromJson(file.readAll()).object();
	};
	{
		// Switched on with the version before: for no device in particular.
		state_with(R"({"kind":"default","id":"","dop":true})", R"({"default:":{"dop":true}})");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_FALSE(playback.dop());
		EXPECT_TRUE(playback.message().contains("Switch it on again")) << playback.message().toStdString();
		playback.setDop(true);
		EXPECT_TRUE(playback.dop());
		EXPECT_EQ(playback.dopFor(), QString::fromStdString(now.name));
	}
	EXPECT_EQ(kept().value("output").toObject().value("dopFor").toString(), QString::fromStdString(now.id));
	EXPECT_EQ(kept().value("outputs").toObject().value("default:").toObject().value("dopFor").toString(), QString::fromStdString(now.id));
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_TRUE(playback.dop());                                 // remembered, for that device
		EXPECT_EQ(playback.dopFor(), QString::fromStdString(now.name));
		EXPECT_FALSE(playback.message().contains("Switch it on again"));
		playback.chooseOutput("none", "");
		EXPECT_FALSE(playback.dop());
		EXPECT_EQ(playback.dopFor(), "");
		playback.setDop(true);                                       // an output chosen by its name is that one always
		EXPECT_TRUE(playback.dop());
		EXPECT_EQ(playback.dopFor(), "");
		playback.chooseOutput("default", "");
		EXPECT_TRUE(playback.dop());
		EXPECT_EQ(playback.dopFor(), QString::fromStdString(now.name));
	}
	{
		// Allowed for a DAC that is not the default now: it stays that DAC's, until it is said of this one.
		state_with(R"({"kind":"default","id":"","dop":true,"dopFor":"alsa_output.some-dac","dopName":"Some DAC"})", "{}");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_TRUE(playback.dop());
		EXPECT_EQ(playback.dopFor(), "Some DAC");
		playback.setDop(true);
		EXPECT_EQ(playback.dopFor(), QString::fromStdString(now.name));
		playback.setDop(false);
		EXPECT_FALSE(playback.dop());
		EXPECT_EQ(playback.dopFor(), "");
	}
	for (const char* foreign : {R"({"kind":"a-later-way","id":"x","name":"A DAC","dop":true})", R"({"kind":"pipewire","id":"","dop":true})"}) {
		// A way this Arietta does not know, or no device named: it plays to the default output, whatever that is, so the word is asked for anew.
		SCOPED_TRACE(foreign);
		state_with(foreign, "{}");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_EQ(playback.outputKind(), "default");
		EXPECT_FALSE(playback.dop());
		EXPECT_TRUE(playback.message().contains("Switch it on again")) << playback.message().toStdString();
	}
	{
		// An older file whose default output is chosen later on.
		state_with(R"({"kind":"none","id":"","dop":false})", R"({"default:":{"dop":true}})");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, {});
		EXPECT_EQ(playback.message(), "");
		playback.chooseOutput("default", "");
		EXPECT_FALSE(playback.dop());
		EXPECT_TRUE(playback.message().contains("Switch it on again")) << playback.message().toStdString();
		// No default device to say it of.
		std::ofstream(gone) << "gone";
		playback.setDop(true);
		EXPECT_FALSE(playback.dop());
		EXPECT_TRUE(playback.message().contains("cannot be told")) << playback.message().toStdString();
	}
	if (run_before.isNull()) qunsetenv("PIPEWIRE_RUNTIME_DIR");
	else qputenv("PIPEWIRE_RUNTIME_DIR", run_before);
	if (!remote_before.isNull()) qputenv("PIPEWIRE_REMOTE", remote_before);
}

// Where the way to the device is the one reason why it does not get what is in the file, the same device is offered
// directly, if it takes this file as it is; and where the system had turned it down, the music waits, not louder unasked.
TEST(App, ADeviceThatWouldGetTheFileAsItIsIsOfferedDirectly) {
	Shelf shelf("app-straight");
	shelf.put("App Band - App Album (2020)/03 - Long.wav", 30);
	const QByteArray run_before = qgetenv("PIPEWIRE_RUNTIME_DIR"), remote_before = qgetenv("PIPEWIRE_REMOTE");
	const fs::path nothing = shelf.dir / "no-pipewire";
	fs::create_directories(nothing);
	qputenv("PIPEWIRE_RUNTIME_DIR", QByteArray::fromStdString(nothing.generic_string()));
	qunsetenv("PIPEWIRE_REMOTE");
	FakeDevices devices("app-straight", "pcm.arietta_fake_straight { type arietta_fake  rates [ 8000 44100 ]  formats [ S32_LE ] }");
	devices.as_default("{ type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ] }");
	{
		LibraryStore library(shelf.db);
		library.rescan();
		library.waitForScan();
		arietta::DeviceCaps dac;
		dac.id = "arietta_fake_straight";
		dac.name = "Stand-in DAC";
		dac.rates = {96000};                                          // not this file's rate: nothing is gained
		dac.max_bits = 32;
		std::atomic<int> asked{0};
		const auto way = [&](const std::string&) {
			++asked;
			return dac;
		};
		const auto play = [&](Playback& playback) {
			playback.openPaths({QString::fromStdString((shelf.dir / "music/App Band - App Album (2020)/03 - Long.wav").generic_string())}, 0);
			return until([&] { return playback.playing() && playback.position() > 0.2; });
		};
		{
			Playback playback(&library, {}, {});
			playback.setDirectWay(way);
			ASSERT_TRUE(play(playback)) << playback.message().toStdString();
			ASSERT_FALSE(playback.bitPerfect());
			ASSERT_TRUE(until([&] { return asked > 0; }));
			QTest::qWait(600);
			EXPECT_TRUE(playback.straight().isEmpty()) << "a device without this file's rate";
			EXPECT_EQ(asked, 1) << "asked once for a device";
			playback.goStraight();                                    // nothing offered: nothing done
			EXPECT_EQ(playback.outputKind(), "default");
		}
		dac.rates = {8000, 44100, 96000};      // (the files here are of 8 kHz, which the default way has to change)
		{
			Playback playback(&library, {}, {});
			playback.setDirectWay(way);
			ASSERT_TRUE(play(playback));
			ASSERT_TRUE(until([&] { return !playback.straight().isEmpty(); }));
			EXPECT_EQ(playback.straight().value("name").toString(), "Stand-in DAC");
			EXPECT_FALSE(playback.straight().value("louder").toBool());
			// Something the listener wants done to the sound is done on the other way too.
			playback.setVolumeDb(-6);
			EXPECT_TRUE(until([&] { return playback.straight().isEmpty(); }));
			playback.setVolumeDb(0);
			ASSERT_TRUE(until([&] { return !playback.straight().isEmpty(); }));
			const double at = playback.position();
			playback.goStraight();
			EXPECT_EQ(playback.outputKind(), QString::fromStdString(arietta::route_kind(arietta::Route::Direct)));
			EXPECT_EQ(playback.outputId(), "arietta_fake_straight");
			EXPECT_TRUE(playback.message().contains("Stand-in DAC")) << playback.message().toStdString();
			EXPECT_TRUE(until([&] { return playback.playing() && !playback.paused() && playback.position() > at + 0.2; })) << "the music goes on where it was";
			EXPECT_TRUE(playback.straight().isEmpty());
		}
		{
			Playback playback(&library, {}, {});
			playback.setDirectWay(way, 0.4);
			ASSERT_TRUE(play(playback));
			ASSERT_TRUE(until([&] { return playback.straight().value("louder").toBool(); }));
			playback.goStraight();
			EXPECT_EQ(playback.outputId(), "arietta_fake_straight");
			EXPECT_GT(playback.position(), 0.2);
			QTest::qWait(300);                                        // (the place shown is up to a quarter of a second old)
			const double at = playback.position();
			for (int i = 0; i < 20; ++i) {
				QTest::qWait(20);
				ASSERT_FALSE(playback.playing() && !playback.paused()) << "not louder before the listener presses play";
			}
			EXPECT_NEAR(playback.position(), at, 0.05);
			EXPECT_TRUE(playback.message().contains("louder")) << playback.message().toStdString();
			playback.togglePause();
			EXPECT_TRUE(until([&] { return playback.playing() && !playback.paused() && playback.position() > at + 0.2; }));
			// Silent, and louder by the key: from silence on.
			playback.setVolumeDb(-100);
			ASSERT_TRUE(until([&] { return playback.volumeDb() <= -100; }));
			playback.stepVolume(1);
			EXPECT_TRUE(until([&] { return playback.volumeDb() > -60; }));
			playback.setVolumeDb(0);
			// Something switched on for the way straight to it would be at work there again: it is not offered then.
			playback.setMono(true);
			playback.chooseOutput("default", {});
			ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > at + 0.5; }));
			ASSERT_FALSE(playback.mono());
			QTest::qWait(2200);
			EXPECT_TRUE(playback.straight().isEmpty());
		}
	}
	if (run_before.isNull()) qunsetenv("PIPEWIRE_RUNTIME_DIR");
	else qputenv("PIPEWIRE_RUNTIME_DIR", run_before);
	if (!remote_before.isNull()) qputenv("PIPEWIRE_REMOTE", remote_before);
}

// "On" is a word about the device the music plays on. That is another than the system's default where
// the listener has moved Arietta there in the desktop's mixer, which the session manager keeps for
// the next start: until this was seen, the default was allowed DSD over PCM and the DAC was not.
// Run by pw_integration.py (the_app_keeps_dop_to_the_device_it_was_switched_on_for), in its private
// sound system: the default is "Loudspeakers", and Arietta's stream leads to "My DoP DAC".
TEST(App, DsdOverPcmIsForTheDeviceTheMusicPlaysOn) {
	const char* music = std::getenv("ARIETTA_PRIVATE_PW_DSD");
	if (!music) GTEST_SKIP() << "needs the private server of pw_integration.py";
	Shelf shelf("app-dop-moved");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, {});
	playback.open({QUrl::fromLocalFile(QString::fromLocal8Bit(music))});
	ASSERT_TRUE(until([&] { return playback.playing() && playback.pathText().contains("to My DoP DAC"); }, 10000)) << playback.pathText().toStdString();
	playback.setDop(true);
	EXPECT_EQ(playback.dopFor(), "My DoP DAC");
	EXPECT_TRUE(until([&] { return playback.pathText() == "DSD over PCM (DoP, 176.4 kHz) to My DoP DAC"; }, 10000)) << playback.pathText().toStdString();
	until([] { return false; }, 2000);
	// Nothing plays, and no stream says where it leads: the system's default is meant.
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	playback.setDop(true);
	EXPECT_EQ(playback.dopFor(), "Loudspeakers");
}

// A silent check of the output in use, from the app (engine/device_check.h): the session lets go
// of the device for it and takes it again afterwards, with the queue as it was. The device is a
// stand-in of the tests' own (tests/fake_alsa_device.h): nothing is heard anywhere.
TEST(App, ASilentCheckOfTheOutputInUse) {
	Shelf shelf("app-check");
	FakeDevices devices("app-check", "pcm.arietta_fake_app { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ] }");
	LibraryStore library(shelf.db);
	{
		// "No sound" and a player on the network have no device of this computer to check.
		Playback silent(&library, {}, nowhere());
		EXPECT_FALSE(silent.checkable());
		silent.checkOutput(false);
		EXPECT_FALSE(silent.checking());
		EXPECT_TRUE(silent.check().contains("Only a sound device of this computer")) << silent.check().toStdString();
	}
	OutputChoice choice;
	choice.kind = "alsa";
	choice.id = "arietta_fake_app";
	choice.given = true;
	Playback playback(&library, {}, choice);
	ASSERT_TRUE(playback.checkable());
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.queueAlbum(album, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	playback.checkOutput(false);
	EXPECT_TRUE(playback.checking());
	// While it runs, nothing plays and the output's settings wait: "play" played into nothing (and
	// counted what it heard) and went on on the device afterwards, and a setting of the output made
	// an ordinary session on the device the check held.
	playback.togglePause();
	EXPECT_TRUE(playback.message().contains("being checked")) << playback.message().toStdString();
	playback.playAlbum(album, 0);
	bool played = false;
	until([&] { return played = played || playback.playing(); }, 1500);   // (the time it would take to begin)
	EXPECT_FALSE(played);
	playback.setDop(true);
	EXPECT_TRUE(playback.message().contains("change this when")) << playback.message().toStdString();
	EXPECT_FALSE(playback.dop());
	ASSERT_TRUE(until([&] {
		played = played || playback.playing();
		return !playback.checking();
	}, 60000)) << playback.check().toStdString();
	EXPECT_FALSE(played);
	EXPECT_FALSE(playback.playing() && !playback.paused());
	const std::string said = playback.check().toStdString();
	if (std::getenv("ARIETTA_TEST_SHOW")) std::printf("%s", said.c_str());
	EXPECT_NE(said.find("The output: "), std::string::npos) << said;
	EXPECT_NE(said.find(" tried: "), std::string::npos) << said;
	EXPECT_NE(said.find("0 refused"), std::string::npos) << said;
	EXPECT_EQ(said.find("No such output"), std::string::npos) << said;
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.outputKind(), "alsa");
	// The device is the session's again: the album plays into it.
	playback.playAlbum(album, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.3; }, 10000)) << playback.message().toStdString();
	// While music plays, nothing is checked.
	playback.checkOutput(false);
	EXPECT_FALSE(playback.checking());
	EXPECT_TRUE(playback.check().contains("Pause or stop the music first")) << playback.check().toStdString();
	// Paused, the music lets go of the device for the check and stays where it was (a check was
	// refused while paused until 2026-12-07, with nothing beside its buttons to say why).
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.paused(); }));
	const double at = playback.position();
	playback.checkOutput(false);
	EXPECT_TRUE(playback.checking());
	ASSERT_TRUE(until([&] { return !playback.checking(); }, 60000)) << playback.check().toStdString();
	EXPECT_NE(playback.check().toStdString().find(" tried: "), std::string::npos) << playback.check().toStdString();
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_FALSE(playback.playing() && !playback.paused());   // nothing sounds after it
	EXPECT_NEAR(playback.position(), at, 0.3);
	playback.stop();
}

// The bit-perfect self-test of the output in use, from the app: on a stand-in card whose twin
// hears what it plays. As the check: only while nothing sounds, the queue as it was afterwards;
// the volume the listener set is part of what is tested.
TEST(App, TheSelfTestOfTheOutputInUse) {
	Shelf shelf("app-self-test");
	FakeDevices devices("app-self-test", "");
	const std::string heard = (devices.dir / "heard.raw").generic_string();
	std::ofstream((devices.dir / "devices.conf").generic_string(), std::ios::app)
	    << "pcm.arietta_fake_app_out { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  record \"" << heard << "\" }\n"
	    << "pcm.arietta_fake_app_in { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  listen \"" << heard << "\" }\n";
	LibraryStore library(shelf.db);
	{
		Playback silent(&library, {}, nowhere());
		silent.selfTest(QString());
		EXPECT_FALSE(silent.checking());
		EXPECT_TRUE(silent.check().contains("Only a sound device of this computer")) << silent.check().toStdString();
		// Nothing to record from where there is no device.
		bool listed = false;
		QObject::connect(&silent, &Playback::capturesChanged, [&] { listed = true; });
		silent.lookForCaptures();
		EXPECT_FALSE(silent.capturesKnown());   // not said to be none before it is known
		ASSERT_TRUE(until([&] { return listed; }));
		EXPECT_TRUE(silent.capturesKnown());
		EXPECT_TRUE(silent.captures().isEmpty());
	}
	OutputChoice choice;
	choice.kind = "alsa";
	choice.id = "arietta_fake_app_out";
	choice.given = true;
	Playback playback(&library, {}, choice);
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.queueAlbum(album, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	// Played directly, the device has no monitor: what is offered are this computer's inputs alone.
	bool listed = false;
	QObject::connect(&playback, &Playback::capturesChanged, [&] { listed = true; });
	playback.lookForCaptures();
	ASSERT_TRUE(until([&] { return listed; }));
	for (const QVariant& c : playback.captures()) EXPECT_FALSE(c.toMap().value("value").toString().isEmpty());
	playback.selfTest("arietta_fake_app_in");
	EXPECT_TRUE(playback.checking());
	EXPECT_TRUE(playback.selfTesting());
	ASSERT_TRUE(until([&] { return !playback.checking(); }, 60000)) << playback.check().toStdString();
	std::string said = playback.check().toStdString();
	if (std::getenv("ARIETTA_TEST_SHOW")) std::printf("%s", said.c_str());
	EXPECT_EQ(said.rfind("THIS IS HEARD", 0), 0u) << said;
	EXPECT_NE(said.find("24-bit / 48 kHz · 2 ch: bit-perfect"), std::string::npos) << said;
	EXPECT_NE(said.find("Every sample came back as it was sent"), std::string::npos) << said;
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.outputKind(), "alsa");
	// The volume down: the self-test plays at it, as music would.
	playback.setVolumeDb(-6);
	ASSERT_TRUE(until([&] { return std::abs(playback.volumeDb() + 6) < 0.01; }));
	playback.selfTest("arietta_fake_app_in");
	ASSERT_TRUE(until([&] { return !playback.checking(); }, 60000)) << playback.check().toStdString();
	said = playback.check().toStdString();
	EXPECT_NE(said.find("! a gain of -6.00 dB on every channel"), std::string::npos) << said;
	EXPECT_NE(said.find("Not everything came back as it was sent"), std::string::npos) << said;
	EXPECT_FALSE(playback.selfTesting());
	// While music plays, nothing is tested.
	playback.setVolumeDb(0);
	playback.playAlbum(album, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.3; }, 10000)) << playback.message().toStdString();
	playback.selfTest("arietta_fake_app_in");
	EXPECT_FALSE(playback.checking());
	EXPECT_TRUE(playback.check().contains("Pause or stop the music first")) << playback.check().toStdString();
	playback.stop();
}

// A sound card that goes for good while music plays (a USB DAC unplugged), seen from the window:
// the stand-in card vanishes as an unplugged one does and cannot be opened while its mark is
// there. One word of it, nothing playing, the queue and the place as they were; "play" tries it
// once and says why not; plugged in again, "play" goes on where it was heard. (No test of the app
// had an output that failed.)
TEST(App, AnOutputThatIsGoneForGood) {
	Shelf shelf("app-gone");
	const std::string gone = (test_files::temp_dir() / "app-gone-mark").generic_string();
	fs::remove(gone);
	FakeDevices devices("app-gone", "pcm.arietta_fake_gone { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  vanish_after 0.5  gone_file \"" + gone + "\" }");
	LibraryStore library(shelf.db);
	OutputChoice choice;
	choice.kind = "alsa";
	choice.id = "arietta_fake_gone";
	choice.given = true;
	Playback playback(&library, {}, choice);
	QStringList said;
	QObject::connect(&playback, &Playback::messageChanged, [&] {
		if (!playback.message().isEmpty()) said << playback.message();
	});
	auto failures = [&] { return (int)std::count_if(said.begin(), said.end(), [](const QString& m) { return m.contains("output failed"); }); };
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();
	playback.playAlbum(album, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.1; }, 10000)) << playback.message().toStdString();
	ASSERT_TRUE(until([&] { return fs::exists(gone) && !playback.playing(); }, 10000)) << playback.message().toStdString();
	until([] { return false; }, 300);
	EXPECT_EQ(failures(), 1) << said.join(" | ").toStdString();
	EXPECT_TRUE(playback.message().contains("gone")) << playback.message().toStdString();
	EXPECT_FALSE(playback.playing());
	EXPECT_EQ(playback.queue()->count(), 2);
	EXPECT_EQ(playback.currentIndex(), 0);
	const double place = playback.position();
	EXPECT_GT(place, 0.1) << "the place heard was not kept";
	EXPECT_LT(place, 1.5);
	// "Play" while it is gone: tried once, said, the place kept.
	said.clear();
	playback.togglePause();
	ASSERT_TRUE(until([&] { return !said.isEmpty(); }, 10000));
	until([] { return false; }, 500);
	EXPECT_FALSE(playback.playing());
	EXPECT_TRUE(said.join(" | ").contains("no device")) << said.join(" | ").toStdString();
	EXPECT_EQ(failures(), 0) << said.join(" | ").toStdString();
	EXPECT_EQ(playback.currentIndex(), 0);
	EXPECT_NEAR(playback.position(), place, 0.01);
	// Plugged in again: "play" goes on where it was heard.
	fs::remove(gone);
	playback.togglePause();
	ASSERT_TRUE(until([&] { return playback.playing(); }, 10000)) << playback.message().toStdString();
	EXPECT_EQ(playback.currentIndex(), 0);
	EXPECT_GE(playback.position(), place - 0.05) << "it began the track again";
	playback.stop();
}
#endif

// What was heard goes to the listener's own ListenBrainz account, and only after they gave a
// token the service takes: plays only, in the order heard, kept in the library while the service
// cannot be reached and sent once it can (also by the next start), one by one around a listen it
// refuses, and its limits kept to. The service here is the test's own.
// Listens the service took that the library cannot note as sent (its file held by another
// program's connection, a full disk) are said and sent again later: the library's fault left a
// reply's slot as an exception and ended Arietta while music played.
TEST(App, ListenBrainzWaitsWhereTheLibraryCannotNoteWhatWasSent) {
	Shelf shelf("app-listenbrainz-held");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	playback.setSetting("listenbrainzToken", "good-token-1");
	library.own().post_later(ListenBrainz::kService, 1700000000,
	                         R"({"listened_at": 1700000000, "track_metadata": {"artist_name": "Band", "track_name": "Song"}})");
	std::unique_ptr<arietta::Db> held;   // another program's connection to the library's file
	FakeCatalogue service;
	int taken = 0;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path != "/1/submit-listens") return {404, "{}"};
		if (++taken == 1) {
			held = std::make_unique<arietta::Db>(shelf.db.toStdString());
			held->exec("BEGIN EXCLUSIVE");
		}
		return {200, R"({"status": "ok"})"};
	};
	service.headers = "X-RateLimit-Remaining: 5\r\n";
	{
		ListenBrainz lb(&playback, &library);
		lb.setAddress(service.address());
		lb.setRetry(200);
		ASSERT_TRUE(lb.on());
		EXPECT_EQ(lb.waiting(), 1);
		ASSERT_TRUE(until([&] { return taken == 1 && lb.failed(); }, 20000)) << lb.said().toStdString();
		EXPECT_TRUE(lb.said().contains("could not note")) << lb.said().toStdString();
		EXPECT_EQ(lb.waiting(), 1);
		held->exec("COMMIT");
		held.reset();
		ASSERT_TRUE(until([&] { return lb.waiting() == 0; }, 10000)) << lb.said().toStdString();
		EXPECT_EQ(taken, 2);
		EXPECT_FALSE(lb.failed());
	}
	// A wait the service names is held to half an hour: seconds beyond 24 days, as milliseconds in
	// an int, came round to a wait below zero, and the listen went again at once, and again.
	int limited = 0;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path == "/1/submit-listens") ++limited;
		return {429, R"({"code": 429, "error": "slow down"})"};
	};
	service.headers = "X-RateLimit-Reset-In: 2147484\r\n";
	library.own().post_later(ListenBrainz::kService, 1700000100,
	                         R"({"listened_at": 1700000100, "track_metadata": {"artist_name": "Band", "track_name": "Later Song"}})");
	ListenBrainz limits(&playback, &library);
	limits.setAddress(service.address());
	ASSERT_TRUE(until([&] { return limited > 0; }, 10000));
	until([] { return false; }, 1000);
	EXPECT_EQ(limited, 1);
	EXPECT_EQ(limits.waiting(), 1);
}

// Listens that waited for an account the listener disconnected are never sent to the next one,
// also where the library could not let go of them at the disconnection (another program held it):
// they are let go of before anything is sent again. Each service does the same (forgetWhatWaited).
TEST(App, ListensOfADisconnectedAccountNeverGoToTheNext) {
	Shelf shelf("app-listenbrainz-forgotten");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	playback.setSetting("listenbrainzToken", "good-token-1");
	library.own().post_later(ListenBrainz::kService, 1700000000,
	                         R"({"listened_at": 1700000000, "track_metadata": {"artist_name": "Band", "track_name": "Old Song"}})");
	FakeCatalogue service;
	bool down = true;
	QList<QByteArray> sent;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path == "/1/validate-token") return {200, R"({"code": 200, "message": "Token valid.", "valid": true, "user_name": "next"})"};
		if (a.path != "/1/submit-listens") return {404, "{}"};
		if (down) return {503, R"({"error": "down"})"};
		sent << a.body;
		return {200, R"({"status": "ok"})"};
	};
	ListenBrainz lb(&playback, &library);
	lb.setAddress(service.address());
	lb.setRetry(200);
	ASSERT_TRUE(until([&] { return lb.waiting() == 1; }, 10000));
	{
		library.own().wait_at_most(100);
		arietta::Db held(shelf.db.toStdString());   // another program's connection to the library's file
		held.exec("BEGIN EXCLUSIVE");
		lb.forget();
		EXPECT_FALSE(lb.on());
		held.exec("COMMIT");
	}
	// A listen heard after the disconnection (as the next account's, once connected) is kept.
	const qint64 now = QDateTime::currentSecsSinceEpoch() + 5;
	library.own().post_later(ListenBrainz::kService, now,
	                         QStringLiteral(R"({"listened_at": %1, "track_metadata": {"artist_name": "Band", "track_name": "New Song"}})").arg(now).toStdString());
	down = false;
	lb.connectWith("good-token-1");
	ASSERT_TRUE(until([&] { return lb.on(); }, 10000)) << lb.said().toStdString();
	ASSERT_TRUE(until([&] { return !sent.isEmpty() && lb.waiting() == 0; }, 10000)) << lb.said().toStdString();
	for (const QByteArray& body : sent) EXPECT_FALSE(body.contains("Old Song")) << body.toStdString();
	EXPECT_TRUE(sent.join().contains("New Song"));
	EXPECT_FALSE(playback.setting("listenbrainzForgetUntil").isValid() && !playback.setting("listenbrainzForgetUntil").isNull());
}

// A token (ListenBrainz) or a session (Last.fm) that is no longer taken is given anew without
// disconnecting first: what waited meanwhile goes, where it is the same account, whatever the
// capitals of its name. Another account is never sent what waited for the one before.
TEST(App, AnAccountConnectedAgainIsSentOnlyWhatWaitedForItself) {
	const auto heard = [](const std::string& title) {
		arietta::Listened l;
		l.title = title;
		l.artist = "Band";
		l.path = "/music/x.flac";
		l.counted = true;
		l.seconds = l.duration = 200;
		return l;
	};
	for (const bool same : {true, false}) {
		SCOPED_TRACE(same ? "the same account" : "another account");
		const QByteArray next = same ? "Tester" : "somebody else";
		Shelf shelf("app-account-again");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		QByteArray good = "1";       // the token or session the service takes
		QStringList arrived;
		FakeCatalogue service;
		service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
			if (a.path == "/1/validate-token") return {200, R"({"code": 200, "valid": true, "user_name": ")" + (a.auth == "Token tok-1" ? QByteArray("tester") : next) + R"("})"};
			if (a.path == "/1/submit-listens") {
				if (a.auth != "Token tok-" + good) return {401, "{}"};
				for (const QJsonValue& v : QJsonDocument::fromJson(a.body).object().value("payload").toArray())
					arrived << v.toObject().value("track_metadata").toObject().value("track_name").toString();
				return {200, "{}"};
			}
			QMap<QString, QString> p;
			for (const auto& [n, v] : QUrlQuery(QString::fromUtf8(a.body)).queryItems(QUrl::FullyDecoded)) p[n] = v;
			if (p["method"] == "auth.getToken") return {200, R"({"token": "tok"})"};
			if (p["method"] == "auth.getSession") return {200, R"({"session": {"name": ")" + (good == "1" ? QByteArray("tester") : next) + R"(", "key": "sk-)" + good + R"("}})"};
			if (p["sk"] != "sk-" + good) return {403, R"({"error": 9, "message": "Invalid session key"})"};
			int n = 0;
			for (; p.contains(QStringLiteral("track[%1]").arg(n)); ++n) arrived << p[QStringLiteral("track[%1]").arg(n)];
			return {200, R"({"scrobbles": {"@attr": {"accepted": )" + QByteArray::number(n) + R"(, "ignored": 0}}})"};
		};
		{
			ListenBrainz lb(&playback, &library);
			lb.setAddress(service.address());
			lb.connectWith("tok-1");
			ASSERT_TRUE(until([&] { return lb.on() && !lb.busy(); }));
			good = "2";
			lb.listened(heard("One"));
			lb.listened(heard("Two"));
			ASSERT_TRUE(until([&] { return lb.failed() && lb.waiting() == 2; }));
			lb.connectWith("tok-2");
			ASSERT_TRUE(until([&] { return lb.user().toUtf8() == next; }));
			if (!same) EXPECT_TRUE(lb.said().contains("that waited for the account before will not be sent")) << lb.said().toStdString();
			lb.listened(heard("Three"));
			ASSERT_TRUE(until([&] { return lb.waiting() == 0 && arrived.contains("Three"); })) << lb.said().toStdString();
			EXPECT_EQ(arrived.join(", ").toStdString(), same ? "One, Two, Three" : "Three");
			EXPECT_FALSE(lb.failed());
		}
		arrived.clear();
		good = "1";
		LastFm fm(&playback, &library);
		fm.setKey("0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210");
		fm.setAddresses(service.address() + "/2.0/", service.address() + "/allow");
		fm.setAskEvery(50);
		fm.setOpenPage([](const QUrl&) { return true; });      // the listener allows it at once
		fm.connectAccount();
		ASSERT_TRUE(until([&] { return fm.on(); }));
		good = "2";
		fm.listened(heard("One"));
		fm.listened(heard("Two"));
		ASSERT_TRUE(until([&] { return fm.failed() && fm.waiting() == 2; }));
		EXPECT_FALSE(fm.said().contains("disconnect")) << fm.said().toStdString();       // that would throw away what waits
		fm.connectAccount();
		ASSERT_TRUE(until([&] { return fm.user().toUtf8() == next; }));
		if (!same) EXPECT_TRUE(fm.said().contains("that waited for the account before will not be sent")) << fm.said().toStdString();
		fm.listened(heard("Three"));
		ASSERT_TRUE(until([&] { return fm.waiting() == 0 && arrived.contains("Three"); })) << fm.said().toStdString();
		EXPECT_EQ(arrived.join(", ").toStdString(), same ? "One, Two, Three" : "Three");
	}
}

// Disconnected while another token is being looked at: nothing connects the account afterwards.
TEST(App, DisconnectedWhileATokenIsLookedAtItStaysSo) {
	Shelf shelf("app-token-checked");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	FakeCatalogue service;
	service.answer_asked = [&](const FakeCatalogue::Asked&) -> std::pair<int, QByteArray> { return {200, R"({"code": 200, "valid": true, "user_name": "tester", "token": "tok"})"}; };
	ListenBrainz lb(&playback, &library);
	lb.setAddress(service.address());
	lb.connectWith("tok-1");
	lb.forget();
	until([] { return false; }, 500);
	EXPECT_FALSE(lb.on());
	EXPECT_FALSE(lb.busy());
	bool opened = false;
	LastFm fm(&playback, &library);
	fm.setKey("0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210");
	fm.setAddresses(service.address() + "/2.0/", service.address() + "/allow");
	fm.setOpenPage([&](const QUrl&) { return opened = true; });
	fm.connectAccount();
	fm.forget();
	until([] { return false; }, 500);
	EXPECT_FALSE(opened);
	EXPECT_FALSE(fm.waitingForYou());
}

// The track that is heard as Arietta quits counts like any other: the library, ListenBrainz, Last.fm
// and the server it comes from are told, though the program ends. The objects are those of main.cpp,
// made and gone in its order. The accounts were gone before the session said what was heard, so every
// evening's last track was missing there; and the place to go on from is still the one it was left at.
TEST(App, TheTrackHeardAsAriettaQuitsIsSaidToEverybody) {
	Shelf shelf("app-quit-heard");
	shelf.put("Long Band - Long Album (2021)/01 - Long.wav", 32);
	{
		arietta::Library library(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(library, options);
	}
	FakeCatalogue down;            // both services: what they are to get waits in the library
	down.answer = [](const QString&) { return std::pair<int, QByteArray>{503, "{}"}; };
	FakeCatalogue server;
	const Bytes pcm((size_t)4 * 8000 * 2, 0), wav = test_files::wav(1, 8000, 16, pcm);
	const QByteArray song(reinterpret_cast<const char*>(wav.data()), (qsizetype)wav.size());
	int plays = 0;
	server.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		const QByteArray album = R"({"id": "al-1", "name": "Server Album", "artist": "Server Band", "songCount": 1, "song": [{"id": "so-1", "title": "Song", "artist": "Server Band", "albumId": "al-1", "track": 1, "duration": 4, "suffix": "wav"}]})";
		if (path.startsWith("/rest/stream.view")) return {200, song};
		if (path.startsWith("/System/")) return {404, ""};
		plays += path.startsWith("/rest/scrobble.view");
		QByteArray more;
		if (path.startsWith("/rest/getAlbumList2.view")) more = R"(, "albumList2": {"album": [)" + album + "]}";
		if (path.startsWith("/rest/getAlbum.view")) more = R"(, "album": )" + album;
		return {200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1")" + more + "}}"};
	};
	{
		QFile state(shelf.state);
		ASSERT_TRUE(state.open(QIODevice::WriteOnly));
		state.write(R"({"version": 1, "settings": {"listenbrainzToken": "tok", "listenbrainzUser": "tester", "lastfmSession": "sk-1", "lastfmUser": "tester",
		             "servers": [{"key": "k1", "product": "navidrome", "address": ")" + server.address().toLatin1() + R"(", "user": "me", "salt": "s", "token": "t"}]}})");
	}
	const auto a_run = [&](const std::function<void(LibraryStore&, Playback&, Servers&)>& hears) {
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		ListenBrainz listenbrainz(&playback, &library);
		listenbrainz.setAddress(down.address());
		LastFm lastfm(&playback, &library);
		lastfm.setKey("0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210");
		lastfm.setAddresses(down.address(), down.address());
		Servers servers(&playback, {});
		const auto ending = qScopeGuard([&playback] { playback.endSession(); });
		ASSERT_TRUE(listenbrainz.on() && lastfm.on());
		ASSERT_EQ(servers.kept()->count(), 1);
		hears(library, playback, servers);
	};
	a_run([&](LibraryStore& library, Playback& playback, Servers&) {
		qint64 album = 0;
		for (int i = 0; i < library.albums()->count(); ++i)
			if (library.albums()->value(i, "title").toString() == "Long Album") album = library.albums()->value(i, "albumId").toLongLong();
		playback.setSpeed(4);                                      // (quicker; Last.fm takes nothing shorter than 30 s)
		playback.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.1; }));
		ASSERT_TRUE(until([&] { return playback.position() > 17; }, 25000));      // (heard for more than half its length)
	});
	{
		arietta::Library library(shelf.db.toStdString());
		EXPECT_EQ(library.waiting(ListenBrainz::kService), 1);
		EXPECT_EQ(library.waiting(LastFm::kService), 1);
		for (const arietta::AlbumRow& a : library.albums({}))
			if (a.title == "Long Album") EXPECT_EQ(library.album_tracks(a.id, false).at(0).play_count, 1);
	}
	a_run([&](LibraryStore&, Playback& playback, Servers& servers) {
		// Where the one before was left: queue and place are as they were as it ended.
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 1; }));
		EXPECT_FALSE(playback.playing());
		playback.togglePause();
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 16.5; }));
		EXPECT_LT(playback.position(), 24);
		playback.setSpeed(1);
		servers.show("k1");
		ASSERT_TRUE(until([&] { return servers.albums()->count() == 1; }));
		servers.playAlbum("al-1");
		ASSERT_TRUE(until([&] { return playback.title() == "Song" && playback.position() > 2.6; }, 12000));
		EXPECT_EQ(plays, 0);
	});
	EXPECT_EQ(plays, 1);
}

// What was set for the output is kept as it was, whatever is still kept after the session has ended:
// the servers are waited for then for up to two seconds, in which the state's own timer, a phone or
// Last.fm may have the state written. Mono, the levels of a mix and the filter of DSD made into PCM
// were then written as those of a new output, and were gone at the next start.
TEST(App, WhatIsKeptAfterTheSessionHasEndedLeavesTheOutputsSettings) {
	Shelf shelf("app-quit-settings");
	LibraryStore library(shelf.db);
	QJsonObject as_it_ended;
	const auto outputs = [&] {
		QFile state(shelf.state);
		return state.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(state.readAll()).object().value("outputs").toObject() : QJsonObject();
	};
	{
		Playback playback(&library, shelf.state, nowhere());
		playback.setMono(true);
		playback.setMixLevels(-4.5, -6, true);
		playback.setDsdToPcm(1, true);
		playback.setCrossfeed(2);
		playback.setUpsampling(true);
		playback.setToDsd(128);
		playback.endSession();
		as_it_ended = outputs();
		ASSERT_EQ(as_it_ended.size(), 1);
		playback.setSetting("window", QVariantMap{{"x", 1}});
		EXPECT_EQ(QJsonDocument(outputs()).toJson().toStdString(), QJsonDocument(as_it_ended).toJson().toStdString());
	}
	Playback again(&library, shelf.state, nowhere());
	EXPECT_EQ(again.setting("window").toMap().value("x").toInt(), 1);
	EXPECT_TRUE(again.mono());
	EXPECT_EQ(again.mixCentre(), -4.5);
	EXPECT_EQ(again.mixSurrounds(), -6);
	EXPECT_TRUE(again.mixLfe());
	EXPECT_EQ(again.dsdFilter(), 1);
	EXPECT_TRUE(again.dsdUp());
	EXPECT_EQ(again.crossfeed(), 2);
	EXPECT_TRUE(again.upsampling());
	EXPECT_EQ(again.toDsd(), 128);
}

// ... and main.cpp ends the session after the window has gone and before any of those it tells.
TEST(App, TheSessionEndsBeforeThoseItTells) {
	std::ifstream in(fs::path(ARIETTA_SOURCE_DIR) / "src" / "app" / "main.cpp");
	const std::string text((std::istreambuf_iterator<char>(in)), {});
	if (text.empty()) GTEST_SKIP() << "the sources are not here";
	const size_t end = text.find("playback.endSession();");
	ASSERT_NE(end, std::string::npos) << "the session ends with `playback`, after everybody who is to be told of the last track";
	for (const char* who : {"\tListenBrainz listenbrainz(", "\tLastFm lastfm(", "\tServers servers("}) {
		const size_t made = text.find(who);
		ASSERT_NE(made, std::string::npos) << who;
		EXPECT_LT(made, end) << who << ": made after it, so gone before it";
	}
	EXPECT_GT(text.find("\tQQmlApplicationEngine engine;"), end) << "the window would be shown an empty session as it goes";
}

// What the services answer is read up to a mebibyte, as every other answer from the web is: one without an end was
// held whole in memory, for as long as it went on.
TEST(App, AnAnswerWithoutAnEndIsLetGoOfByTheServicesToo) {
	Shelf shelf("app-services-endless");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	FakeCatalogue service;
	service.answer_asked = [](const FakeCatalogue::Asked&) -> std::pair<int, QByteArray> { return {200, QByteArray(64 << 20, ' ')}; };
	const auto let_go_of = [&](const QString& path) {
		ASSERT_TRUE(until([&] { return !service.sent.isEmpty(); }, 10000));
		const qint64 taken = service.sent.last();
		const qint64 unread = service.sent_to_one_who_reads_nothing(path);
		if (unread < 0 || unread > (qint64(40) << 20))
			std::printf("(what was sent says nothing of what was read here: %lld bytes to a reader that read nothing)\n", (long long)unread);
		else
			EXPECT_LT(taken, qint64(40) << 20) << "the whole answer was taken";
		service.sent.clear();
	};
	LastFm fm(&playback, &library);
	fm.setKey("0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210");
	fm.setAddresses(service.address() + "/2.0/", service.address() + "/allow");
	fm.setOpenPage([](const QUrl&) { return true; });
	fm.connectAccount();
	ASSERT_TRUE(until([&] { return fm.failed(); }, 20000)) << fm.said().toStdString();
	let_go_of("/2.0/");
	ListenBrainz lb(&playback, &library);
	lb.setAddress(service.address());
	lb.connectWith("good-token-1");
	ASSERT_TRUE(until([&] { return !lb.busy(); }, 20000));
	EXPECT_FALSE(lb.on());
	EXPECT_TRUE(lb.failed());
	let_go_of("/1/validate-token");
}

// What was heard is scrobbled to the listener's own Last.fm account: only in a build with the
// project's key, only after the listener allowed Arietta on Last.fm's page (the session asked for
// until they did), by Last.fm's rule (longer than 30 seconds, half or four minutes heard), every
// request signed as Last.fm checks it, kept in the library while Last.fm cannot be reached, and
// stopped where Last.fm no longer takes the session. The service here is the test's own.
TEST(App, WhatWasHeardIsScrobbledToLastFm) {
	Shelf shelf("app-lastfm");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	qint64 album = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "App Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_NE(album, 0);

	const QString key = "0123456789abcdef0123456789abcdef", secret = "fedcba9876543210fedcba9876543210";
	// The signature: names in order, each with its value, the secret behind, MD5; `format` left out.
	EXPECT_EQ(LastFm::signature({{"method", "auth.getToken"}, {"api_key", key}, {"format", "json"}}, secret),
	          QString::fromLatin1(QCryptographicHash::hash(("api_key" + key + "methodauth.getToken" + secret).toUtf8(), QCryptographicHash::Md5).toHex()));

	FakeCatalogue service;
	QMap<QString, int> ignore;               // by the track's name: why
	QByteArrayList odd;                      // what the next requests to scrobble are answered with instead
	bool down = false, session_gone = false;
	int not_yet = 2, bad_signatures = 0;
	QList<QMap<QString, QString>> calls;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.method != "POST") return {405, "{}"};
		QMap<QString, QString> p;
		std::map<QString, QString> signed_;
		for (const auto& [n, v] : QUrlQuery(QString::fromUtf8(a.body)).queryItems(QUrl::FullyDecoded)) {
			p[n] = v;
			if (n != "api_sig") signed_[n] = v;
		}
		calls.push_back(p);
		if (p.value("api_key") != key || p.value("format") != "json") return {403, R"({"error": 10, "message": "Invalid API key"})"};
		if (p.value("api_sig") != LastFm::signature(signed_, secret)) {
			++bad_signatures;
			return {403, R"({"error": 13, "message": "Invalid method signature supplied"})"};
		}
		const QString m = p.value("method");
		if (m == "auth.getToken") return {200, R"({"token": "tok-1"})"};
		if (m == "auth.getSession") {
			if (p.value("token") != "tok-1") return {403, R"({"error": 4, "message": "Invalid token"})"};
			if (not_yet-- > 0) return {403, R"({"error": 14, "message": "Unauthorized Token - This token has not been authorized"})"};
			return {200, R"({"session": {"name": "tester", "key": "sk-1", "subscriber": 0}})"};
		}
		if (down) return {503, "<html>down</html>"};
		if (session_gone || p.value("sk") != "sk-1") return {403, R"({"error": 9, "message": "Invalid session key - Please re-authenticate"})"};
		if (m == "track.updateNowPlaying") return {200, R"({"nowplaying": {}})"};
		if (m == "track.scrobble" && !odd.isEmpty()) return {200, odd.takeFirst()};
		if (m == "track.scrobble") {
			// Each with why it was ignored, if it was; a single one is no list.
			QByteArrayList each;
			int ignored = 0;
			for (int i = 0; p.contains(QString("track[%1]").arg(i)); ++i) {
				const int why = ignore.value(p.value(QString("track[%1]").arg(i)));
				ignored += why != 0;
				each << R"({"track": {"#text": "x"}, "ignoredMessage": {"code": ")" + QByteArray::number(why) + R"(", "#text": ""}})";
			}
			return {200, R"({"scrobbles": {"@attr": {"accepted": )" + QByteArray::number(each.size() - ignored) + R"(, "ignored": )" + QByteArray::number(ignored) + R"(}, "scrobble": )" + (each.size() == 1 ? each[0] : "[" + each.join(",") + "]") + "}}"};
		}
		return {400, R"({"error": 3, "message": "Invalid Method"})"};
	};
	const auto of = [&](const QString& method) {
		QList<QMap<QString, QString>> out;
		for (const auto& c : calls)
			if (c.value("method") == method) out.push_back(c);
		return out;
	};

	// A build without the key asks nobody and offers nothing.
	{
		LastFm none(&playback, &library);
		none.setKey(QString(), QString());
		none.setAddresses(service.address() + "/2.0/", service.address() + "/allow");
		EXPECT_FALSE(none.available());
		none.connectAccount();
		until([] { return false; }, 200);
		EXPECT_TRUE(service.asked.isEmpty());
	}

	auto fm = std::make_unique<LastFm>(&playback, &library);
	fm->setKey(key, secret);
	fm->setAddresses(service.address() + "/2.0/", service.address() + "/allow");
	fm->setAskEvery(100);
	fm->setRetry(200);
	fm->setPlayingNowAfter(300);
	QList<QUrl> opened;
	fm->setOpenPage([&](const QUrl& u) { opened << u; return true; });
	ASSERT_TRUE(fm->available());
	EXPECT_FALSE(fm->on());

	// Connecting: a token, Last.fm's page with it in the browser, the session once it is allowed.
	fm->connectAccount();
	ASSERT_TRUE(until([&] { return fm->waitingForYou(); })) << fm->said().toStdString();
	ASSERT_EQ(opened.size(), 1);
	EXPECT_EQ(opened[0].path(), "/allow");
	EXPECT_EQ(QUrlQuery(opened[0]).queryItemValue("token"), "tok-1");
	EXPECT_EQ(QUrlQuery(opened[0]).queryItemValue("api_key"), key);
	ASSERT_TRUE(until([&] { return fm->on(); }, 10000)) << fm->said().toStdString();
	EXPECT_FALSE(fm->waitingForYou());
	EXPECT_EQ(fm->user(), "tester");
	EXPECT_EQ(of("auth.getSession").size(), 3);
	EXPECT_EQ(playback.setting("lastfmSession").toString(), "sk-1");
	for (const FakeCatalogue::Asked& a : service.asked) EXPECT_TRUE(a.agent.startsWith("Arietta/")) << a.agent.toStdString();

	// "Now playing" a moment into a track that plays.
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return !of("track.updateNowPlaying").isEmpty(); }, 8000));
	EXPECT_EQ(of("track.updateNowPlaying")[0].value("track"), "First");
	EXPECT_EQ(of("track.updateNowPlaying")[0].value("artist"), "App Band");
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 8000));
	// The album's tracks are a second and a half long: Last.fm's rule leaves them out.
	until([] { return false; }, 300);
	EXPECT_TRUE(of("track.scrobble").isEmpty());
	EXPECT_EQ(fm->waiting(), 0);

	const auto heard = [](const std::string& title, const std::string& artist, bool counted, double duration = 200, const std::string& path = "/music/x.flac") {
		arietta::Listened l;
		l.title = title;
		l.artist = artist;
		l.album = "Some Album";
		l.path = path;
		l.counted = counted;
		l.seconds = l.duration = duration;
		return l;
	};
	// Not to be scrobbled: a moment, a track of 30 seconds, a station, a track without an artist.
	fm->listened(heard("A Moment", "Somebody", false));
	fm->listened(heard("Short", "Somebody", true, 30));
	fm->listened(heard("On The Air", "Somebody", true, 200, "https://radio.example/live"));
	fm->listened(heard("Nobody's", "", true));
	EXPECT_EQ(fm->waiting(), 0);

	// Last.fm down: the scrobbles wait, then go in one request in the order heard, a + kept a +.
	down = true;
	fm->listened(heard("One + Two", "Band", true));
	fm->listened(heard("Three", "Band", true));
	ASSERT_TRUE(until([&] { return fm->failed() && fm->waiting() == 2; })) << fm->said().toStdString();
	down = false;
	ASSERT_TRUE(until([&] { return fm->waiting() == 0; }, 10000)) << fm->said().toStdString();
	const QMap<QString, QString> last = of("track.scrobble").back();
	EXPECT_EQ(last.value("track[0]"), "One + Two");
	EXPECT_EQ(last.value("track[1]"), "Three");
	EXPECT_EQ(last.value("artist[1]"), "Band");
	EXPECT_EQ(last.value("album[0]"), "Some Album");
	EXPECT_EQ(last.value("duration[0]"), "200");
	EXPECT_NEAR(last.value("timestamp[0]").toDouble(), (double)QDateTime::currentSecsSinceEpoch() - 200, 30);
	EXPECT_EQ(last.value("sk"), "sk-1");
	EXPECT_EQ(bad_signatures, 0);

	EXPECT_EQ(fm->said(), "Everything heard is scrobbled.");

	// An answer that does not say what became of each: none counts as sent. They go one by one, and what is beyond a day's
	// number waits.
	for (const QByteArray& answer : {QByteArray(R"({"scrobbles": {"scrobble": {"ignoredMessage": {"code": "5"}}}})"), QByteArray(R"({"scrobbles": {"scrobble": null}})"),
	                                 QByteArray(R"({"scrobbles": {"@attr": {"accepted": 1, "ignored": 1}}})"), QByteArray(R"({"scrobbles": {"scrobble": [null, {"ignoredMessage": {"code": "0"}}]}})"),
	                                 QByteArray(R"({"scrobbles": {"@attr": {"accepted": "0", "ignored": "2"}, "scrobble": [{}, {}]}})"),
	                                 QByteArray(R"({"scrobbles": {"@attr": {"accepted": "2", "ignored": "0"}, "scrobble": [{"ignoredMessage": {"code": "0"}}, {}]}})"),
	                                 QByteArray(R"({"scrobbles": {"@attr": {"accepted": "2", "ignored": "?"}}})"), QByteArray(R"({"scrobbles": {"@attr": {"accepted": 2}}})"),
	                                 QByteArray(R"({"scrobbles": {"@attr": {"accepted": 1, "ignored": 1}, "scrobble": [{"ignoredMessage": {"code": "0"}}, {"ignoredMessage": {"code": "0"}}]}})"),
	                                 QByteArray(R"({"scrobbles": {"scrobble": [{"ignoredMessage": {"code": "0"}}, {"ignoredMessage": {"code": "none"}}]}})")}) {
		SCOPED_TRACE(answer.toStdString());
		down = true;
		fm->listened(heard("Partly", "Band", true));
		fm->listened(heard("Told", "Band", true));
		ASSERT_TRUE(until([&] { return fm->failed() && fm->waiting() == 2; })) << fm->said().toStdString();
		const qsizetype before = of("track.scrobble").size();
		odd = {answer};
		down = false;
		ASSERT_TRUE(until([&] { return fm->waiting() == 0; }, 10000)) << fm->said().toStdString();
		const auto sent = of("track.scrobble").mid(before);
		ASSERT_GE(sent.size(), 3);
		EXPECT_EQ(sent[sent.size() - 3].value("track[1]"), "Told");
		EXPECT_EQ(sent[sent.size() - 2].value("track[0]"), "Partly");
		EXPECT_FALSE(sent[sent.size() - 2].contains("track[1]"));
		EXPECT_EQ(sent.back().value("track[0]"), "Told");
	}
	// Nor one by itself: it waits, and is asked about again.
	odd = {R"({"scrobbles": {"scrobble": null}})", R"({"scrobbles": {}})"};
	const qsizetype asked_before = of("track.scrobble").size();
	fm->listened(heard("Alone", "Band", true));
	ASSERT_TRUE(until([&] { return of("track.scrobble").size() >= asked_before + 3 && fm->waiting() == 0; }, 10000)) << fm->said().toStdString();
	EXPECT_EQ(of("track.scrobble").size(), asked_before + 3);

	// Taken by Last.fm and ignored: for good, or beyond what it takes in a day.
	fm->setRetry(10);
	down = true;
	ignore = {{"Too Old", 3}, {"One Too Many", 5}};
	fm->listened(heard("Too Old", "Band", true));
	fm->listened(heard("Fine", "Band", true));
	fm->listened(heard("One Too Many", "Band", true));
	ASSERT_TRUE(until([&] { return fm->failed() && fm->waiting() == 3; })) << fm->said().toStdString();
	down = false;
	ASSERT_TRUE(until([&] { return fm->waiting() == 1; }, 10000)) << fm->said().toStdString();
	EXPECT_TRUE(fm->failed());
	EXPECT_TRUE(fm->said().contains("no more scrobbles today")) << fm->said().toStdString();
	EXPECT_TRUE(fm->said().contains("did not take 1 scrobble")) << fm->said().toStdString();
	ignore.clear();                                                 // the next day
	ASSERT_TRUE(until([&] { return fm->waiting() == 0; }, 10000)) << fm->said().toStdString();
	EXPECT_EQ(of("track.scrobble").back().value("track[0]"), "One Too Many");
	EXPECT_FALSE(of("track.scrobble").back().contains("track[1]"));
	fm->setRetry(200);

	// A session Last.fm no longer takes stops the sending; what waits stays.
	session_gone = true;
	fm->listened(heard("Four", "Band", true));
	ASSERT_TRUE(until([&] { return fm->failed() && fm->said().contains("no longer"); })) << fm->said().toStdString();
	EXPECT_EQ(fm->waiting(), 1);

	// Forgetting: the session and what waits.
	fm->forget();
	EXPECT_FALSE(fm->on());
	EXPECT_EQ(fm->waiting(), 0);
	EXPECT_TRUE(playback.setting("lastfmSession").toString().isEmpty());
	EXPECT_EQ(bad_signatures, 0);
}

TEST(App, WhatWasHeardGoesToListenBrainz) {
	Shelf shelf("app-listenbrainz");
	// A track whose tags hold the catalogue's ids (one of them nonsense), not played: told of directly.
	{
		const fs::path tagged = shelf.dir / "music" / "Tagged" / "song.flac";
		fs::create_directories(tagged.parent_path());
		test_files::write_file("app-listenbrainz/music/Tagged/song.flac", test_files::flac_tagged({{"TITLE", "Tagged Song"}, {"ARTIST", "Tag Band"}, {"ALBUM", "Tag Album"}, {"TRACKNUMBER", "4"},
		                                                        {"MUSICBRAINZ_TRACKID", "0D3F3A1C-5E0B-4E3A-9C1B-2B6B8E2F7A10"},
		                                                        {"MUSICBRAINZ_ALBUMID", "not-an-id"}, {"ISRC", "GB-AAA-99-00001"}}));
		arietta::Library lib(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const std::vector<arietta::TrackRow> tagged = library.own().file_tracks((shelf.dir / "music" / "Tagged" / "song.flac").generic_string());
	ASSERT_EQ(tagged.size(), 1u);
	qint64 album = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "App Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_NE(album, 0);

	FakeCatalogue service;
	bool down = false, refuse_token = false;
	int limit_once = 0;
	service.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path == "/1/validate-token") {
			if (a.auth == "Token good-token-1") return {200, R"({"code": 200, "message": "Token valid.", "valid": true, "user_name": "tester"})"};
			return {200, R"({"code": 200, "message": "Token invalid.", "valid": false})"};
		}
		if (a.path != "/1/submit-listens" || a.method != "POST") return {404, "{}"};
		if (down) return {503, R"({"error": "down"})"};
		if (refuse_token || a.auth != "Token good-token-1") return {401, R"({"code": 401, "error": "Invalid authorization token."})"};
		if (limit_once > 0) {
			--limit_once;
			return {429, R"({"code": 429, "error": "slow down"})"};
		}
		if (a.body.contains("Refused Song")) return {400, R"({"code": 400, "error": "something in it"})"};
		return {200, R"({"status": "ok"})"};
	};
	service.headers = "X-RateLimit-Reset-In: 1\r\n";
	const auto submitted = [&](const QString& type) {
		QList<QJsonObject> out;
		for (const FakeCatalogue::Asked& a : service.asked)
			if (a.path == "/1/submit-listens") {
				const QJsonObject all = QJsonDocument::fromJson(a.body).object();
				if (all.value("listen_type").toString() == type) out.push_back(all);
			}
		return out;
	};
	const auto names = [](const QJsonObject& all) {
		QStringList n;
		for (const QJsonValue& l : all.value("payload").toArray()) n << l.toObject().value("track_metadata").toObject().value("track_name").toString();
		return n;
	};

	auto lb = std::make_unique<ListenBrainz>(&playback, &library);
	lb->setAddress(service.address());
	lb->setRetry(200);
	lb->setPlayingNowAfter(300);

	// Without a token nothing is sent, nothing is kept to be sent.
	EXPECT_FALSE(lb->on());
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 8000));
	until([] { return false; }, 300);
	EXPECT_TRUE(service.asked.isEmpty());
	EXPECT_EQ(lb->waiting(), 0);

	// What is no token is not even asked about; a token the service does not know is not kept.
	lb->connectWith("not a token!");
	EXPECT_TRUE(lb->failed());
	EXPECT_TRUE(service.asked.isEmpty());
	lb->connectWith("wrong-token");
	ASSERT_TRUE(until([&] { return !lb->busy(); }));
	EXPECT_FALSE(lb->on());
	EXPECT_TRUE(lb->failed());
	EXPECT_TRUE(lb->said().contains("does not know")) << lb->said().toStdString();
	lb->connectWith(" good-token-1 ");
	ASSERT_TRUE(until([&] { return !lb->busy(); }));
	ASSERT_TRUE(lb->on());
	EXPECT_EQ(lb->user(), "tester");
	EXPECT_FALSE(lb->failed());
	EXPECT_EQ(playback.setting("listenbrainzToken").toString(), "good-token-1");
	// The file that keeps the token is the listener's alone. (On Windows Qt's permissions are not
	// the system's access list, and the state's folder in the user's own AppData is theirs already.)
	playback.saveState();
#ifndef _WIN32
	EXPECT_EQ(QFileInfo(shelf.state).permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther), QFileDevice::Permissions());
#endif

	// The service is down: the album is heard, a few seconds in "playing now" is said (and lost),
	// and the two plays wait in the library.
	down = true;
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing(); }));
	ASSERT_TRUE(until([&] { return !playback.playing(); }, 8000));
	ASSERT_TRUE(until([&] { return lb->waiting() == 2 && lb->failed(); })) << lb->waiting() << " " << lb->said().toStdString() << " asked " << service.asked.size();
	EXPECT_TRUE(lb->said().contains("cannot be reached")) << lb->said().toStdString();
	const QList<QJsonObject> now = submitted("playing_now");
	ASSERT_GE(now.size(), 1);
	EXPECT_EQ(names(now[0]), QStringList{"First"});
	EXPECT_FALSE(now[0].value("payload").toArray()[0].toObject().contains("listened_at"));
	// Up again: both go in one request, in the order heard, with what is known of them.
	down = false;
	ASSERT_TRUE(until([&] { return lb->waiting() == 0; }, 10000));
	const QList<QJsonObject> imports = submitted("import");
	ASSERT_FALSE(imports.isEmpty());
	EXPECT_EQ(names(imports.back()), (QStringList{"First", "Second"}));
	{
		const QJsonArray payload = imports.back().value("payload").toArray();
		const QJsonObject first = payload[0].toObject(), second = payload[1].toObject();
		EXPECT_LE(first.value("listened_at").toInteger(), second.value("listened_at").toInteger());
		EXPECT_NEAR((double)first.value("listened_at").toInteger(), (double)QDateTime::currentSecsSinceEpoch(), 30);
		const QJsonObject m = first.value("track_metadata").toObject();
		EXPECT_EQ(m.value("artist_name").toString(), "App Band");
		EXPECT_EQ(m.value("release_name").toString(), "App Album");
		const QJsonObject info = m.value("additional_info").toObject();
		EXPECT_EQ(info.value("media_player").toString(), "Arietta");
		EXPECT_EQ(info.value("submission_client").toString(), "Arietta");
		EXPECT_NEAR(info.value("duration_ms").toDouble(), 1500, 50);
		EXPECT_EQ(info.value("tracknumber").toInt(), 1);
	}
	for (const FakeCatalogue::Asked& a : service.asked) EXPECT_TRUE(a.agent.startsWith("Arietta/")) << a.agent.toStdString();

	// What is not to be sent: a moment of a track, a station, a track without an artist.
	const auto heard = [](const std::string& title, const std::string& artist, bool counted, const std::string& path = "/music/x.flac", int64_t track = 0) {
		arietta::Listened l;
		l.title = title;
		l.artist = artist;
		l.album = "Some Album";
		l.path = path;
		l.counted = counted;
		l.seconds = l.duration = 200;
		l.library_track = track;
		return l;
	};
	const int asked_before = (int)service.asked.size();
	lb->listened(heard("A Moment", "Somebody", false));
	lb->listened(heard("On The Air", "Somebody", true, "https://radio.example/live"));
	lb->listened(heard("Nobody's", "", true));
	EXPECT_EQ(lb->waiting(), 0);
	until([] { return false; }, 200);
	EXPECT_EQ((int)service.asked.size(), asked_before);

	// The catalogue's ids from the tags, those that are ids.
	lb->listened(heard("Tagged Song", "Tag Band", true, tagged[0].path, tagged[0].id));
	ASSERT_TRUE(until([&] { return lb->waiting() == 0 && !submitted("single").isEmpty(); }));
	{
		const QJsonObject info = submitted("single").back().value("payload").toArray()[0].toObject().value("track_metadata").toObject().value("additional_info").toObject();
		EXPECT_EQ(info.value("recording_mbid").toString(), "0d3f3a1c-5e0b-4e3a-9c1b-2b6b8e2f7a10");
		EXPECT_FALSE(info.contains("release_mbid"));
		EXPECT_EQ(info.value("isrc").toString(), "GBAAA9900001");
		EXPECT_EQ(info.value("tracknumber").toInt(), 4);
	}

	// One listen the service refuses: the others go one by one around it.
	down = true;
	lb->listened(heard("Before", "Somebody", true));
	lb->listened(heard("Refused Song", "Somebody", true));
	lb->listened(heard("After", "Somebody", true));
	ASSERT_TRUE(until([&] { return lb->waiting() == 3 && lb->failed(); }));
	const int singles_before = (int)submitted("single").size();
	down = false;
	ASSERT_TRUE(until([&] { return lb->waiting() == 0; }, 10000));
	{
		QStringList taken;
		const QList<QJsonObject> singles = submitted("single");
		for (int i = singles_before; i < singles.size(); ++i) taken << names(singles[i]);
		EXPECT_EQ(taken, (QStringList{"Before", "Refused Song", "After"}));   // the refused one asked about once, by itself
		EXPECT_TRUE(lb->said().contains("Everything heard is sent")) << lb->said().toStdString();
	}

	// Asked to wait (429): it waits as long as the service says, then sends.
	limit_once = 1;
	const qint64 limited_at = service.clock.elapsed();
	lb->listened(heard("Patient Song", "Somebody", true));
	ASSERT_TRUE(until([&] { return lb->waiting() == 0; }, 10000));
	EXPECT_GE(service.asked.back().at - limited_at, 900);

	// A token the service no longer takes: nothing more is sent, what waits stays...
	refuse_token = true;
	lb->listened(heard("Waiting Song", "Somebody", true));
	ASSERT_TRUE(until([&] { return lb->failed() && lb->said().contains("no longer takes"); }));
	EXPECT_EQ(lb->waiting(), 1);
	// ... and goes at the next start, if the service takes the token again by then.
	refuse_token = false;
	lb.reset();
	lb = std::make_unique<ListenBrainz>(&playback, &library);
	lb->setAddress(service.address());
	EXPECT_TRUE(lb->on());
	EXPECT_EQ(lb->user(), "tester");
	EXPECT_EQ(lb->waiting(), 1);
	ASSERT_TRUE(until([&] { return lb->waiting() == 0; }, 8000));
	EXPECT_EQ(names(submitted("single").back()), QStringList{"Waiting Song"});

	// Forgotten: the token, and what was waiting with it.
	down = true;
	lb->setRetry(60000);
	lb->listened(heard("Never Sent", "Somebody", true));
	ASSERT_TRUE(until([&] { return lb->failed(); }));
	EXPECT_EQ(lb->waiting(), 1);
	lb->forget();
	EXPECT_FALSE(lb->on());
	EXPECT_EQ(lb->waiting(), 0);
	EXPECT_TRUE(lb->said().contains("will not be sent")) << lb->said().toStdString();
	EXPECT_EQ(playback.setting("listenbrainzToken").toString(), "");
	playback.stop();
}

// Stations looked for in the directory: nothing is asked before a search; the search says what
// it is and who asks; what comes back is read as anybody's words (addresses that are not http or
// https, entries twice, names that look like markup); a station is kept with what the directory
// says of it; playing one tells the directory. Against a directory of the test's own.
TEST(App, StationsAreFoundInTheDirectory) {
	FakeCatalogue directory;
	directory.answer = [](const QString& path) -> std::pair<int, QByteArray> {
		if (path.startsWith("/json/url/")) return {200, "{\"ok\": true}"};
		if (!path.startsWith("/json/stations/search")) return {404, "no"};
		if (path.contains("name=broken")) return {500, "down"};
		if (path.contains("name=nonsense")) return {200, "{\"not\": \"a list\""};
		return {200, R"json([
			{"stationuuid": "aaaa-1", "name": "Jazz Radio One", "url": "http://one.example/listen.pls", "url_resolved": "http://one.example/stream",
			 "homepage": "https://one.example/", "tags": "jazz,smooth jazz,,swing,bebop,cool jazz", "countrycode": "fr", "codec": "MP3", "bitrate": 128},
			{"stationuuid": "aaaa-2", "name": "  Only   Given  ", "url": "https://two.example/live", "url_resolved": "", "tags": "", "countrycode": "", "codec": "AAC", "bitrate": 64000},
			{"stationuuid": "aaaa-3", "name": "Not A Stream", "url": "ftp://three.example/x", "url_resolved": "file:///etc/passwd"},
			{"stationuuid": "aaaa-1", "name": "Jazz Radio One Again", "url_resolved": "http://one.example/other"},
			{"stationuuid": "aaaa-4", "name": "<img src=\"http://tracker.example/x.png\">Marked", "url_resolved": "http://four.example/s", "homepage": "javascript:alert(1)"},
			{"name": "No Id", "url_resolved": "http://five.example/s"},
			17, "text", null
		])json"};
	};
	Shelf shelf("app-directory");
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	StationFinder finder(&library, &playback);
	finder.setAddress(directory.address());
	EXPECT_TRUE(directory.asked.isEmpty());

	finder.search("  jazz ");
	EXPECT_TRUE(finder.busy());
	ASSERT_TRUE(until([&] { return !finder.busy(); }));
	ASSERT_EQ(directory.asked.size(), 1);
	const QString asked = directory.asked[0].path;
	EXPECT_TRUE(asked.startsWith("/json/stations/search?name=jazz&limit=60&hidebroken=true&order=clickcount&reverse=true")) << asked.toStdString();
	EXPECT_TRUE(directory.asked[0].agent.startsWith("Arietta/")) << directory.asked[0].agent.toStdString();
	RowModel* found = finder.found();
	ASSERT_EQ(found->count(), 3);
	EXPECT_EQ(found->value(0, "name").toString(), "Jazz Radio One");
	EXPECT_EQ(found->value(0, "url").toString(), "http://one.example/stream");             // the address resolved
	EXPECT_EQ(found->value(0, "genre").toString(), "jazz, smooth jazz, swing, bebop");    // four at most
	EXPECT_EQ(found->value(0, "country").toString(), "FR");
	EXPECT_EQ(found->value(0, "kbps").toInt(), 128);
	EXPECT_EQ(found->value(1, "name").toString(), "Only Given");
	EXPECT_EQ(found->value(1, "url").toString(), "https://two.example/live");              // the one given
	EXPECT_EQ(found->value(1, "kbps").toInt(), 64);                                        // bits, said as kilobits
	EXPECT_EQ(found->value(2, "name").toString(), "<img src=\"http://tracker.example/x.png\">Marked");   // words, shown as plain text
	EXPECT_EQ(found->value(2, "homepage").toString(), "");
	EXPECT_EQ(finder.said(), QString::fromUtf8("3 stations with “jazz” in their name."));
	EXPECT_FALSE(finder.failed());

	// By genre.
	finder.search("jazz", true);
	ASSERT_TRUE(until([&] { return !finder.busy(); }));
	EXPECT_TRUE(directory.asked.last().path.startsWith("/json/stations/search?tag=jazz&")) << directory.asked.last().path.toStdString();
	EXPECT_TRUE(finder.said().contains("in their genres"));

	// Kept: in the library's stations with its genre, and marked as kept among those found.
	EXPECT_FALSE(found->value(0, "kept").toBool());
	finder.keep(0);
	ASSERT_EQ(library.stations()->count(), 1);
	EXPECT_EQ(library.stations()->value(0, "name").toString(), "Jazz Radio One");
	EXPECT_EQ(library.stations()->value(0, "url").toString(), "http://one.example/stream");
	EXPECT_EQ(library.stations()->value(0, "genre").toString(), "jazz, smooth jazz, swing, bebop");
	EXPECT_TRUE(found->value(0, "kept").toBool());
	{
		arietta::Library check(shelf.db.toStdString());
		arietta::StationRow kept;
		ASSERT_TRUE(check.station(library.stations()->value(0, "stationId").toLongLong(), kept));
		EXPECT_EQ(kept.source, "radio-browser:aaaa-1");
		EXPECT_EQ(kept.homepage, "https://one.example/");
		EXPECT_EQ(kept.country, "FR");
	}
	library.removeStation(library.stations()->value(0, "stationId").toLongLong());
	ASSERT_TRUE(until([&] { return !found->value(0, "kept").toBool(); }));

	// Played: it plays, and the directory is told (its counts of what is played).
	finder.play(1);
	ASSERT_TRUE(until([&] { return directory.asked_for("/json/url/") == 1; }));
	EXPECT_EQ(directory.asked.last().path, "/json/url/aaaa-2");
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 1; }));
	EXPECT_EQ(playback.queue()->value(0, "title").toString(), "Only Given");
	playback.stop();
	// Queued: not told.
	finder.queue(0, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	EXPECT_EQ(directory.asked_for("/json/url/"), 1);

	// A directory that fails, or answers nonsense: said, nothing found.
	finder.search("broken");
	ASSERT_TRUE(until([&] { return !finder.busy(); }));
	EXPECT_TRUE(finder.failed());
	EXPECT_TRUE(finder.said().contains("could not be reached (it answered 500)")) << finder.said().toStdString();
	EXPECT_EQ(found->count(), 0);
	finder.search("nonsense");
	ASSERT_TRUE(until([&] { return !finder.busy(); }));
	EXPECT_FALSE(finder.failed());
	EXPECT_EQ(found->count(), 0);
	EXPECT_TRUE(finder.said().startsWith(QString::fromUtf8("No station of the directory has “nonsense”"))) << finder.said().toStdString();
	// Nothing typed: nothing asked.
	const qsizetype before = directory.asked.size();
	finder.search("   ");
	EXPECT_FALSE(finder.busy());
	EXPECT_EQ(directory.asked.size(), before);
}

// Every program that can write to a terminal sets it to UTF-8 first: on Windows the console has a
// code page of its own (437 or 852 where nothing else is set), and arietta-endpoint, which did not,
// printed "ASIO®" as "ASIO┬«" and every "·" between the parts of a format as "┬╖" (2026-12-15).
TEST(App, EveryProgramWritesUtf8ToAConsole) {
	const fs::path src = fs::path(ARIETTA_SOURCE_DIR) / "src";
	if (!fs::is_directory(src)) GTEST_SKIP() << "the sources are not here";
	const std::vector<std::string> programs = {"cli/main.cpp", "cli/endpoint_main.cpp", "cli/library_main.cpp", "app/main.cpp"};
	std::set<std::string> mains;
	for (const auto& e : fs::recursive_directory_iterator(src)) {
		if (e.path().extension() != ".cpp") continue;
		std::ifstream in(e.path());
		const std::string text((std::istreambuf_iterator<char>(in)), {});
		if (text.find("\nint main(") != std::string::npos) mains.insert(fs::relative(e.path(), src).generic_string());
	}
	for (const std::string& p : programs) {
		EXPECT_TRUE(mains.count(p)) << p << " has no main";
		std::ifstream in(src / p);
		const std::string text((std::istreambuf_iterator<char>(in)), {});
		EXPECT_NE(text.find("cli::prepare_console();"), std::string::npos) << p << " writes to a terminal without setting it to UTF-8";
		mains.erase(p);
	}
	// The one that writes only to its maker, through a pipe, in bytes of its own.
	mains.erase("library/probe_main.cpp");
	EXPECT_TRUE(mains.empty()) << "a program this test does not know: " << *mains.begin();
}

// Every text item of the window says how its text is to be read. Left to guess, Qt reads text
// that looks like markup as markup, and a name with a picture in it ("<img src=http://...>",
// which anybody can put into a file's tags, a cue sheet or a station's song titles) made the
// window fetch that address. Names are shown as plain text; the few lines that are styled on
// purpose say so and put names in with their < and & made harmless.
// Every setting the app keeps (Playback::setting, setSetting) is one a backup takes along or one
// it leaves behind on purpose (profile_backup.h), and every key named there is one the app uses.
// A backup took a list written once, and settings added after it (rows closer together, the
// picture's colour behind "now playing") were dropped from every backup without a word.
TEST(App, EverySettingIsTakenAlongOrLeftBehindOnPurpose) {
	const fs::path dir = fs::path(ARIETTA_SOURCE_DIR) / "src" / "app";
	if (!fs::is_directory(dir)) GTEST_SKIP() << "the sources are not here";
	std::set<std::string> along, behind, used;
	for (const char* key : arietta::settings_taken_along()) along.insert(key);
	for (const char* key : arietta::settings_left_behind()) {
		EXPECT_FALSE(along.count(key)) << key << " is both taken along and left behind";
		behind.insert(key);
	}
	static const std::regex call(R"(\b(setting|setSetting)\(([^,)]*))");
	static const std::regex word("\"(\\w+)\"");
	for (const fs::directory_entry& e : fs::recursive_directory_iterator(dir)) {
		const std::string ext = e.path().extension().string();
		if (ext != ".cpp" && ext != ".h" && ext != ".qml" && ext != ".js") continue;
		std::ifstream in(e.path());
		int number = 0;
		for (std::string line; std::getline(in, line);) {
			++number;
			for (std::sregex_iterator it(line.begin(), line.end(), call), end; it != end; ++it) {
				std::string first = (*it)[2].str();
				if (first.find("QString&") != std::string::npos) continue;         // the functions themselves
				if (const size_t q = first.find('?'); q != std::string::npos) first = first.substr(q);
				int keys = 0;
				for (std::sregex_iterator w(first.begin(), first.end(), word), none; w != none; ++w, ++keys) used.insert((*w)[1].str());
				EXPECT_GT(keys, 0) << e.path().filename().string() << ":" << number << ": a setting whose name is not written out: " << line;
			}
		}
	}
	ASSERT_GT(used.size(), 20u);
	for (const std::string& key : used)
		EXPECT_TRUE(along.count(key) || behind.count(key)) << "the setting \"" << key << "\" is neither taken along by a backup nor left behind on purpose (profile_backup.cpp)";
	for (const std::string& key : along) EXPECT_TRUE(used.count(key)) << key << " is taken along but no setting of the app";
	for (const std::string& key : behind) EXPECT_TRUE(used.count(key)) << key << " is left behind but no setting of the app";
}

TEST(App, NamesAreNeverReadAsMarkup) {
	const fs::path dir = fs::path(ARIETTA_SOURCE_DIR) / "src" / "app" / "qml";
	if (!fs::is_directory(dir)) GTEST_SKIP() << "the sources are not here";
	int items = 0;
	for (const fs::directory_entry& e : fs::directory_iterator(dir)) {
		if (e.path().extension() != ".qml") continue;
		std::ifstream in(e.path());
		std::vector<std::string> lines;
		for (std::string line; std::getline(in, line);) lines.push_back(line);
		static const std::regex opener(R"(^\s*(Text|TextEdit)\s*\{)");
		for (size_t i = 0; i < lines.size(); ++i) {
			if (!std::regex_search(lines[i], opener)) continue;
			++items;
			// The item's lines, to its closing brace (braces in strings and comments left out).
			int depth = 0;
			std::string body;
			for (size_t k = i; k < lines.size(); ++k) {
				char quote = 0;
				bool closed = false;
				for (size_t j = 0; j < lines[k].size(); ++j) {
					const char c = lines[k][j];
					if (quote) {
						if (c == '\\') ++j;
						else if (c == quote) quote = 0;
					} else if (c == '"' || c == '\'' || c == '`') {
						quote = c;
					} else if (c == '/' && j + 1 < lines[k].size() && lines[k][j + 1] == '/') {
						break;
					} else if (c == '{') {
						++depth;
					} else if (c == '}' && --depth == 0) {
						closed = true;
						break;
					}
				}
				body += lines[k] + "\n";
				if (closed) break;
			}
			EXPECT_NE(body.find("textFormat"), std::string::npos) << e.path().filename().string() << ":" << i + 1 << " shows text without saying how it is read";
		}
	}
	EXPECT_GT(items, 40);
	// The base of the app's own words is plain text, and so everything made of it.
	std::ifstream label(dir / "Label2.qml");
	const std::string text((std::istreambuf_iterator<char>(label)), std::istreambuf_iterator<char>());
	EXPECT_NE(text.find("textFormat: Text.PlainText"), std::string::npos);
}

// The desktop entry and what software centres read (AppStream) pass the checks distributions run
// on them, and the entry speaks the window's languages. Three notes wait for the project's public address (ids of reverse-domain form for the
// program and its developer, a homepage) and are the only ones allowed until then.
TEST(App, TheDesktopEntryAndTheSoftwareCentresTextAreValid) {
#ifdef _WIN32
	GTEST_SKIP() << "a desktop entry and AppStream are for Linux desktops";
#else
	const fs::path source(ARIETTA_SOURCE_DIR);
	if (!fs::is_directory(source / "packaging")) GTEST_SKIP() << "the sources are not here";
	// The desktop entry speaks every language the window speaks (translations/arietta_XX.ts): what
	// kind of program it is, its description, its keywords and each action's name. Until
	// 2026-12-12 a desktop in German listed Arietta's actions in English.
	{
		std::ifstream in(source / "packaging" / ARIETTA_APP_ID ".desktop.in");
		std::vector<std::string> lines;
		for (std::string line; std::getline(in, line);) lines.push_back(line);
		size_t languages = 0;
		for (const auto& file : fs::directory_iterator(source / "translations")) {
			const std::string name = file.path().filename().string();
			if (!name.starts_with("arietta_") || !name.ends_with(".ts") || name == "arietta_en.ts") continue;
			const std::string language = name.substr(8, name.size() - 11);
			++languages;
			std::string group;
			std::set<std::string> wanted, have;
			for (const std::string& line : lines) {
				if (line.starts_with("[")) group = line;
				const size_t equals = line.find('=');
				if (line.starts_with("#") || equals == std::string::npos) continue;
				const std::string key = line.substr(0, equals);
				if (key == "GenericName" || key == "Comment" || key == "Keywords" || (key == "Name" && group != "[Desktop Entry]"))
					wanted.insert(group + key);
				if (key.ends_with("[" + language + "]")) have.insert(group + key.substr(0, key.size() - language.size() - 2));
			}
			for (const std::string& w : wanted) EXPECT_TRUE(have.count(w)) << w << " has nothing in " << language;
		}
		EXPECT_GT(languages, 0u);
	}
	const auto run = [](const std::string& line, std::string& out) {
		out.clear();
		std::FILE* p = popen((line + " 2>&1").c_str(), "r");
		if (!p) return -1;
		char buffer[512];
		while (std::fgets(buffer, sizeof buffer, p)) out += buffer;
		const int status = pclose(p);
		return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	};
	std::string out;
	bool checked = false;
	if (run("command -v desktop-file-validate", out) == 0) {
		const fs::path entry = fs::path(test_files::temp_dir()) / ARIETTA_APP_ID ".desktop";
		std::ifstream in(source / "packaging" / ARIETTA_APP_ID ".desktop.in");
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		const std::string exec = "@ARIETTA_EXEC@";
		for (size_t at; (at = text.find(exec)) != std::string::npos;) text.replace(at, exec.size(), "\"/usr/bin/arietta\"");
		std::ofstream(entry) << text;
		EXPECT_EQ(run("desktop-file-validate '" + entry.string() + "'", out), 0) << out;
		EXPECT_EQ(out, "") << out;
		checked = true;
	}
	if (run("command -v appstreamcli", out) == 0) {
		run("appstreamcli validate --no-net --pedantic '" + (source / "packaging" / ARIETTA_APP_ID ".metainfo.xml").string() + "'", out);
		std::istringstream lines(out);
		for (std::string line; std::getline(lines, line);) {
			if (line.rfind("E:", 0) == 0 || line.rfind("W:", 0) == 0 || line.rfind("I:", 0) == 0 || line.rfind("P:", 0) == 0)
				// (The one pedantic note allowed: an id with a capital, as many on Flathub have.)
				EXPECT_NE(line.find("cid-contains-uppercase-letter"), std::string::npos) << line;
		}
		checked = true;
	}
	if (!checked) GTEST_SKIP() << "neither desktop-file-validate nor appstreamcli is installed";
#endif
}

// A long track left in the middle goes on there when the listener starts it again (from its
// album's page or from the queue), not when it comes up after the track before it; "previous"
// takes it to its beginning, and with the setting off every track begins at its beginning.
TEST(App, ALongTrackGoesOnWhereItWasLeft) {
	Shelf shelf("app-go-on");
	shelf.put("App Band - App Album (2020)/03 - Long.wav", 21 * 60);
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.rescan();
	library.waitForScan();
	ASSERT_TRUE(until([&] { return !library.scanning() && library.albums()->count() == 1; }));
	const qint64 album = library.albums()->value(0, "albumId").toLongLong();

	// Left ten minutes in.
	playback.playAlbum(album, 2);
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.position() > 0.1; }, 8000));
	EXPECT_LT(playback.position(), 5);
	playback.seek(600);
	ASSERT_TRUE(until([&] { return playback.position() > 600.2; }, 8000));
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	// (the library notes it in the window's thread, when the session says the track was left)
	qint64 long_track = 0;
	for (const arietta::QueueItem& q : library.albumItems(album, false))
		if (q.title == "Long") long_track = q.library_track;
	ASSERT_GT(long_track, 0);
	ASSERT_TRUE(until([&] { return library.leftOff(long_track) > 600; }));
	EXPECT_LT(library.leftOff(long_track), 602);

	// Started again from its album's page: from there, and the bar says so.
	playback.playAlbum(album, 2);
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.playing() && playback.position() > 600; }, 8000));
	EXPECT_TRUE(playback.message().contains("goes on at 10:0")) << playback.message().toStdString();
	// "Previous" takes it to its beginning.
	playback.previous();
	ASSERT_TRUE(until([&] { return playback.position() > 0.1 && playback.position() < 5; }, 8000));
	// Left again, further on; then started from the queue.
	playback.seek(700);
	ASSERT_TRUE(until([&] { return playback.position() > 700.2; }, 8000));
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing() && library.leftOff(long_track) > 700; }));
	playback.playEntry(playback.queue()->value(2, "entryId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 700; }, 8000));
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));

	// Played on to from the track before it: from its beginning.
	playback.playAlbum(album, 1);
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.position() > 0.1; }, 8000));
	EXPECT_LT(playback.position(), 5);
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	// A moment of it from its beginning is no place to go on from.
	ASSERT_TRUE(until([&] { return library.leftOff(long_track) == 0; }));

	// With the setting off: noted nowhere, begun at the beginning.
	playback.playAlbum(album, 2);
	ASSERT_TRUE(until([&] { return playback.title() == "Long" && playback.position() > 0.1; }, 8000));
	playback.seek(600);
	ASSERT_TRUE(until([&] { return playback.position() > 600.2; }, 8000));
	playback.setSetting("goOn", false);
	playback.stop();
	ASSERT_TRUE(until([&] { return !playback.playing(); }));
	until([] { return false; }, 300);
	EXPECT_EQ(library.leftOff(long_track), 0);
	playback.setSetting("goOn", true);
}

// Classical music by work: the composers, a composer's works with their recordings, and a
// recording played or queued in the order of its movements, whatever the order on the disc.
TEST(App, AComposersWorksArePlayedByRecording) {
	Shelf shelf("app-works");
	const auto put = [&](const std::string& name, std::vector<std::pair<std::string, std::string>> fields) {
		const fs::path path = shelf.dir / "music" / "Ninth" / name;
		fs::create_directories(path.parent_path());
		fields.insert(fields.end(), {{"ALBUM", "Ninth"}, {"ARTIST", "An Orchestra"}, {"DATE", "1963"}});
		test_files::write_file("app-works/music/Ninth/" + name, test_files::flac_tagged(fields));
	};
	put("01.flac", {{"TITLE", "Scherzo"}, {"TRACKNUMBER", "1"}, {"COMPOSER", "Some Composer"}, {"WORK", "Symphony No. 9"}, {"MOVEMENTNUMBER", "2"}});
	put("02.flac", {{"TITLE", "Allegro"}, {"TRACKNUMBER", "2"}, {"COMPOSER", "Some Composer"}, {"WORK", "Symphony No. 9"}, {"MOVEMENTNUMBER", "1"}});
	put("03.flac", {{"TITLE", "Encore"}, {"TRACKNUMBER", "3"}});
	{
		arietta::Library lib(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	ASSERT_EQ(library.composers()->count(), 1);
	EXPECT_EQ(library.composers()->value(0, "name").toString(), "Some Composer");
	library.showComposer(library.composers()->value(0, "personId").toLongLong());
	EXPECT_EQ(library.composerName(), "Some Composer");
	// The work, then the piece that names none (the encore has no composer, so it is not here).
	ASSERT_EQ(library.composerWorks()->count(), 1);
	EXPECT_EQ(library.composerWorks()->value(0, "work").toString(), "Symphony No. 9");
	EXPECT_EQ(library.composerWorks()->value(0, "albumTitle").toString(), "Ninth");
	EXPECT_EQ(library.composerWorks()->value(0, "performers").toString(), "An Orchestra");
	EXPECT_EQ(library.composerWorks()->value(0, "year").toInt(), 1963);
	EXPECT_EQ(library.composerWorks()->value(0, "count").toInt(), 2);
	const QVariantList recording = library.composerWorks()->value(0, "tracks").toList();
	const auto titles = [&] {
		QStringList out;
		for (int i = 0; i < playback.queue()->count(); ++i) out << playback.queue()->value(i, "title").toString();
		return out;
	};
	playback.queueTracks(recording, false);
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	EXPECT_EQ(titles(), (QStringList{"Allegro", "Scherzo"}));
	playback.playTracks(recording);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.queue()->count() == 2; }));
	EXPECT_EQ(titles(), (QStringList{"Allegro", "Scherzo"}));
	playback.stop();

	// A composer named on another track now: the list follows at the next reading.
	library.own().correct(library.own().file_tracks((shelf.dir / "music" / "Ninth" / "03.flac").generic_string()).at(0).id, "composer", "Some Composer");
	library.rescan();
	ASSERT_TRUE(until([&] { return library.composerWorks()->count() == 2; }, 10000));
	EXPECT_EQ(library.composerWorks()->value(1, "work").toString(), "");
	EXPECT_EQ(library.composerWorks()->value(1, "count").toInt(), 1);
}

// Of LRCLIB's records of a search, the one that is the song, and its times only where its length
// is the song's.
TEST(App, TheRecordOfASongsWordsIsChosenByItsNamesAndLength) {
	const auto record = [](const char* title, const char* artist, double seconds, const char* timed, const char* plain) {
		QJsonObject r{{"trackName", title}, {"artistName", artist}, {"duration", seconds}, {"instrumental", false}};
		r.insert("syncedLyrics", timed ? QJsonValue(timed) : QJsonValue());
		r.insert("plainLyrics", plain ? QJsonValue(plain) : QJsonValue());
		return r;
	};
	bool timed = false;
	const QJsonArray records{record("Song", "Other Band", 200, "[00:01.00]other", "other"), record("Song (Live)", "Band", 200, "[00:01.00]live", "live"),
	                         record("song", "BAND", 260, "[00:01.00]long", "long"), record("Song", "Band", 201.5, nullptr, "near plain"),
	                         record("Söng", "Band", 199, "[00:01.00]near", "near")};
	EXPECT_EQ(pick_lyrics_record(records, "Song", "Band", 200, timed).value("plainLyrics").toString(), "near");
	EXPECT_TRUE(timed);
	// None near with times: the words alone of one near.
	EXPECT_EQ(pick_lyrics_record(QJsonArray{records[2], records[3]}, "Song", "Band", 200, timed).value("plainLyrics").toString(), "near plain");
	EXPECT_FALSE(timed);
	// None near at all: the words alone of any, never its times.
	EXPECT_EQ(pick_lyrics_record(QJsonArray{records[2]}, "Song", "Band", 200, timed).value("plainLyrics").toString(), "long");
	EXPECT_FALSE(timed);
	EXPECT_TRUE(pick_lyrics_record(QJsonArray{records[0], records[1]}, "Song", "Band", 200, timed).isEmpty());
	EXPECT_TRUE(pick_lyrics_record(QJsonArray{QJsonValue("nonsense"), QJsonValue(3)}, "Song", "Band", 200, timed).isEmpty());
}

// The words of a song whose files have none, looked up in LRCLIB when asked (here a stand-in the
// test serves): what is sent, the search where the song's own record is not found, the words kept
// beside the library and shown, the lines moved where their times are off, forgotten when asked;
// a song without words; and LRCLIB's word to wait kept to.
TEST(App, TheWordsOfASongAreLookedUpOnlineWhenAsked) {
	Shelf shelf("app-lyrics-online");
	shelf.put("Words Band - Words Album (2021)/01 - Sung & Said + More.wav", 30);
	{
		arietta::Library lib(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	LyricsLookup lyrics(&playback);
	FakeCatalogue lrclib;
	lyrics.setAddress(lrclib.address());
	int instrumental = 0;
	lrclib.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		if (a.path.startsWith("/api/get?")) {
			if (instrumental) return {200, R"({"id": 7, "trackName": "Sung & Said + More", "artistName": "Words Band", "duration": 30, "instrumental": true, "plainLyrics": null, "syncedLyrics": null})"};
			return {404, R"({"message": "Failed to find specified track", "name": "TrackNotFound", "statusCode": 404})"};
		}
		if (a.path.startsWith("/api/search?"))
			return {200, R"([{"trackName": "Sung & Said + More", "artistName": "Other Band", "duration": 30, "syncedLyrics": "[00:01.00]Wrong", "plainLyrics": "Wrong"},
			                 {"trackName": "sung & said + more", "artistName": "WORDS BAND", "duration": 31, "instrumental": false, "syncedLyrics": "[00:01.00]One\n[00:02.50]Two", "plainLyrics": "One\nTwo"}])"};
		return {404, "{}"};
	};
	qint64 album = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "Words Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_NE(album, 0);
	playback.playAlbum(album);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Sung & Said + More"; }));
	arietta::TrackRef ref;
	ASSERT_TRUE(until([&] { return playback.lyricsRef(ref); }));
	EXPECT_TRUE(playback.lyrics().isEmpty());

	lyrics.lookUp();
	ASSERT_TRUE(until([&] { return playback.lyrics().size() == 2; }, 10000)) << lyrics.said().toStdString();
	ASSERT_EQ(lrclib.asked.size(), 2);
	const QString get = lrclib.asked[0].path;
	EXPECT_TRUE(get.contains("track_name=Sung%20%26%20Said%20%2B%20More")) << get.toStdString();
	EXPECT_TRUE(get.contains("artist_name=Words%20Band")) << get.toStdString();
	EXPECT_TRUE(get.contains("album_name=Words%20Album")) << get.toStdString();
	EXPECT_TRUE(get.contains("duration=30")) << get.toStdString();
	EXPECT_TRUE(lrclib.asked[0].agent.startsWith("Arietta/")) << lrclib.asked[0].agent.toStdString();
	EXPECT_TRUE(lrclib.asked[1].path.startsWith("/api/search?"));
	EXPECT_TRUE(playback.lyricsTimed());
	EXPECT_EQ(playback.lyricsFrom(), "LRCLIB");
	EXPECT_EQ(playback.lyrics()[0].toMap().value("text").toString(), "One");
	EXPECT_DOUBLE_EQ(playback.lyrics()[0].toMap().value("at").toDouble(), 1.0);
	const QString kept = playback.lyricsFolder() + "/" + kept_lyrics_name(ref);
	EXPECT_TRUE(QFile::exists(kept));
	EXPECT_FALSE(lyrics.failed());

	// The lines a quarter of a second later, kept for the song; and back as the file says.
	playback.shiftLyrics(0.25);
	EXPECT_DOUBLE_EQ(playback.lyricsShift(), 0.25);
	EXPECT_DOUBLE_EQ(playback.lyrics()[0].toMap().value("at").toDouble(), 1.25);
	EXPECT_DOUBLE_EQ(playback.lyrics()[1].toMap().value("at").toDouble(), 2.75);
	EXPECT_EQ(playback.setting("lyricsShifts").toMap().value(kept_lyrics_name(ref)).toDouble(), 0.25);
	playback.lookForLyricsAgain();
	ASSERT_TRUE(until([&] { return playback.lyrics().size() == 2; }));
	EXPECT_DOUBLE_EQ(playback.lyrics()[0].toMap().value("at").toDouble(), 1.25);
	playback.shiftLyrics(0);
	EXPECT_DOUBLE_EQ(playback.lyrics()[0].toMap().value("at").toDouble(), 1.0);
	EXPECT_TRUE(playback.setting("lyricsShifts").toMap().isEmpty());

	// Forgotten: the kept file goes, and with it the words.
	lyrics.forget();
	ASSERT_TRUE(until([&] { return playback.lyrics().isEmpty(); }));
	EXPECT_FALSE(QFile::exists(kept));

	// A song LRCLIB knows as one without words: said, nothing kept.
	instrumental = 1;
	lyrics.lookUp();
	ASSERT_TRUE(until([&] { return !lyrics.busy() && lyrics.said().contains("without words"); }, 10000)) << lyrics.said().toStdString();
	EXPECT_FALSE(QFile::exists(kept));

	// An answer longer than any song's words is let go of as it comes, and said so: it was said to
	// be "an answer Arietta does not understand".
	lrclib.answer_asked = [](const FakeCatalogue::Asked&) -> std::pair<int, QByteArray> { return {200, QByteArray(64 << 20, ' ')}; };
	lyrics.lookUp();
	ASSERT_TRUE(until([&] { return !lyrics.busy() && lyrics.failed(); }, 10000)) << lyrics.said().toStdString();
	EXPECT_TRUE(lyrics.said().contains("too long")) << lyrics.said().toStdString();
	ASSERT_TRUE(until([&] { return !lrclib.sent.isEmpty(); }, 5000));
	const qint64 taken = lrclib.sent.last();
	const qint64 unread = lrclib.sent_to_one_who_reads_nothing("/api/get?x");
	if (unread < 0 || unread > (qint64(40) << 20))
		std::printf("(what was sent says nothing of what was read here: %lld bytes to a reader that read nothing)\n", (long long)unread);
	else
		EXPECT_LT(taken, qint64(40) << 20) << "the whole answer was taken";

	// Told to wait: nothing is asked before that time.
	lrclib.answer_asked = [](const FakeCatalogue::Asked&) -> std::pair<int, QByteArray> { return {429, R"({"scope": "ip"})"}; };
	lrclib.headers = "Retry-After: 30\r\n";
	lyrics.lookUp();
	ASSERT_TRUE(until([&] { return !lyrics.busy() && lyrics.failed(); }, 10000));
	EXPECT_TRUE(lyrics.said().contains("30 seconds")) << lyrics.said().toStdString();
	const qsizetype asked = lrclib.asked.size();
	lyrics.lookUp();
	EXPECT_FALSE(lyrics.busy());
	EXPECT_TRUE(lyrics.said().contains("wait")) << lyrics.said().toStdString();
	until([] { return false; }, 100);
	EXPECT_EQ(lrclib.asked.size(), asked);
	playback.stop();
}

// A program of the listener's own: its command split into words, the files and the folder put in
// as whole words (no shell), and the program started in the folder from a track's or an album's menu.
TEST(App, AProgramOfTheListenersOwnFromTheMenus) {
	const QStringList two{"/m/A b/01 it's.flac", "/m/A b/02 \"x\".flac"};
	const auto native = [](const QStringList& l) {
		QStringList out;
		for (const QString& s : l) out << QDir::toNativeSeparators(s);
		return out;
	};
	ToolCall c = tool_call("kid3 %F", two, "/m/A b");
	EXPECT_EQ(c.program, "kid3");
	EXPECT_EQ(c.arguments, native(two));
	c = tool_call("\"/opt/my tools/spek\" --file=%f --in %d", two, "/m/A b");
	EXPECT_EQ(c.program, "/opt/my tools/spek");
	EXPECT_EQ(c.arguments, (QStringList{"--file=" + native(two)[0], "--in", QDir::toNativeSeparators("/m/A b")}));
	c = tool_call("audacity", two, "/m/A b");
	EXPECT_EQ(c.arguments, native(two));                     // nothing named: every file at the end
	c = tool_call("echo 100%% %%f", two, "/m");
	EXPECT_EQ(c.arguments, (QStringList{"100%", "%f"} + native(two)));
	QStringList words;
	EXPECT_TRUE(command_words(R"(prog 'a b' "c \"d\"" C:\x\y it''s  "")", words));
	EXPECT_EQ(words, (QStringList{"prog", "a b", "c \"d\"", "C:\\x\\y", "its", ""}));
	EXPECT_FALSE(command_words("prog 'open", words));
	EXPECT_FALSE(tool_call("prog \"open", two, "/m").error.isEmpty());
	EXPECT_FALSE(tool_call("", two, "/m").error.isEmpty());
	EXPECT_FALSE(tool_call("prog --files=%F", two, "/m").error.isEmpty());
	QString why;
	EXPECT_FALSE(start_tool(tool_call("arietta-no-such-program-anywhere %f", two, "/m"), QDir::tempPath(), &why));
	EXPECT_FALSE(why.isEmpty());

#ifndef _WIN32
	// Started for real: a script that writes down where it runs and what it was given.
	Shelf shelf("app-tools");
	shelf.put("Odd Band - Odd Album (2022)/01 - It's \"Quoted\" & Spaced.wav", 1.0);
	{
		arietta::Library lib(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	const fs::path script = shelf.dir / "tool.sh", out = shelf.dir / "told.txt";
	const std::string body = "pwd > \"$0.tmp\"; printf '%s\\n' \"$@\" >> \"$0.tmp\"; mv \"$0.tmp\" '" + out.generic_string() + "'\n";
	test_files::write_file("app-tools/tool.sh", test_files::Bytes(body.begin(), body.end()));
	const QVariantMap tool{{"name", "Lister"}, {"command", QString::fromStdString("/bin/sh '" + script.generic_string() + "' %F")}};
	const auto told = [&] {
		QFile f(QString::fromStdString(out.generic_string()));
		if (!f.open(QIODevice::ReadOnly)) return QStringList();
		return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
	};
	qint64 album = 0;
	for (int i = 0; i < library.albums()->count(); ++i)
		if (library.albums()->value(i, "title").toString() == "App Album") album = library.albums()->value(i, "albumId").toLongLong();
	ASSERT_NE(album, 0);
	const QString folder = QString::fromStdString((shelf.dir / "music" / "App Band - App Album (2020)").generic_string());
	library.runTool(tool, 0, album);
	ASSERT_TRUE(until([&] { return told().size() == 3; }, 10000)) << told().join(" | ").toStdString() << " / " << library.notice().toStdString();
	EXPECT_EQ(told(), (QStringList{folder, folder + "/01 - First.wav", folder + "/02 - Second.wav"}));

	fs::remove(out);
	const std::vector<arietta::TrackRow> odd = library.own().file_tracks((shelf.dir / "music" / "Odd Band - Odd Album (2022)" / "01 - It's \"Quoted\" & Spaced.wav").generic_string());
	ASSERT_EQ(odd.size(), 1u);
	library.runTool(tool, odd[0].id);
	ASSERT_TRUE(until([&] { return told().size() == 2; }, 10000)) << told().join(" | ").toStdString();
	EXPECT_EQ(told().value(1), QString::fromStdString(odd[0].path));

	// A program that cannot be started is said.
	library.runTool(QVariantMap{{"name", "Nothing"}, {"command", "arietta-no-such-program-anywhere %f"}}, odd[0].id);
	EXPECT_TRUE(library.notice().contains("Nothing could not be started")) << library.notice().toStdString();
#endif
}

// A server of the listener's own (servers.h), played by the test: nothing is asked before it is
// added; a wrong password is said so; where the server takes tokens the password is neither sent
// nor kept; its albums, an album's songs, its artists and a search are shown; an album is played
// (each song fetched as the file it is, the album's picture in the bar) and the play is said to
// the server; the queue keeps only the server's key and the song's id; a server that takes no
// tokens is given the password the older way; a server forgotten is not reached any more.
TEST(App, AServerOfTheListenersOwn) {
	Shelf shelf("app-server");
	const QByteArray song = [] {
		Bytes pcm((size_t)(0.6 * 8000) * 4, 0);
		for (size_t i = 0; i < pcm.size(); i += 2) pcm[i] = (uint8_t)(i % 7);
		const Bytes wav = test_files::wav(2, 8000, 16, pcm);
		return QByteArray(reinterpret_cast<const char*>(wav.data()), (qsizetype)wav.size());
	}();
	const QString salt = "a1b2c3d4";
	const QString token = QString::fromLatin1(QCryptographicHash::hash("secret-words" + salt.toUtf8(), QCryptographicHash::Md5).toHex());
	FakeCatalogue server;
	server.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		const QUrl url("http://x" + a.path);
		const QUrlQuery q(url);
		QByteArray says;   // what the server says it is, as OpenSubsonic servers do: to "me" only
		const auto ok = [&says](const QByteArray& more) {
			return std::pair<int, QByteArray>{200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1")" + says + (more.isEmpty() ? QByteArray() : ", " + more) + "}}"};
		};
		const auto no = [](int code) {
			return std::pair<int, QByteArray>{200, R"({"subsonic-response": {"status": "failed", "version": "1.16.1", "error": {"code": )" + QByteArray::number(code) + R"(, "message": "no"}}})"};
		};
		if (!url.path().startsWith("/music/rest/")) return {404, "not here"};
		const QString user = q.queryItemValue("u");
		if (user == "me") says = R"(, "type": "navidrome", "serverVersion": "0.65.0", "openSubsonic": true)";
		if (user == "old") {
			if (q.hasQueryItem("t")) return no(41);
			if (q.queryItemValue("p") != "enc:" + QString::fromLatin1(QByteArray("old words").toHex())) return no(40);
		} else if (user != "me" || q.queryItemValue("t") != token || q.queryItemValue("s") != salt || q.hasQueryItem("p")) {
			return no(40);
		}
		if (q.queryItemValue("c") != "Arietta" || q.queryItemValue("v").isEmpty()) return no(10);
		const QString method = url.path().mid(12);
		const QByteArray album1 = R"({"id": "al-1", "name": "Server Album", "artist": "Server Band", "year": 2021, "songCount": 2, "duration": 2, "coverArt": "co-1"})";
		const QByteArray album2 = R"({"id": "al-2", "name": "<img src=\"http://tracker.example/x.png\">Marked", "artist": "Other", "songCount": 1})";
		const QByteArray songs = R"([{"id": "so-1", "title": "Server Song", "artist": "Server Band", "album": "Server Album", "albumId": "al-1", "track": 1, "duration": 1, "suffix": "wav", "coverArt": "co-1"},
		                             {"id": "so-2", "title": "Second Song", "artist": "Server Band", "album": "Server Album", "albumId": "al-1", "track": 2, "duration": 1, "suffix": "wav", "coverArt": "co-1"},
		                             {"id": "dir-1", "title": "A Folder", "isDir": true}, {"id": 1e300, "title": "A Number Too Large"}, 17, null])";
		if (method == "ping.view") return ok({});
		if (method == "getAlbumList2.view") return ok(q.queryItemValue("offset") == "0" ? R"("albumList2": {"album": [)" + album1 + ", " + album2 + ", " + album1 + "]}" : QByteArray(R"("albumList2": {})"));
		if (method == "getAlbum.view" && q.queryItemValue("id") == "al-1") return ok(R"("album": {"id": "al-1", "name": "Server Album", "artist": "Server Band", "year": 2021, "coverArt": "co-1", "song": )" + songs + "}");
		if (method == "getArtists.view") return ok(R"("artists": {"index": [{"name": "S", "artist": [{"id": "ar-1", "name": "Server Band", "albumCount": 1}, {"name": "No Id"}]}]})");
		if (method == "getArtist.view" && q.queryItemValue("id") == "ar-1") return ok(R"("artist": {"id": "ar-1", "name": "Server Band", "album": )" + album1 + "}");
		if (method == "search3.view") {
			if (q.queryItemValue("query") != "server song") return ok(R"("searchResult3": {})");
			return ok(R"("searchResult3": {"artist": [{"id": "ar-1", "name": "Server Band"}], "album": [)" + album1 + R"(], "song": )" + songs + "}");
		}
		if (method == "stream.view" && q.queryItemValue("format") == "raw" && (q.queryItemValue("id") == "so-1" || q.queryItemValue("id") == "so-2")) return {200, song};
		if (method == "getCoverArt.view" && q.queryItemValue("id") == "co-1") return {200, a_picture(64)};
		if (method == "scrobble.view") return {200, QByteArray(64 << 20, ' ')};      // (nobody reads it, and nobody is to hold it)
		return no(70);
	};
	const QString pictures = QString::fromStdString((shelf.dir / "pictures").generic_string());
	QString key;
	{
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		Servers servers(&playback, pictures);
		servers.setSalt(salt);
		EXPECT_EQ(servers.kept()->count(), 0);

		servers.add(server.address() + "/music/", "me", "wrong");
		EXPECT_TRUE(servers.busy());
		ASSERT_TRUE(until([&] { return !servers.busy(); }));
		EXPECT_TRUE(servers.failed());
		EXPECT_TRUE(servers.said().contains("does not know that name")) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 0);
		servers.add("ftp://example.org", "me", "x");
		EXPECT_TRUE(servers.failed());
		EXPECT_FALSE(servers.busy());

		const int asked_before = (int)server.asked.size();
		servers.add(server.address() + "/music/", "me", "secret-words");
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.albums()->count() == 2; }));
		EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
		ASSERT_EQ(servers.kept()->count(), 1);
		key = servers.kept()->value(0, "key").toString();
		EXPECT_EQ(servers.shown(), key);
		EXPECT_EQ(servers.shownName(), "Navidrome on this computer");   // what it says it is, and where
		EXPECT_EQ(servers.said(), "Navidrome on this computer lets you in.");
		EXPECT_EQ(servers.kept()->value(0, "name").toString(), "Navidrome on this computer");
		EXPECT_EQ(servers.view(), "albums");
		EXPECT_EQ(servers.albums()->value(0, "name").toString(), "Server Album");
		EXPECT_EQ(servers.albums()->value(1, "name").toString(), "<img src=\"http://tracker.example/x.png\">Marked");   // as it came (shown as plain text)
		EXPECT_EQ(servers.picture("co-1"), "image://server/" + key + "/co-1");
		for (int i = asked_before; i < (int)server.asked.size(); ++i) {
			EXPECT_FALSE(server.asked[i].path.contains("secret-words")) << server.asked[i].path.toStdString();
			EXPECT_TRUE(server.asked[i].agent.startsWith("Arietta/"));
		}

		servers.openAlbum("al-1");
		ASSERT_TRUE(until([&] { return servers.tracks()->count() == 2; }));
		EXPECT_EQ(servers.heading(), "Server Album");
		EXPECT_EQ(servers.headingBy(), "Server Band, 2021");
		EXPECT_EQ(servers.tracks()->value(1, "title").toString(), "Second Song");
		EXPECT_EQ(servers.tracks()->value(0, "kind").toString(), "WAV");
		EXPECT_TRUE(servers.canGoBack());
		servers.goBack();
		EXPECT_EQ(servers.view(), "albums");

		servers.showArtists();
		ASSERT_TRUE(until([&] { return servers.artists()->count() == 1; }));
		servers.openArtist("ar-1");
		ASSERT_TRUE(until([&] { return servers.albums()->count() == 1 && servers.heading() == "Server Band"; }));
		servers.goBack();
		EXPECT_EQ(servers.view(), "artists");

		servers.search("  server   song ");
		ASSERT_TRUE(until([&] { return servers.tracks()->count() == 2; }));
		EXPECT_EQ(servers.view(), "search");
		EXPECT_EQ(servers.artists()->count(), 1);
		EXPECT_EQ(servers.albums()->count(), 1);
		servers.search("nothing at all");
		ASSERT_TRUE(until([&] { return !servers.busy(); }));
		EXPECT_EQ(servers.tracks()->count(), 0);
		EXPECT_TRUE(servers.said().contains("Nothing on")) << servers.said().toStdString();

		// Silence chosen before the server has said what is on it: it does not begin after all.
		servers.playAlbum("al-1");
		playback.stop();
		ASSERT_TRUE(until([&] { return !servers.busy(); }));
		QTest::qWait(100);
		EXPECT_EQ(playback.queue()->count(), 0);

		servers.playAlbum("al-1");
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 2 && playback.title() == "Server Song"; }));
		EXPECT_EQ(playback.queue()->value(1, "title").toString(), "Second Song");
		ASSERT_TRUE(until([&] { return !playback.cover().isEmpty(); }));
		EXPECT_TRUE(playback.cover().startsWith("file://")) << playback.cover().toStdString();
		// Heard to its end, and so said to the server.
		ASSERT_TRUE(until([&] { return server.asked_for("/music/rest/scrobble.view") >= 1; }, 10000));
		for (const auto& a : server.asked)
			if (a.path.startsWith("/music/rest/scrobble.view")) {
				EXPECT_TRUE(a.path.contains("id=so-1")) << a.path.toStdString();
				EXPECT_TRUE(a.path.contains("submission=true")) << a.path.toStdString();
				break;
			}
		EXPECT_GE(server.asked_for("/music/rest/stream.view"), 1);
		playback.stop();
		const auto longest = [&] { return server.sent.isEmpty() ? 0 : *std::max_element(server.sent.begin(), server.sent.end()); };
		ASSERT_TRUE(until([&] { return longest() > (1 << 20); }, 10000));
		if (const qint64 unread = server.sent_to_one_who_reads_nothing("/music/rest/scrobble.view?u=me&t=" + token + "&s=" + salt + "&c=Arietta&v=1"); unread > (qint64(40) << 20) || unread < 0)
			std::printf("(what was sent says nothing of what was read here: %lld bytes to a reader that read nothing)\n", (long long)unread);
		else
			EXPECT_LT(longest(), qint64(40) << 20) << "the whole answer was taken";

		// Added again: the one that is there, said so.
		servers.add(server.address() + "/music", "me", "secret-words");
		ASSERT_TRUE(until([&] { return !servers.busy(); }));
		EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 1);
		EXPECT_EQ(servers.kept()->value(0, "key").toString(), key);
		EXPECT_EQ(servers.said(), "Navidrome on this computer is among your servers already, as me. It is kept with the password given now.");

		// A server that takes no tokens.
		servers.add(server.address() + "/music", "old", "old words");
		ASSERT_TRUE(until([&] { return !servers.busy(); }));
		EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 2);
		EXPECT_EQ(servers.kept()->value(1, "name").toString(), "A server on this computer");   // it says nothing of itself

		// The listener's own name for one.
		servers.rename(key, "  The   den ");
		EXPECT_EQ(servers.kept()->value(0, "name").toString(), "The den");
	}
	// What was kept: the token and its salt, not the password; the queue only the server's paths.
	const QByteArray state = [&] {
		QFile f(shelf.state);
		return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
	}();
	EXPECT_FALSE(state.contains("secret-words"));
	EXPECT_TRUE(state.contains(token.toLatin1()));
	const QByteArray queue = [&] {
		QFile f(shelf.state + ".queue");
		return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
	}();
	EXPECT_TRUE(queue.contains("server:" + key.toLatin1() + "/so-1")) << queue.toStdString();
	EXPECT_FALSE(queue.contains(token.toLatin1()));

	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	Servers servers(&playback, pictures);
	ASSERT_EQ(servers.kept()->count(), 2);
	EXPECT_EQ(servers.kept()->value(0, "name").toString(), "The den");
	servers.rename(key, "");
	EXPECT_EQ(servers.kept()->value(0, "name").toString(), "Navidrome on this computer");
	const std::string address = servers.stream_address(key.toStdString(), "so-2");
	EXPECT_EQ(QString::fromStdString(address).left((server.address() + "/music/rest/stream.view?").size()), server.address() + "/music/rest/stream.view?");
	EXPECT_NE(address.find("t=" + token.toStdString()), std::string::npos);
	EXPECT_NE(address.find("format=raw"), std::string::npos);
	EXPECT_NE(address.find("id=so-2"), std::string::npos);
	servers.forget(key);
	EXPECT_EQ(servers.kept()->count(), 1);
	EXPECT_TRUE(servers.stream_address(key.toStdString(), "so-2").empty());
}

// More albums than a server names at once: whether there are more is told by how many it named, not by how many of them
// can be listed (one named twice, one without an id), and a server that begins again each time is not asked for ever.
TEST(App, AServersFullPageWithADuplicateIsNotItsLast) {
	for (const bool jellyfin : {false, true})
		for (const bool begins_again : {false, true}) {
			SCOPED_TRACE(std::string(jellyfin ? "Jellyfin" : "Subsonic") + (begins_again ? ", beginning again" : ""));
			Shelf shelf("app-server-pages");
			FakeCatalogue server;
			int pages = 0;
			server.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
				const QUrl url("http://x" + a.path);
				const QUrlQuery q(url);
				const auto albums = [&](const char* id, const char* name, int from) {
					++pages;
					QByteArrayList out;
					for (int i = from; i < std::min(from + 500, 1203); ++i) {
						// (Of the first page one is named twice, and one of the second has no id.)
						const int n = i == 7 ? 6 : i;
						out << "{" + (i == 700 ? QByteArray() : QByteArray("\"") + id + "\": \"al-" + QByteArray::number(n) + "\", ") + "\"" + name + "\": \"Album " + QByteArray::number(n) + "\"}";
					}
					return "[" + out.join(", ") + "]";
				};
				if (url.path() == "/System/Info/Public") return jellyfin ? std::pair<int, QByteArray>{200, R"({"ServerName": "Jelly", "Version": "12.4.0", "ProductName": "Jellyfin Server", "Id": "f00d"})"} : std::pair<int, QByteArray>{404, ""};
				if (url.path() == "/Users/AuthenticateByName") return {200, R"({"User": {"Name": "me", "Id": "u-77"}, "AccessToken": "tok-123", "ServerId": "f00d"})"};
				if (url.path() == "/Items") return {200, "{\"Items\": " + albums("Id", "Name", begins_again ? 0 : q.queryItemValue("startIndex").toInt()) + "}"};
				if (url.path() == "/rest/getAlbumList2.view")
					return {200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1", "albumList2": {"album": )" + albums("id", "name", begins_again ? 0 : q.queryItemValue("offset").toInt()) + "}}}"};
				if (url.path().startsWith("/rest/")) return {200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1"}})"};
				return {404, ""};
			};
			LibraryStore library(shelf.db);
			Playback playback(&library, shelf.state, nowhere());
			Servers servers(&playback, QString::fromStdString((shelf.dir / "pictures").generic_string()));
			servers.add(server.address(), "me", "words");
			const int all = begins_again ? 499 : 1201, asked = begins_again ? 2 : 3;
			EXPECT_TRUE(until([&] { return servers.albums()->count() == all && pages == asked; }, 15000)) << servers.albums()->count() << " in " << pages << ": " << servers.said().toStdString();
			until([] { return false; }, 200);
			EXPECT_EQ(servers.albums()->count(), all);
			EXPECT_EQ(pages, asked);
		}
}

// A server is called what the listener calls it, else what it says it is and where (this computer
// for one at 127.0.0.1); a Jellyfin server by the name its keeper gave it, where it has one and
// not the computer's (inside a container a number). Servers kept before (with a name that was the
// address's host or Jellyfin's own) are named so too. Nothing is asked of any server for this.
// What an audit of 0.6.3 found about servers: a name with a plus in it, an order whose answer comes when
// something else is shown, an answer without end, a password in the address, a picture that is another now.
TEST(App, AServerIsAskedForWhatWasMeant) {
	Shelf shelf("app-server-orders");
	const QByteArray song = [] {
		const Bytes wav = test_files::wav(2, 8000, 16, Bytes(8000, 0));
		return QByteArray(reinterpret_cast<const char*>(wav.data()), (qsizetype)wav.size());
	}();
	FakeCatalogue server;
	QByteArray cover = a_picture(64);
	const QString user = "me+music%&@example.org";
	server.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		const auto ok = [](const QByteArray& more) { return std::pair<int, QByteArray>{200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1")" + (more.isEmpty() ? QByteArray() : ", " + more) + "}}"}; };
		if (a.path.startsWith("/endless")) return {200, QByteArray(3 << 20, ' ')};
		if (!a.path.startsWith("/rest/")) return {404, "not here"};
		// As a server reads it: a plus is a space.
		QByteArray query = a.path.section('?', 1).toLatin1();
		query.replace('+', ' ');
		QString asked_as;
		for (const QByteArray& part : query.split('&'))
			if (part.startsWith("u=")) asked_as = QUrl::fromPercentEncoding(part.mid(2));
		if (asked_as != user) return {200, R"({"subsonic-response": {"status": "failed", "error": {"code": 40, "message": "no"}}})"};
		const QString method = a.path.mid(6).section('.', 0, 0);
		if (method == "getAlbumList2") return ok(R"("albumList2": {"album": [{"id": "al-1", "name": "Server Album", "artist": "Server Band", "songCount": 2, "coverArt": "co-1"}]})");
		if (method == "getAlbum") return ok(R"("album": {"id": "al-1", "name": "Server Album", "song": [{"id": "so-1", "title": "One", "duration": 1, "coverArt": "co-1"}, {"id": "so-2", "title": "Two", "duration": 1, "coverArt": "co-1"}]})");
		if (method == "getArtists") return ok(R"("artists": {"index": [{"artist": [{"id": "ar-1", "name": "Server Band", "albumCount": 1}]}]})");
		if (method == "getCoverArt") return {200, cover};
		if (method == "stream") return {200, song};
		return ok({});
	};
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const QString pictures = QString::fromStdString((shelf.dir / "pictures").generic_string());
	QString file;
	{
		Servers servers(&playback, pictures);
		servers.add(server.address() + "/endless", user, "x");
		ASSERT_TRUE(until([&] { return !servers.busy(); }, 20000));
		EXPECT_TRUE(servers.failed());
		QString address = server.address();
		servers.add(address.insert(7, "web:hidden@"), user, "secret");
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.albums()->count() == 1; })) << servers.said().toStdString();
		ASSERT_EQ(servers.kept()->count(), 1);
		EXPECT_EQ(servers.kept()->value(0, "address").toString(), server.address());
		EXPECT_TRUE(playback.setting("servers").toList().value(0).toMap().value("address").toString().contains("web:hidden@"));
		// Queued, and gone on to the artists before the server has answered.
		servers.queueAlbum("al-1", false);
		servers.showArtists();
		EXPECT_TRUE(until([&] { return playback.queue()->count() == 2; }));
		EXPECT_EQ(servers.view(), "artists");
		// A picture kept for long is asked for again.
		ASSERT_TRUE(until([&] { return QDir(pictures).entryList(QDir::Files).size() == 1; }));
		file = pictures + "/" + QDir(pictures).entryList(QDir::Files).value(0);
		cover = a_picture(32);
		const auto content = [&] {
			QFile f(file);
			return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
		};
		const auto kept_since = [&](int days) {
			QFile f(file);
			ASSERT_TRUE(f.open(QIODevice::ReadWrite));
			ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addDays(-days), QFileDevice::FileModificationTime));
		};
		kept_since(2);
		servers.queueAlbum("al-1", false);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == 4; }));
		EXPECT_FALSE(until([&] { return content() == cover; }, 300));
		kept_since(20);
		servers.queueAlbum("al-1", false);
		EXPECT_TRUE(until([&] { return content() == cover; }));
		kept_since(200);
		// Nothing for a server forgotten meanwhile.
		servers.queueAlbum("al-1", false);
		servers.forget(servers.kept()->value(0, "key").toString());
		EXPECT_FALSE(until([&] { return playback.queue()->count() > 6; }, 300));
		kept_since(200);
	}
	test_files::write_file("app-server-orders/pictures/not ours.jpg", Bytes(4, 1));
	Servers again(&playback, pictures);
	EXPECT_TRUE(until([&] { return !QFileInfo::exists(file); })) << "pictures nobody looks at any more are let go of";
	EXPECT_TRUE(QFileInfo::exists(pictures + "/not ours.jpg"));
}

TEST(App, AServerIsNamedByWhatAndWhereItIs) {
	Shelf shelf("app-server-names");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	const auto subsonic = [](const char* key, const char* address, QVariantMap more = {}) {
		QVariantMap m{{"key", key}, {"name", "whatever"}, {"address", address}, {"user", "u"}, {"salt", "s"}, {"token", "t"}};
		m.insert(more);
		return QVariant(m);
	};
	const auto jellyfin = [](const char* key, const char* address, QVariantMap more = {}) {
		QVariantMap m{{"key", key}, {"name", "whatever"}, {"address", address}, {"user", "u"}, {"kind", "jellyfin"}, {"token", "t"}, {"userId", "i"}, {"device", "d"}};
		m.insert(more);
		return QVariant(m);
	};
	const QString here = QSysInfo::machineHostName();
	playback.setSetting("servers", QVariantList{
	    jellyfin("a1", "http://127.0.0.1:8096", {{"name", "29606e43155a"}}),                     // kept before, inside a container
	    subsonic("b2", "http://192.168.1.10:4533", {{"name", "192.168.1.10"}}),                 // kept before
	    subsonic("c3", "http://nas.local:4533", {{"product", "Gonic"}}),
	    jellyfin("d4", "http://nas.local:8096", {{"product", "Jellyfin"}, {"serverName", "nas"}}),
	    jellyfin("e5", "https://music.example.org", {{"product", "Jellyfin"}, {"serverName", "Family music"}}),
	    subsonic("f6", "http://[::1]:4533", {{"product", "Navidrome"}, {"ownName", "Den"}}),
	    jellyfin("g7", "http://10.0.0.5:8096", {{"product", "Jellyfin"}, {"serverName", here.isEmpty() ? "0123456789ab" : here}}),
	    subsonic("h8", "http://localhost:4533", {{"product", ""}}),
	});
	Servers servers(&playback, QString::fromStdString((shelf.dir / "pictures").generic_string()));
	ASSERT_EQ(servers.kept()->count(), 8);
	const QStringList names{"Jellyfin on this computer", "A server on 192.168.1.10", "Gonic on nas.local", "Jellyfin on nas.local",
	                        "Family music", "Den", "Jellyfin on 10.0.0.5", "A server on this computer"};
	for (int i = 0; i < names.size(); ++i) EXPECT_EQ(servers.kept()->value(i, "name").toString(), names[i]) << i;
	// Kept the new way: what it is, apart from what it is called.
	servers.rename("a1", "Box");
	const QVariantMap first = playback.setting("servers").toList().value(0).toMap();
	EXPECT_EQ(first.value("ownName").toString(), "Box");
	EXPECT_EQ(first.value("serverName").toString(), "29606e43155a");
	EXPECT_EQ(first.value("product").toString(), "");
	servers.rename("a1", "");
	EXPECT_EQ(servers.kept()->value(0, "name").toString(), "Jellyfin on this computer");
}

// The pictures of a server that takes the question and never answers (a laptop taken off the
// network, a VPN down) are not waited for when the window goes: the quit waited for every picture
// asked for, four at a time, each the thirty seconds of a server's answer.
TEST(App, QuittingDoesNotWaitForAServersPictures) {
	QTcpServer silent;   // takes connections (the system does) and never answers
	ASSERT_TRUE(silent.listen(QHostAddress::LocalHost, 0));
	Shelf shelf("app-server-pictures");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	playback.setSetting("servers", QVariantList{QVariantMap{{"key", "k1"},
	                                                        {"address", QString("http://127.0.0.1:%1/music").arg(silent.serverPort())},
	                                                        {"user", "me"},
	                                                        {"salt", "a1b2c3d4"},
	                                                        {"token", "0123456789abcdef0123456789abcdef"}}});
	Servers servers(&playback, QString::fromStdString((shelf.dir / "pictures").generic_string()));
	ASSERT_EQ(servers.kept()->count(), 1);
	auto* pictures = new ServerPictures(&servers);
	std::vector<QQuickImageResponse*> asked;
	for (int i = 0; i < 12; ++i) asked.push_back(pictures->requestImageResponse(QString("k1/co-%1").arg(i), QSize(160, 160)));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));   // four are on their way
	QElapsedTimer clock;
	clock.start();
	delete pictures;
	EXPECT_LT(clock.elapsed(), 2000);
	for (QQuickImageResponse* response : asked) delete response;
}

// A server's address typed without "http://" or "https://" is asked by HTTPS first, and by plain
// HTTP only where nothing answers so; a server that sends the first question on to HTTPS is kept
// there. No name, token or password goes to an address less safe than where the first question
// ended: it was kept as "http://" whatever it was sent on to, and every later question went there
// with the name and token in its address.
TEST(App, AServerIsAskedWhereItIsSafest) {
#if !QT_CONFIG(ssl)
	GTEST_SKIP() << "Qt was built without TLS";
#else
	if (!QSslSocket::supportsSsl()) GTEST_SKIP() << "no TLS here";
	std::string certificate, key;
	// By address, not "localhost": that name is ::1 first on some systems, where the test's server
	// does not listen, and under Wine a refused connection is never reported (HTTPS through Qt is
	// one connection, which then waited for its time limit).
	if (!arietta::TlsStream::make_certificate(certificate, key, "127.0.0.1")) GTEST_SKIP() << "built without OpenSSL";
	struct Trusted {
		QSslConfiguration before = QSslConfiguration::defaultConfiguration();
		explicit Trusted(const QByteArray& pem) {
			QSslConfiguration with = before;
			with.addCaCertificate(QSslCertificate(pem));
			QSslConfiguration::setDefaultConfiguration(with);
		}
		~Trusted() { QSslConfiguration::setDefaultConfiguration(before); }
	} trusted(QByteArray::fromStdString(certificate));

	const QString salt = "a1b2c3d4";
	const QString token = QString::fromLatin1(QCryptographicHash::hash("secret-words" + salt.toUtf8(), QCryptographicHash::Md5).toHex());
	const auto subsonic = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		const QUrl url("http://x" + a.path);
		const QUrlQuery q(url);
		if (!url.path().startsWith("/music/rest/")) return {404, "not here"};
		if (q.queryItemValue("u") != "me" || q.queryItemValue("t") != token || q.queryItemValue("s") != salt)
			return {200, R"({"subsonic-response": {"status": "failed", "version": "1.16.1", "error": {"code": 40, "message": "no"}}})"};
		return {200, R"({"subsonic-response": {"status": "ok", "version": "1.16.1", "albumList2": {}}})"};
	};
	FakeCatalogue safe;
	safe.speak_tls(QByteArray::fromStdString(certificate), QByteArray::fromStdString(key), "127.0.0.1");
	safe.answer_asked = subsonic;
	FakeCatalogue plain;
	plain.answer_asked = subsonic;
	FakeCatalogue moving;   // sends everything on to the same place at the safe one
	moving.answer_asked = [](const FakeCatalogue::Asked&) { return std::pair<int, QByteArray>{301, {}}; };
	moving.headers = "Location: " + safe.address().toUtf8() + "/music/System/Info/Public\r\n";

	Shelf shelf("app-server-safest");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	Servers servers(&playback, QString::fromStdString((shelf.dir / "pictures").generic_string()));
	servers.setSalt(salt);
	const auto kept_at = [&](const QString& typed) -> std::string {
		servers.add(typed, "me", "secret-words");
		if (!until([&] { return !servers.busy(); }) || servers.failed()) return "failed: " + servers.said().toStdString();
		for (int i = 0; i < servers.kept()->count(); ++i)
			if (servers.kept()->value(i, "key").toString() == servers.shown()) return servers.kept()->value(i, "address").toString().toStdString();
		return "not shown";
	};

	// Typed without a scheme: HTTPS first.
	EXPECT_EQ(kept_at(QString("127.0.0.1:%1/music").arg(safe.serverPort())), (safe.address() + "/music").toStdString());
	// Where HTTPS is not spoken it is said, and nothing of the listener's goes there ...
	EXPECT_EQ(kept_at(QString("127.0.0.1:%1/music").arg(plain.serverPort())),
	          "failed: The server does not offer encryption (HTTPS), so your name and password were not sent to it. To ask it without encryption, type http:// in front of its address.");
	EXPECT_EQ(plain.tls_hellos, 2);       // the question, and the look at what refused it
	ASSERT_FALSE(plain.asked.empty());
	for (const FakeCatalogue::Asked& q : plain.asked) {
		EXPECT_EQ(q.path, "/music/System/Info/Public");
		EXPECT_TRUE(q.auth.isEmpty() && q.body.isEmpty());
	}
	// ... until http:// is typed.
	EXPECT_EQ(kept_at(plain.address() + "/music"), (plain.address() + "/music").toStdString());
	// Nobody there at all is another matter.
	QTcpServer nobody;
	ASSERT_TRUE(nobody.listen(QHostAddress::LocalHost));
	const quint16 closed = nobody.serverPort();
	nobody.close();
#ifndef _WIN32                              // (Wine never reports a refused connection)
	EXPECT_EQ(kept_at(QString("127.0.0.1:%1/music").arg(closed)).substr(0, 41), "failed: The server could not be reached (");
#endif
	// Sent on to HTTPS: kept there, and nothing but the first question went to the plain address.
	EXPECT_EQ(kept_at(moving.address() + "/music"), (safe.address() + "/music").toStdString());
	// Only the question anybody may ask (Qt under Wine sometimes sends it twice, where a
	// connection closes as it goes): never a name, a password or a token.
	ASSERT_FALSE(moving.asked.empty());
	for (const FakeCatalogue::Asked& q : moving.asked) {
		EXPECT_EQ(q.path, "/music/System/Info/Public");
		EXPECT_TRUE(q.auth.isEmpty() && q.body.isEmpty());
	}
#endif
}

// A server typed without a scheme that does speak HTTPS is never asked in the clear, whatever comes
// of asking it: a certificate nobody vouches for was taken for "no HTTPS here", and the name and
// token (and the password itself, where what answered in the clear took no tokens or said it was a
// Jellyfin) went out in the clear to whoever answered at that port. The words name the certificate.
TEST(App, AServerThatSpeaksHttpsIsNeverAskedInTheClear) {
#if !QT_CONFIG(ssl)
	GTEST_SKIP() << "Qt was built without TLS";
#else
	if (!QSslSocket::supportsSsl()) GTEST_SKIP() << "no TLS here";
	std::string certificate, key;
	if (!arietta::TlsStream::make_certificate(certificate, key, "127.0.0.1")) GTEST_SKIP() << "built without OpenSSL";
	Shelf shelf("app-server-in-the-clear");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	Servers servers(&playback, {});
	const auto subsonic = [](const QByteArray& rest) { return BothWays::http(200, R"({"subsonic-response": {"version": "1.16.1", )" + rest + "}}"); };
	const QByteArray fine = subsonic(R"("status": "ok", "albumList2": {})");
	const auto add = [&](BothWays& server, const QString& scheme = {}) {
		servers.add(scheme + QStringLiteral("127.0.0.1:%1").arg(server.serverPort()), "me", "secret-words");
		ASSERT_TRUE(until([&] { return !servers.busy(); }, 20000));
		EXPECT_GE(server.hellos, 1);
		EXPECT_EQ(server.in_the_clear().join('\n').toStdString(), "");
	};
	// What it says to somebody who asks in the clear: "this is HTTPS", "no tokens here", "I am a Jellyfin".
	const std::vector<std::function<QByteArray(const BothWays::Asked&)>> in_the_clear{
		[](const BothWays::Asked&) { return BothWays::http(400, "Client sent an HTTP request to an HTTPS server.\n"); },
		[&](const BothWays::Asked& a) { return a.first.contains("/System/") ? BothWays::http(404) : subsonic(R"("status": "failed", "error": {"code": 41, "message": "no"})"); },
		[](const BothWays::Asked& a) { return a.first.contains("/System/Info/Public") ? BothWays::http(200, R"({"ProductName": "Jellyfin Server", "Id": "abc", "ServerName": "x"})") : BothWays::http(401, "{}"); },
	};
	for (const auto& plain : in_the_clear) {
		BothWays server(QByteArray::fromStdString(certificate), QByteArray::fromStdString(key));
		server.answer = [&](const BothWays::Asked& a) { return a.safe ? fine : plain(a); };
		add(server);
		EXPECT_TRUE(servers.failed());
		EXPECT_TRUE(servers.said().contains("certificate")) << servers.said().toStdString();
		EXPECT_TRUE(servers.said().endsWith("To ask it without encryption, type http:// in front of its address.")) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 0);
		// Typed with its scheme, the reason is the same.
		add(server, "https://");
		EXPECT_TRUE(servers.failed());
		EXPECT_TRUE(servers.said().contains("certificate")) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 0);
	}

	// A certificate that is good, and a server that closes the connection over the question anybody
	// may ask (a proxy that knows no such address): it is asked on by HTTPS, and kept where it lets in.
	const QSslConfiguration before = QSslConfiguration::defaultConfiguration();
	QSslConfiguration with = before;
	with.addCaCertificate(QSslCertificate(QByteArray::fromStdString(certificate)));
	QSslConfiguration::setDefaultConfiguration(with);
	{
		BothWays server(QByteArray::fromStdString(certificate), QByteArray::fromStdString(key));
		server.answer = [&](const BothWays::Asked& a) { return a.safe ? QByteArray() : BothWays::http(400); };
		add(server);
		EXPECT_TRUE(servers.failed());
		EXPECT_EQ(servers.kept()->count(), 0);
		server.answer = [&](const BothWays::Asked& a) { return a.first.contains("/System/") ? QByteArray() : fine; };
		add(server);
		EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 1);
		EXPECT_EQ(servers.kept()->value(0, "address").toString(), QStringLiteral("https://127.0.0.1:%1").arg(server.serverPort()));
	}
	// One whose TLS does not get as far as its certificate: Qt says of it what it says of a server
	// without HTTPS (no status, neither of its two signs).
	for (const BothWays::Hello hello : {BothWays::Hello::OtherVersion, BothWays::Hello::WantsCertificate}) {
		BothWays server(QByteArray::fromStdString(certificate), QByteArray::fromStdString(key));
		server.hello = hello;
		server.answer = [&](const BothWays::Asked& a) { return a.first.contains("/System/") ? BothWays::http(404) : fine; };
		add(server);
		EXPECT_TRUE(servers.failed());
		EXPECT_TRUE(servers.said().contains("could not be reached")) << servers.said().toStdString();
		EXPECT_EQ(servers.kept()->count(), 1);
	}
	// One that keeps its connections: a wrong password, and as it is added again nothing comes any
	// more. Over a connection that is there already Qt does not say again that it is HTTPS.
	{
		BothWays server(QByteArray::fromStdString(certificate), QByteArray::fromStdString(key));
		server.keeps = true;
		server.answer = [&](const BothWays::Asked& a) { return a.first.contains("/System/") ? BothWays::http(404) : subsonic(R"("status": "failed", "error": {"code": 40, "message": "no"})"); };
		add(server);
		EXPECT_TRUE(servers.said().contains("password")) << servers.said().toStdString();
		server.hangs = true;
		servers.setWait(1500);
		add(server);
		EXPECT_TRUE(servers.failed());
		EXPECT_TRUE(servers.said().contains("could not be reached")) << servers.said().toStdString();
	}
	QSslConfiguration::setDefaultConfiguration(before);
#endif
}

// A Jellyfin server of the listener's own (servers.h), played by the test: it is told from a
// Subsonic server by its public information, asked before any name or password goes to it; a
// wrong password is said so; the token it gives is what is kept and sent, never the password;
// its albums, an album's songs in the order of their discs and tracks, its artists (one who is on
// an album without being its album artist), a search; an album played, each song fetched as the
// file it is, with the token in the address; the play said to the server; forgetting the server
// signs this Arietta out there.
TEST(App, AJellyfinServerOfTheListenersOwn) {
	Shelf shelf("app-jellyfin");
	const QByteArray song = [] {
		Bytes pcm((size_t)(0.6 * 8000) * 4, 0);
		const Bytes wav = test_files::wav(2, 8000, 16, pcm);
		return QByteArray(reinterpret_cast<const char*>(wav.data()), (qsizetype)wav.size());
	}();
	FakeCatalogue server;
	QList<QByteArray> signed_in_as;
	bool withdrawn = false;                 // the token is good no longer (ended on the server)
	server.answer_asked = [&](const FakeCatalogue::Asked& a) -> std::pair<int, QByteArray> {
		const QUrl url("http://x" + a.path);
		const QUrlQuery q(url);
		const QString path = url.path();
		if (path == "/jf/System/Info/Public") return {200, R"({"LocalAddress": "", "ServerName": "Jelly <b>Box</b>", "Version": "10.11.0", "ProductName": "Jellyfin Server", "Id": "f00d"})"};
		if (!a.auth.startsWith("MediaBrowser ") || !a.auth.contains(R"(Client="Arietta")") || !a.auth.contains("DeviceId=\"")) {
			// The decoder sets no header: the stream and the pictures carry the token in their address.
			if (!(path.startsWith("/jf/Audio/") || path.startsWith("/jf/Items/al-1/Images")) || q.queryItemValue("ApiKey") != "tok-123") return {401, ""};
		}
		if (path == "/jf/Users/AuthenticateByName") {
			if (a.method != "POST" || a.auth.contains("Token=")) return {400, ""};
			const QJsonObject body = QJsonDocument::fromJson(a.body).object();
			signed_in_as << a.body;
			withdrawn = false;
			if (body.value("Username").toString() != "me" || body.value("Pw").toString() != "jelly words") return {401, ""};
			return {200, R"({"User": {"Name": "me", "Id": "u-77"}, "AccessToken": "tok-123", "ServerId": "f00d"})"};
		}
		if (withdrawn || (!a.path.contains("ApiKey=tok-123") && !a.auth.contains(R"(Token="tok-123")"))) return {401, ""};
		if (path == "/jf/Sessions/Logout") return {204, ""};
		if (path.startsWith("/jf/UserPlayedItems/")) return a.method == "POST" && q.queryItemValue("userId") == "u-77" ? std::pair<int, QByteArray>{200, "{}"} : std::pair<int, QByteArray>{400, ""};
		if (path.startsWith("/jf/Audio/so-")) return q.queryItemValue("static") == "true" ? std::pair<int, QByteArray>{200, song} : std::pair<int, QByteArray>{400, ""};
		if (path == "/jf/Items/al-1/Images/Primary") return {200, a_picture(64)};
		const QByteArray album = R"({"Id": "al-1", "Name": "Jelly Album", "Type": "MusicAlbum", "AlbumArtist": "Jelly Band", "ProductionYear": 2022, "ChildCount": 3, "RunTimeTicks": 18000000000, "ImageTags": {"Primary": "t1"}})";
		const QByteArray other = R"({"Id": "al-2", "Name": "Guest Album", "Type": "MusicAlbum", "AlbumArtists": [{"Name": "Somebody", "Id": "ar-9"}]})";
		const QByteArray songs = R"([{"Id": "so-3", "Name": "Third", "Type": "Audio", "Album": "Jelly Album", "AlbumId": "al-1", "AlbumArtist": "Jelly Band", "Artists": ["Jelly Band"], "IndexNumber": 1, "ParentIndexNumber": 2, "RunTimeTicks": 6000000, "Container": "flac", "AlbumPrimaryImageTag": "t1"},
		                             {"Id": "so-2", "Name": "Second", "Type": "Audio", "Album": "Jelly Album", "AlbumId": "al-1", "Artists": ["Jelly Band", "A Guest"], "IndexNumber": 2, "ParentIndexNumber": 1, "RunTimeTicks": 6000000, "Container": "mp3"},
		                             {"Id": "so-1", "Name": "First", "Type": "Audio", "Album": "Jelly Album", "AlbumId": "al-1", "Artists": ["Jelly Band"], "IndexNumber": 1, "ParentIndexNumber": 1, "RunTimeTicks": 6000000, "Container": "flac", "AlbumPrimaryImageTag": "t1"},
		                             {"Id": "vi-1", "Name": "A Film", "Type": "Movie"}])";
		if (q.queryItemValue("userId") != "u-77") return {400, ""};
		if (path == "/jf/Items" && q.queryItemValue("includeItemTypes") == "MusicAlbum" && q.hasQueryItem("startIndex"))
			return {200, q.queryItemValue("startIndex") == "0" ? R"({"Items": [)" + album + ", " + other + R"(], "TotalRecordCount": 2})" : QByteArray(R"({"Items": [], "TotalRecordCount": 2})")};
		if (path == "/jf/Items" && q.queryItemValue("parentId") == "al-1") return {200, R"({"Items": )" + songs + "}"};
		if (path == "/jf/Artists/AlbumArtists")
			return {200, q.queryItemValue("fields") == "ItemCounts" ? R"({"Items": [{"Id": "ar-1", "Name": "Jelly Band", "AlbumCount": 1, "ImageTags": {}}, {"Id": "ar-2", "Name": "A Guest"}, {"Name": "No Id"}]})"
			                                                     : R"({"Items": [{"Id": "ar-1", "Name": "Jelly Band", "ImageTags": {}}, {"Id": "ar-2", "Name": "A Guest"}, {"Name": "No Id"}]})"};
		if (path == "/jf/Items" && q.queryItemValue("albumArtistIds") == "ar-2") return {200, R"({"Items": []})"};
		if (path == "/jf/Items" && q.queryItemValue("artistIds") == "ar-2") return {200, R"({"Items": [)" + album + "]}"};
		if (path == "/jf/Artists" && q.queryItemValue("searchTerm") == "jelly") return {200, R"({"Items": [{"Id": "ar-1", "Name": "Jelly Band"}]})"};
		if (path == "/jf/Items" && q.queryItemValue("searchTerm") == "jelly") return {200, R"({"Items": [)" + album + ", " + songs.mid(1, songs.size() - 2) + "]}"};
		return {404, ""};
	};
	const QString pictures = QString::fromStdString((shelf.dir / "pictures").generic_string());
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	auto held = std::make_unique<Servers>(&playback, pictures);
	Servers& servers = *held;

	servers.add(server.address() + "/jf", "me", "wrong");
	ASSERT_TRUE(until([&] { return !servers.busy(); }));
	EXPECT_TRUE(servers.failed());
	EXPECT_TRUE(servers.said().contains("does not know that name")) << servers.said().toStdString();
	EXPECT_EQ(server.asked_for("/jf/rest/"), 0);             // not asked the Subsonic way
	ASSERT_GE(server.asked.size(), 2);
	EXPECT_EQ(server.asked[0].path, "/jf/System/Info/Public");
	EXPECT_TRUE(server.asked[0].auth.isEmpty());             // nothing about the listener before it is known what it is

	servers.add(server.address() + "/jf/", "me", "jelly words");
	ASSERT_TRUE(until([&] { return !servers.busy() && servers.albums()->count() == 2; }));
	EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
	ASSERT_EQ(servers.kept()->count(), 1);
	const QString key = servers.kept()->value(0, "key").toString();
	EXPECT_EQ(servers.shownName(), "Jelly <b>Box</b>");      // its own name (shown as plain text)
	EXPECT_EQ(servers.albums()->value(0, "artist").toString(), "Jelly Band");
	EXPECT_EQ(servers.albums()->value(0, "year").toInt(), 2022);
	EXPECT_EQ(servers.albums()->value(0, "songs").toInt(), 3);
	EXPECT_DOUBLE_EQ(servers.albums()->value(0, "seconds").toDouble(), 1800.0);
	EXPECT_EQ(servers.albums()->value(0, "picture").toString(), "al-1;t1");      // with its tag: another picture has another
	EXPECT_EQ(servers.albums()->value(1, "artist").toString(), "Somebody");
	EXPECT_EQ(servers.albums()->value(1, "picture").toString(), "");

	servers.openAlbum("al-1");
	ASSERT_TRUE(until([&] { return servers.tracks()->count() == 3; }));
	EXPECT_EQ(servers.heading(), "Jelly Album");
	EXPECT_EQ(servers.headingBy(), "Jelly Band, 2022");
	EXPECT_EQ(servers.tracks()->value(0, "title").toString(), "First");     // disc 1 track 1, disc 1 track 2, disc 2 track 1
	EXPECT_EQ(servers.tracks()->value(1, "title").toString(), "Second");
	EXPECT_EQ(servers.tracks()->value(2, "title").toString(), "Third");
	EXPECT_EQ(servers.tracks()->value(1, "artist").toString(), "Jelly Band, A Guest");
	EXPECT_EQ(servers.tracks()->value(1, "kind").toString(), "MP3");
	EXPECT_DOUBLE_EQ(servers.tracks()->value(0, "seconds").toDouble(), 0.6);
	EXPECT_EQ(servers.tracks()->value(0, "picture").toString(), "al-1;t1");

	servers.showArtists();
	ASSERT_TRUE(until([&] { return servers.artists()->count() == 2; }));
	EXPECT_EQ(servers.artists()->value(0, "albums").toInt(), 1);   // asked for (ItemCounts)
	servers.openArtist("ar-2");                                // on an album, the album artist of none
	ASSERT_TRUE(until([&] { return servers.albums()->count() == 1 && servers.heading() == "A Guest"; }));
	EXPECT_EQ(servers.albums()->value(0, "name").toString(), "Jelly Album");

	servers.search("jelly");
	ASSERT_TRUE(until([&] { return servers.tracks()->count() == 3 && servers.albums()->count() == 1; }));
	EXPECT_EQ(servers.artists()->count(), 1);

	servers.showAlbums();
	ASSERT_TRUE(until([&] { return servers.albums()->count() == 2; }));
	servers.playAlbum("al-1");
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 3 && playback.title() == "First"; }));
	ASSERT_TRUE(until([&] { return !playback.cover().isEmpty(); }));
	ASSERT_TRUE(until([&] { return server.asked_for("/jf/UserPlayedItems/so-1") >= 1; }, 10000));
	for (const auto& a : server.asked)
		if (a.path.startsWith("/jf/Audio/")) {
			EXPECT_TRUE(a.path.startsWith("/jf/Audio/so-1/stream?static=true&ApiKey=tok-123")) << a.path.toStdString();
			break;
		}
	playback.stop();
	for (const auto& a : server.asked) EXPECT_FALSE(a.path.contains("jelly") && a.path.contains("words")) << a.path.toStdString();
	for (const auto& a : server.asked)
		if (!a.path.startsWith("/jf/Users/AuthenticateByName")) EXPECT_FALSE(a.body.contains("jelly words"));

	// Added again at another of its addresses: the same server (by the id it gives itself), at that address now.
	const QString elsewhere = QString(server.address()).replace("127.0.0.1", "localhost") + "/jf";
	servers.add(elsewhere, "me", "jelly words");
	ASSERT_TRUE(until([&] { return !servers.busy(); }, 10000));
	EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
	ASSERT_EQ(servers.kept()->count(), 1);
	EXPECT_EQ(servers.kept()->value(0, "key").toString(), key);
	EXPECT_EQ(servers.kept()->value(0, "address").toString(), elsewhere);
	EXPECT_TRUE(servers.said().contains("is among your servers already")) << servers.said().toStdString();

	// The server takes the token no longer: said, with what mends it. Added again it is the one that is
	// there, so the songs of it in the queue play on (forgotten first, it would come back as another).
	withdrawn = true;
	servers.showAlbums();
	ASSERT_TRUE(until([&] { return servers.failed(); }));
	EXPECT_TRUE(servers.said().contains("add it again")) << servers.said().toStdString();
	EXPECT_FALSE(servers.said().contains("forget")) << servers.said().toStdString();
	servers.add(elsewhere, "me", "jelly words");
	ASSERT_TRUE(until([&] { return !servers.busy(); }, 10000));
	EXPECT_FALSE(servers.failed()) << servers.said().toStdString();
	ASSERT_EQ(servers.kept()->count(), 1);
	EXPECT_EQ(servers.kept()->value(0, "key").toString(), key);

	// Kept: the token, not the password.
	playback.saveState();
	const QByteArray state = [&] {
		QFile f(shelf.state);
		return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
	}();
	EXPECT_FALSE(state.contains("jelly words"));
	EXPECT_TRUE(state.contains("tok-123"));

	// Forgotten a moment before the program ends: the sign-out still gets there.
	servers.forget(key);
	EXPECT_EQ(servers.kept()->count(), 0);
	held.reset();
	EXPECT_EQ(server.asked_for("/jf/Sessions/Logout"), 1);
}

// Servers of one's own that really run (Navidrome, Jellyfin, anything else of the kind), named in
// ARIETTA_TEST_SERVERS as "ADDRESS USER PASSWORD", one a line or with ";" between them, with a
// few albums on them: each is added, its albums, an album, its artists, an artist and a search
// shown, an album played (on no output) to its end, and the server forgotten. Run only where
// such servers are named: tests never ask a server nobody set up for them.
TEST(App, RealServersOfOnesOwn) {
	const char* named = std::getenv("ARIETTA_TEST_SERVERS");
	if (!named || !*named) GTEST_SKIP() << "ARIETTA_TEST_SERVERS names no server";
	for (const QString& line : QString::fromUtf8(named).split(QRegularExpression("[;\n]"), Qt::SkipEmptyParts)) {
		const QStringList parts = line.trimmed().split(' ', Qt::SkipEmptyParts);
		ASSERT_EQ(parts.size(), 3) << line.toStdString();
		SCOPED_TRACE(parts[0].toStdString());
		Shelf shelf("app-real-server");
		LibraryStore library(shelf.db);
		Playback playback(&library, shelf.state, nowhere());
		Servers servers(&playback, QString::fromStdString((shelf.dir / "pictures").generic_string()));
		servers.add(parts[0], parts[1], parts[2] + "-wrong");
		ASSERT_TRUE(until([&] { return !servers.busy(); }, 20000));
		EXPECT_TRUE(servers.failed());
		EXPECT_EQ(servers.kept()->count(), 0);
		std::cout << "  a wrong password: " << servers.said().toStdString() << "\n";
		servers.add(parts[0], parts[1], parts[2]);
		ASSERT_TRUE(until([&] { return !servers.busy(); }, 20000));
		ASSERT_FALSE(servers.failed()) << servers.said().toStdString();
		ASSERT_EQ(servers.kept()->count(), 1);
		ASSERT_TRUE(until([&] { return servers.albums()->count() > 0; }, 20000));
		std::cout << "  " << servers.shownName().toStdString() << ": " << servers.albums()->count() << " albums, the first "
		          << servers.albums()->value(0, "name").toString().toStdString() << " by " << servers.albums()->value(0, "artist").toString().toStdString()
		          << " (" << servers.albums()->value(0, "songs").toInt() << " songs, " << servers.albums()->value(0, "seconds").toInt() << " s)\n";
		for (int i = 0; i < servers.albums()->count(); ++i) {
			EXPECT_FALSE(servers.albums()->value(i, "name").toString().isEmpty()) << i;
			EXPECT_GT(servers.albums()->value(i, "songs").toInt(), 0) << servers.albums()->value(i, "name").toString().toStdString();
		}
		// The album with the most songs.
		int most = 0;
		for (int i = 1; i < servers.albums()->count(); ++i)
			if (servers.albums()->value(i, "songs").toInt() > servers.albums()->value(most, "songs").toInt()) most = i;
		const QString album = servers.albums()->value(most, "key").toString();
		const QString album_name = servers.albums()->value(most, "name").toString();
		const int songs = servers.albums()->value(most, "songs").toInt();
		servers.openAlbum(album);
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.view() == "album" && servers.tracks()->count() == songs; }, 20000))
		    << servers.tracks()->count() << " of " << songs << ": " << servers.said().toStdString();
		EXPECT_EQ(servers.heading(), album_name);
		std::cout << "  " << album_name.toStdString() << " by " << servers.headingBy().toStdString() << ":";
		for (int i = 0; i < servers.tracks()->count(); ++i) {
			std::cout << " " << servers.tracks()->value(i, "disc").toInt() << "." << servers.tracks()->value(i, "number").toInt() << " "
			          << servers.tracks()->value(i, "title").toString().toStdString() << " (" << servers.tracks()->value(i, "kind").toString().toStdString() << ")";
			if (i > 0) {
				const int a = servers.tracks()->value(i - 1, "disc").toInt() * 1000 + servers.tracks()->value(i - 1, "number").toInt();
				const int b = servers.tracks()->value(i, "disc").toInt() * 1000 + servers.tracks()->value(i, "number").toInt();
				EXPECT_LT(a, b) << "in the order of discs and tracks";
			}
		}
		std::cout << "\n";
		const QString first_title = servers.tracks()->value(0, "title").toString();
		servers.goBack();
		servers.showArtists();
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.artists()->count() > 0; }, 20000)) << servers.said().toStdString();
		std::cout << "  " << servers.artists()->count() << " artists\n";
		servers.openArtist(servers.artists()->value(0, "key").toString());
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.view() == "artist"; }, 20000)) << servers.said().toStdString();
		EXPECT_GT(servers.albums()->count(), 0) << servers.heading().toStdString() << " has no albums";
		servers.goBack();
		// A search for the album's first word.
		const QString word = album_name.split(' ', Qt::SkipEmptyParts).value(0);
		servers.search(word);
		ASSERT_TRUE(until([&] { return !servers.busy() && servers.view() == "search"; }, 20000)) << servers.said().toStdString();
		bool found = false;
		for (int i = 0; i < servers.albums()->count(); ++i) found |= servers.albums()->value(i, "name").toString() == album_name;
		EXPECT_TRUE(found) << "a search for " << word.toStdString() << " finds " << servers.albums()->count() << " albums";
		std::cout << "  a search for " << word.toStdString() << ": " << servers.artists()->count() << " artists, " << servers.albums()->count() << " albums, "
		          << servers.tracks()->count() << " songs\n";
		// The album played to its end, every song heard and said to the server.
		servers.playAlbum(album);
		ASSERT_TRUE(until([&] { return playback.queue()->count() == songs && playback.title() == first_title; }, 20000))
		    << playback.queue()->count() << " " << playback.title().toStdString() << " " << playback.message().toStdString();
		ASSERT_TRUE(until([&] { return playback.playing() && playback.position() > 0.5; }, 20000)) << playback.message().toStdString();
		std::cout << "  playing: " << playback.title().toStdString() << ", " << playback.sourceText().toStdString() << "\n";
		ASSERT_TRUE(until([&] { return !playback.cover().isEmpty(); }, 20000));
		ASSERT_TRUE(until([&] { return !playback.playing() && playback.title() == first_title; }, 30000 + songs * 5000))
		    << playback.title().toStdString() << " " << playback.message().toStdString();
		// A song of each kind of file on the server, played as the file it is.
		QStringList kinds;
		for (int a = 0; a < servers.albums()->count() || servers.view() != "albums"; ++a) {
			if (servers.view() != "albums") {
				servers.showAlbums();
				ASSERT_TRUE(until([&] { return !servers.busy() && servers.view() == "albums" && servers.albums()->count() > 0; }, 20000));
				if (a >= servers.albums()->count()) break;
			}
			servers.openAlbum(servers.albums()->value(a, "key").toString());
			ASSERT_TRUE(until([&] { return !servers.busy() && servers.view() == "album" && servers.tracks()->count() > 0; }, 20000));
			for (int i = 0; i < servers.tracks()->count(); ++i) {
				const QString kind = servers.tracks()->value(i, "kind").toString();
				if (kinds.contains(kind)) continue;
				kinds << kind;
				const QString title = servers.tracks()->value(i, "title").toString();
				servers.playTracks(i);
				ASSERT_TRUE(until([&] { return playback.title() == title && playback.playing() && playback.position() > 0.5; }, 20000))
				    << kind.toStdString() << ": " << playback.title().toStdString() << " " << playback.message().toStdString();
				std::cout << "  " << kind.toStdString() << ": " << playback.sourceText().toStdString() << "; " << playback.pathText().toStdString() << "\n";
				playback.stop();
			}
			servers.goBack();
		}
		const QString key = servers.kept()->value(0, "key").toString();
		until([] { return false; }, 2000);   // the last play said to the server
		servers.forget(key);
		EXPECT_EQ(servers.kept()->count(), 0);
	}
}


// The window is there at once: the albums and the playlists to begin with, the rest a moment later
// from a thread; what is changed meanwhile, and a program that ends at once, lose nothing.
TEST(App, ALibraryOpensQuickly) {
	Shelf shelf("app-quick");
	qint64 rule = 0;
	{
		LibraryStore library(shelf.db);
		rule = library.newSmartPlaylist("Long enough", "length > 0.5");
		ASSERT_NE(rule, 0);
	}
	const auto entries = [](LibraryStore& library) { return library.playlists()->count() == 1 ? library.playlists()->value(0, "entries").toInt() : -1; };
	LibraryStore whole(shelf.db);
	const int all = entries(whole);
	ASSERT_GT(all, 0);
	{
		LibraryStore library(shelf.db, nullptr, true);
		EXPECT_FALSE(library.empty());
		EXPECT_EQ(library.albums()->count(), whole.albums()->count());
		EXPECT_EQ(library.playlists()->count(), 1);
		EXPECT_EQ(library.artists()->count(), 0);
		EXPECT_TRUE(library.browseChoices().isEmpty());
		EXPECT_TRUE(until([&] { return library.artists()->count() > 0 && entries(library) == all; }, 5000));
		EXPECT_EQ(library.artists()->count(), whole.artists()->count());
		EXPECT_EQ(library.summary(), whole.summary());
		EXPECT_EQ(library.browseChoices(), whole.browseChoices());
	}
	{
		// A scan at once, as the program does.
		LibraryStore library(shelf.db, nullptr, true);
		library.rescan();
		EXPECT_TRUE(until([&] { return !library.scanning() && library.artists()->count() > 0 && entries(library) == all; }, 10000));
		EXPECT_EQ(library.artists()->count(), whole.artists()->count());
		EXPECT_EQ(library.albums()->count(), whole.albums()->count());
	}
	for (int i = 0; i < 10; ++i) LibraryStore gone(shelf.db, nullptr, true);
	QCoreApplication::processEvents();
	const QString none = QString::fromStdString((shelf.dir / "nothing.db").generic_string());
	LibraryStore fresh(none, nullptr, true);
	EXPECT_TRUE(fresh.empty());
	until([] { return false; }, 200);
	EXPECT_TRUE(fresh.empty());
	EXPECT_EQ(fresh.summary(), QString());
}

// Several tracks chosen in a list (KeyedList.qml): played and put to play next in the order of
// the list, rated and their ratings taken away as one change (every list that shows them follows,
// the table of all tracks too), taken out of a playlist made by hand (not out of one that keeps
// itself), out of the queue and moved to play next, written as other files with nothing kept in
// step, handed to a program of the listener's own in one call; each said as it is done.
TEST(App, ManyTracksChosenAtOnce) {
	Shelf shelf("app-many");
	shelf.put("Other Band - Other Album (2021)/01 - Third.wav", 1.0);
	shelf.put("Other Band - Other Album (2021)/02 - Fourth.wav", 1.0);
	{
		arietta::Library lib(shelf.db.toStdString());
		arietta::ScanOptions options;
		options.helper = ARIETTA_PROBE_PATH;
		arietta::scan(lib, options);
	}
	LibraryStore library(shelf.db);
	Playback playback(&library, {}, nowhere());
	library.lookAtTracks();
	RowModel* table = library.tracks();
	ASSERT_EQ(table->count(), 4);
	const auto titles = [](RowModel* list) {
		QStringList all;
		for (const QVariant& t : list->values("title")) all.push_back(t.toString());
		return all.join(", ");
	};
	ASSERT_EQ(titles(table).toStdString(), "First, Second, Third, Fourth");
	const QVariantList id = table->values("trackId");
	EXPECT_TRUE(table->values("no such role").isEmpty());
	EXPECT_EQ(table->values("rate").value(0).toInt(), 8000);
	EXPECT_EQ(table->values("bits").value(0).toInt(), 16);

	// Played, and more put to play next: in the order they were chosen in.
	playback.playTracks({id[1], id[3]}, 0);
	ASSERT_TRUE(until([&] { return playback.playing() && playback.title() == "Second"; }));
	playback.queueTracks({id[0], id[2]}, true);
	const auto queue_is = [&](const QString& want) { return until([&] { return titles(playback.queue()) == want; }, 3000); };
	EXPECT_TRUE(queue_is("Second, First, Third, Fourth")) << titles(playback.queue()).toStdString();
	const auto entry = [&](const QString& title) {
		for (int i = 0; i < playback.queue()->count(); ++i)
			if (playback.queue()->value(i, "title").toString() == title) return playback.queue()->value(i, "entryId");
		return QVariant();
	};
	// Moved to play next (what is heard stays where it is), taken out of the queue.
	playback.moveEntriesNext({entry("Fourth"), entry("Second"), entry("Third")});
	EXPECT_TRUE(queue_is("Second, Third, Fourth, First")) << titles(playback.queue()).toStdString();
	EXPECT_EQ(playback.message().toStdString(), "2 tracks will play next.");
	playback.removeEntries({entry("Fourth"), entry("First"), 987654});
	EXPECT_TRUE(queue_is("Second, Third")) << titles(playback.queue()).toStdString();
	EXPECT_EQ(playback.message().toStdString(), "2 tracks taken out of the queue.");
	EXPECT_EQ(playback.title(), "Second");
	playback.stop();

	// Rated as one, and every list that shows them follows at once.
	library.openAlbum(table->value(0, "albumId").toLongLong());
	playback.rateTracks({id[0], id[2], id[0]}, 8);
	EXPECT_EQ(playback.message().toStdString(), "2 tracks rated 4 of 5.");
	EXPECT_EQ(table->values("rating"), (QVariantList{8, 0, 8, 0}));
	EXPECT_EQ(library.albumTracks()->value(0, "rating").toInt(), 8);
	EXPECT_EQ(library.ratingOf(id[2].toLongLong()), 8);
	library.rate(id[1].toLongLong(), 6);                          // one, as before: the table follows too
	EXPECT_EQ(table->value(1, "rating").toInt(), 6);
	playback.rateTracks({id[0], id[1], id[2]}, 0);
	EXPECT_EQ(playback.message().toStdString(), "The ratings of 3 tracks taken away.");
	EXPECT_EQ(table->values("rating"), (QVariantList{0, 0, 0, 0}));

	// Out of a playlist made by hand, wherever they stand in it; not out of one that keeps itself.
	const qint64 mine = library.newPlaylist("Mine");
	library.addTracksToPlaylist(mine, id);
	library.addTracksToPlaylist(mine, {id[0]});
	library.openPlaylist(mine);
	ASSERT_EQ(titles(library.playlistEntries()).toStdString(), "First, Second, Third, Fourth, First");
	library.removeFromPlaylistAt(mine, {4, 0, 2, 2, 3});
	EXPECT_EQ(titles(library.playlistEntries()).toStdString(), "Second");
	const qint64 rule = library.newSmartPlaylist("Long enough", "length > 0.5");
	library.openPlaylist(rule);
	ASSERT_EQ(library.playlistEntries()->count(), 4);
	library.removeFromPlaylistAt(rule, {0, 1});
	EXPECT_EQ(library.playlistEntries()->count(), 4);

	// Written as other files: each once, under a name that says what they are, never in step.
	const QVariantMap what{{"tracks", QVariantList{id[2], id[0], id[2]}}};
	const QVariantMap about = library.convertWhat(what);
	EXPECT_EQ(about.value("name").toString().toStdString(), "2 chosen tracks");
	EXPECT_EQ(about.value("tracks").toInt(), 2);
	const QString out = QString::fromStdString((shelf.dir / "converted").generic_string());
	QDir().mkpath(out);
	const QStringList plan = library.convertPlan(what, {{"kind", "flac"}, {"folder", out}, {"inStep", true}});
	EXPECT_EQ(plan.value(0).toStdString(), "2 files to make.") << plan.join(" | ").toStdString();

	// Files that are not there are said, and nothing is opened.
	const fs::path fourth = shelf.dir / "music" / "Other Band - Other Album (2021)" / "02 - Fourth.wav";
	fs::rename(fourth, shelf.dir / "away.wav");
	library.showFiles({id[3]});
	EXPECT_EQ(library.notice().toStdString(), "The files are not there (any more).");
	library.runToolOn({{"name", "Lister"}, {"command", "arietta-no-such-program-anywhere %F"}}, {id[3]});
	EXPECT_EQ(library.notice().toStdString(), "The files are not there (any more), so Lister was not started.");
	fs::rename(shelf.dir / "away.wav", fourth);

#ifndef _WIN32
	// A program of the listener's own, given every file chosen in one call, in the folder they share.
	const fs::path script = shelf.dir / "tool.sh", told_file = shelf.dir / "told.txt";
	const std::string body = "pwd > \"$0.tmp\"; printf '%s\\n' \"$@\" >> \"$0.tmp\"; mv \"$0.tmp\" '" + told_file.generic_string() + "'\n";
	test_files::write_file("app-many/tool.sh", test_files::Bytes(body.begin(), body.end()));
	const auto told = [&] {
		QFile f(QString::fromStdString(told_file.generic_string()));
		if (!f.open(QIODevice::ReadOnly)) return QStringList();
		return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
	};
	library.runToolOn({{"name", "Lister"}, {"command", QString::fromStdString("/bin/sh '" + script.generic_string() + "' %F")}}, {id[2], id[0], id[2]});
	ASSERT_TRUE(until([&] { return told().size() == 3; }, 10000)) << told().join(" | ").toStdString() << " / " << library.notice().toStdString();
	const QString music = QString::fromStdString((shelf.dir / "music").generic_string());
	EXPECT_EQ(told(), (QStringList{music, music + "/Other Band - Other Album (2021)/01 - Third.wav", music + "/App Band - App Album (2020)/01 - First.wav"}));
#endif
}

// Lets the app's own events happen for so long.
void idle_for(int ms) { until([] { return false; }, ms); }

// A newer Arietta: nobody is asked unless the listener switches it on or presses "Look now"; of
// the answer only a version in the tag is taken, the page is made from the project's address and
// never from the answer, and a newer release is said once in the bar and then under the setting.
// From the Microsoft Store: it brings newer ones, so nobody is asked, whatever was set before.
TEST(App, AnAriettaFromTheStoreLooksForNoReleases) {
	Shelf shelf("app-releases-store");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	playback.setSetting(QStringLiteral("releases"), true);
	FakeCatalogue github;
	qputenv("ARIETTA_TEST_STORE", "1");
	{
		ReleaseWatch releases(&playback, 0);
		releases.setAddress(github.address() + "/repos/ariettaplayer/arietta");
		releases.setMayAsk(true);
		EXPECT_TRUE(releases.store());
		EXPECT_FALSE(releases.on());
		EXPECT_FALSE(releases.askFirst());
		releases.lookNow();
		releases.lookIfDue();
		idle_for(300);
	}
	qunsetenv("ARIETTA_TEST_STORE");
	EXPECT_TRUE(github.asked.isEmpty());
	EXPECT_FALSE(ReleaseWatch(&playback, 60000).store());
}

TEST(App, ANewerReleaseIsSaidOnlyWhereAsked) {
	Shelf shelf("app-releases");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	FakeCatalogue github;
	QByteArray tag = "v99.1.0", html = "https://example.com/elsewhere";
	int status = 200;
	github.answer_asked = [&](const FakeCatalogue::Asked&) -> std::pair<int, QByteArray> {
		return {status, R"({"tag_name": ")" + tag + R"(", "html_url": ")" + html + R"(", "body": "<img src=\"http://127.0.0.1:9/x\">", "assets": []})"};
	};
	{
		ReleaseWatch releases(&playback, 0);
		releases.setAddress(github.address() + "/repos/ariettaplayer/arietta");
		// Off: nothing is asked, also when it would be due.
		EXPECT_FALSE(releases.on());
		idle_for(300);
		releases.lookIfDue();
		idle_for(200);
		EXPECT_TRUE(github.asked.isEmpty());
		EXPECT_TRUE(releases.newer().isEmpty());

		// "Look now" asks once, with nothing but Arietta's name and version.
		releases.lookNow();
		ASSERT_TRUE(until([&] { return !releases.busy(); }, 10000));
		ASSERT_EQ(github.asked.size(), 1);
		EXPECT_EQ(github.asked[0].path, "/repos/ariettaplayer/arietta/releases/latest");
		EXPECT_TRUE(github.asked[0].agent.startsWith("Arietta/" + releases.own() + " ")) << github.asked[0].agent.toStdString();
		EXPECT_EQ(releases.newer(), "99.1.0");
		EXPECT_FALSE(releases.failed());
		// Its page is the project's own, whatever the answer named.
		EXPECT_EQ(releases.page(), "https://github.com/ariettaplayer/arietta/releases/tag/v99.1.0");
		EXPECT_EQ(playback.message(), "Arietta 99.1.0 is out: Settings, General, has its page.");
		// Said once in the bar.
		playback.dismissMessage();
		releases.lookNow();
		ASSERT_TRUE(until([&] { return !releases.busy(); }, 10000));
		EXPECT_EQ(github.asked.size(), 2);
		EXPECT_TRUE(playback.message().isEmpty()) << playback.message().toStdString();
		EXPECT_EQ(releases.newer(), "99.1.0");

		// What is not a version is not taken: a pre-release's tag, words, a version of this one.
		for (const QByteArray& t : {QByteArray("v99.2.0-rc1"), QByteArray("nightly"), QByteArray("v99.2.0.1.5"), QByteArray("")}) {
			tag = t;
			releases.lookNow();
			ASSERT_TRUE(until([&] { return !releases.busy(); }, 10000));
			EXPECT_TRUE(releases.failed()) << t.toStdString();
			EXPECT_EQ(releases.newer(), "99.1.0") << t.toStdString();
		}
		tag = "v" + releases.own().toUtf8();
		releases.lookNow();
		ASSERT_TRUE(until([&] { return !releases.busy(); }, 10000));
		EXPECT_TRUE(releases.newer().isEmpty());
		EXPECT_TRUE(releases.page().isEmpty());
		EXPECT_EQ(releases.said(), "This is the newest release, " + releases.own() + ".");

		// Told to wait, or an answer that cannot be about a release: said, nothing taken.
		status = 403;
		tag = "v99.3.0";
		releases.lookNow();
		ASSERT_TRUE(until([&] { return !releases.busy(); }, 10000));
		EXPECT_TRUE(releases.failed());
		EXPECT_TRUE(releases.newer().isEmpty());
		status = 200;

		// Switched on a moment after an answer: nothing more is asked then.
		releases.setOn(true);
		idle_for(200);
		const int before = github.asked.size();
		EXPECT_EQ(before, 8);
		releases.setOn(false);
		// Switched on a day after it: asked at once (also an hour after a question without an
		// answer, which holds back only the timer), then not again within a day, then again after one.
		playback.setSetting("releasesLooked", QDateTime::currentSecsSinceEpoch() - 25 * 3600);
		releases.setOn(true);
		ASSERT_TRUE(until([&] { return github.asked.size() == before + 1 && !releases.busy(); }, 10000));
		EXPECT_EQ(releases.newer(), "99.3.0");
		releases.lookIfDue();
		idle_for(200);
		EXPECT_EQ(github.asked.size(), before + 1);
		playback.setSetting("releasesLooked", QDateTime::currentSecsSinceEpoch() - 25 * 3600);
		releases.lookIfDue();
		ASSERT_TRUE(until([&] { return github.asked.size() == before + 2 && !releases.busy(); }, 10000));
	}
	{
		// A newer release found before is known at the next start without asking; switched on,
		// the first look waits for its time after the start.
		const int before = github.asked.size();
		ReleaseWatch releases(&playback, 300);
		releases.setAddress(github.address() + "/repos/ariettaplayer/arietta");
		EXPECT_TRUE(releases.on());
		EXPECT_EQ(releases.newer(), "99.3.0");
		playback.setSetting("releasesLooked", 0);
		idle_for(100);
		EXPECT_EQ(github.asked.size(), before);
		ASSERT_TRUE(until([&] { return github.asked.size() == before + 1 && !releases.busy(); }, 10000));
		// Off again: nothing more.
		releases.setOn(false);
		playback.setSetting("releasesLooked", 0);
		releases.lookIfDue();
		idle_for(200);
		EXPECT_EQ(github.asked.size(), before + 1);
	}
	// The numbers of a version.
	EXPECT_EQ(release_numbers("v0.4.0"), (std::vector<int>{0, 4, 0}));
	EXPECT_EQ(release_numbers("1.2"), (std::vector<int>{1, 2}));
	EXPECT_TRUE(release_numbers("1").empty());
	EXPECT_TRUE(release_numbers("v1.2.3-beta").empty());
	EXPECT_TRUE(release_numbers("12345.0.0").empty());
	EXPECT_TRUE(later_release("0.10.0", "0.9.9"));
	EXPECT_TRUE(later_release("1.0", "0.99.99"));
	EXPECT_FALSE(later_release("0.3", "0.3.0"));
	EXPECT_FALSE(later_release("0.3.0", "0.3.1"));
	EXPECT_FALSE(later_release("nightly", "0.1.0"));
}

// The AutoEq project's list of headphones, as its INDEX.md has it (lines of its own form, with
// lines of other forms and lines that would lead elsewhere among them).
const QByteArray kHeadphoneList =
    "# Index\n"
    "This is a list of all equalization profiles.\n"
    "\n"
    "- [1MORE Aero (ANC Off)](./HypetheSonics/GRAS%20RA0045%20in-ear/1MORE%20Aero%20(ANC%20Off)) by HypetheSonics on GRAS RA0045\n"
    "- [Sennheiser HD 650](./crinacle/GRAS%2043AG-7%20over-ear/Sennheiser%20HD%20650) by crinacle on GRAS 43AG-7\n"
    "- [Sennheiser HD 650](./oratory1990/over-ear/Sennheiser%20HD%20650) by oratory1990\n"
    "- [Sennheiser HD 650](./Super%20Review/over-ear/Sennheiser%20HD%20650) by Super Review\n"
    "- [Sennheiser HD 6XX](./oratory1990/over-ear/Sennheiser%20HD%206XX) by oratory1990\n"
    "- [Sennheiser HD 660 S](./oratory1990/over-ear/Sennheiser%20HD%20660%20S) by oratory1990\n"
    "- [Other HD 650 Pads](./Rtings/over-ear/Other%20HD%20650%20Pads) by Rtings\n"
    "- [Elsewhere](./oratory1990/../../Elsewhere) by oratory1990\n"
    "- [Too deep](./oratory1990/over-ear/x/Too%20deep) by oratory1990\n"
    "- [Not its name](./oratory1990/over-ear/Something%20else) by oratory1990\n"
    "- [Someone else](./crinacle/over-ear/Someone%20else) by oratory1990\n"
    "- [Slash](./oratory1990/over-ear/a%2Fb) by oratory1990\n"
    "* [Sennheiser HD 600](./oratory1990/over-ear/Sennheiser%20HD%20600) by oratory1990\n";

TEST(HeadphoneLookup, TheListAndWhatIsFoundInIt) {
	const std::vector<HeadphoneProfile> list = parse_headphone_index(kHeadphoneList);
	ASSERT_EQ(list.size(), 7u);
	EXPECT_EQ(list[0].name, "1MORE Aero (ANC Off)");
	EXPECT_EQ(list[0].measurer, "HypetheSonics");
	EXPECT_EQ(list[0].rig, "GRAS RA0045 in-ear");
	EXPECT_EQ(list[0].place, "HypetheSonics/GRAS RA0045 in-ear/1MORE Aero (ANC Off)");
	EXPECT_EQ(list[2].measurer, "oratory1990");
	EXPECT_EQ(list[3].measurer, "Super Review");
	// The address of a profile, each part as an address writes it.
	EXPECT_EQ(headphone_profile_address("https://x/results", list[0]),
	          "https://x/results/HypetheSonics/GRAS%20RA0045%20in-ear/1MORE%20Aero%20%28ANC%20Off%29/1MORE%20Aero%20%28ANC%20Off%29%20ParametricEQ.txt");

	const auto names = [&](const QString& words) {
		QStringList found;
		for (const int i : find_headphones(list, words, 10)) found << list[i].name + " / " + list[i].measurer;
		return found;
	};
	// The name as typed first, by the measurers AutoEq's page names first; then names that begin or
	// end so (the model without its maker); then words that begin so; then the rest.
	EXPECT_EQ(names("hd 650"), QStringList({"Sennheiser HD 650 / oratory1990", "Sennheiser HD 650 / crinacle", "Sennheiser HD 650 / Super Review",
	                                         "Other HD 650 Pads / Rtings"}));
	EXPECT_EQ(names("sennheiser hd 650"), QStringList({"Sennheiser HD 650 / oratory1990", "Sennheiser HD 650 / crinacle",
	                                                    "Sennheiser HD 650 / Super Review"}));
	// Spaces and capitals aside.
	EXPECT_EQ(names("HD650").size(), 4);
	// Numbers as numbers.
	EXPECT_EQ(names("SENNHEISER"), QStringList({"Sennheiser HD 6XX / oratory1990", "Sennheiser HD 650 / oratory1990", "Sennheiser HD 650 / crinacle",
	                                             "Sennheiser HD 650 / Super Review", "Sennheiser HD 660 S / oratory1990"}));
	EXPECT_EQ(names("aero anc"), QStringList({"1MORE Aero (ANC Off) / HypetheSonics"}));
	EXPECT_TRUE(names("").isEmpty());
	EXPECT_TRUE(names("nothing like it").isEmpty());
	int found = 0;
	EXPECT_EQ(find_headphones(list, "sennheiser", 2, &found).size(), 2u);
	EXPECT_EQ(found, 5);
}

TEST(App, HeadphoneProfilesAreLookedUpOnlyWhenAsked) {
	Shelf shelf("app-headphones");
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	FakeCatalogue autoeq;
	const QByteArray profile = "Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 6.4 dB Q 0.70\nFilter 2: ON PK Fc 8800 Hz Gain 5.1 dB Q 1.42\n";
	QByteArray list = kHeadphoneList, answer_profile = profile;
	autoeq.answer = [&](const QString& path) -> std::pair<int, QByteArray> {
		if (path == "/results/INDEX.md") return {200, list};
		if (path == "/results/oratory1990/over-ear/Sennheiser%20HD%20650/Sennheiser%20HD%20650%20ParametricEQ.txt") return {200, answer_profile};
		return {404, "not here"};
	};
	const QString cache = QString::fromStdString((shelf.dir / "cache").generic_string());
	{
		HeadphoneLookup headphones(&playback, cache);
		headphones.setAddress(autoeq.address() + "/results");
		// Nothing is asked until the listener looks.
		idle_for(200);
		EXPECT_TRUE(autoeq.asked.isEmpty());

		// The list is asked for with nothing but Arietta's name; the words go nowhere.
		headphones.search("hd 650");
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		ASSERT_EQ(autoeq.asked.size(), 1);
		EXPECT_EQ(autoeq.asked[0].path, "/results/INDEX.md");
		EXPECT_TRUE(autoeq.asked[0].agent.startsWith("Arietta/")) << autoeq.asked[0].agent.toStdString();
		ASSERT_EQ(headphones.results().size(), 4);
		const QVariantMap first = headphones.results()[0].toMap();
		EXPECT_EQ(first["name"].toString(), "Sennheiser HD 650");
		EXPECT_EQ(first["measurer"].toString(), "oratory1990");
		EXPECT_FALSE(headphones.failed());

		// Another search within a day asks nothing.
		headphones.search("6xx");
		EXPECT_EQ(headphones.results().size(), 1);
		headphones.search("nothing like it");
		EXPECT_TRUE(headphones.results().isEmpty());
		EXPECT_EQ(headphones.said(), "No headphones of that name in the AutoEq project's list of 7.");
		EXPECT_EQ(autoeq.asked.size(), 1);

		// The one chosen is fetched, kept among the profiles under its name and its measurer's, and used.
		headphones.search("hd 650");
		headphones.take(first["index"].toInt());
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		ASSERT_EQ(autoeq.asked.size(), 2);
		EXPECT_FALSE(headphones.failed()) << headphones.said().toStdString();
		EXPECT_EQ(playback.eqName(), "Sennheiser HD 650 (oratory1990)");
		EXPECT_TRUE(playback.eqProfiles().contains("Sennheiser HD 650 (oratory1990)"));
		QFile kept(QString::fromStdString((shelf.dir / "equalisers" / "Sennheiser HD 650 (oratory1990).txt").generic_string()));
		ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
		EXPECT_EQ(kept.readAll(), profile);

		// The same again is that profile; another one of the same name never takes its place.
		headphones.take(first["index"].toInt());
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		EXPECT_EQ(playback.eqName(), "Sennheiser HD 650 (oratory1990)");
		answer_profile = profile + "Filter 3: ON PK Fc 37 Hz Gain 0.7 dB Q 3.96\n";
		headphones.take(first["index"].toInt());
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		EXPECT_EQ(playback.eqName(), "Sennheiser HD 650 (oratory1990) 2");

		// What is no profile, or none at all, is said and nothing is kept.
		const QStringList before = playback.eqProfiles();
		for (const QByteArray& wrong : {QByteArray("<html>not a profile</html>"), QByteArray()}) {
			answer_profile = wrong;
			headphones.take(first["index"].toInt());
			ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
			EXPECT_TRUE(headphones.failed());
			EXPECT_EQ(headphones.said(), "The AutoEq project has no profile Arietta can read for Sennheiser HD 650 (200).");
			EXPECT_EQ(playback.eqProfiles(), before);
		}
		// Too long to be a profile: let go of.
		answer_profile = QByteArray(200 << 10, 'x');
		headphones.take(first["index"].toInt());
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		EXPECT_EQ(headphones.said(), "The AutoEq project's answer was too long to be a profile.");
		EXPECT_EQ(playback.eqProfiles(), before);
	}
	{
		// The list is kept in the cache: a new start within a day asks nothing for it.
		HeadphoneLookup headphones(&playback, cache);
		headphones.setAddress(autoeq.address() + "/results");
		const qsizetype asked = autoeq.asked.size();
		headphones.search("660");
		EXPECT_EQ(headphones.results().size(), 1);
		EXPECT_EQ((qsizetype)autoeq.asked.size(), asked);
	}
	{
		// A day later it is asked for anew; an answer that is no list is said, and nothing is shown.
		const QString file = cache + "/autoeq-index.md";
		QFile f(file);
		ASSERT_TRUE(f.open(QIODevice::ReadWrite));
		f.setFileTime(QDateTime::currentDateTime().addDays(-2), QFileDevice::FileModificationTime);
		f.close();
		list = "<html>busy</html>";
		HeadphoneLookup headphones(&playback, cache);
		headphones.setAddress(autoeq.address() + "/results");
		const qsizetype asked = autoeq.asked.size();
		headphones.search("660");
		ASSERT_TRUE(until([&] { return !headphones.busy(); }, 10000));
		EXPECT_EQ((qsizetype)autoeq.asked.size(), asked + 1);
		EXPECT_TRUE(headphones.failed());
		EXPECT_EQ(headphones.said(), "The AutoEq project gave an answer Arietta does not understand (200).");
		EXPECT_TRUE(headphones.results().isEmpty());
	}
}

TEST(App, RestoreAProfileAndSwitchBack) {
	Shelf shelf("app-profiles");
	const QString parent = QString::fromStdString(shelf.dir.generic_string());
	Profiles profiles(shelf.db, shelf.state);
	LibraryStore library(shelf.db);
	Playback playback(&library, shelf.state, nowhere());
	profiles.attach(&playback);
	playback.setSetting("listenbrainzToken", "private");
	playback.setSetting("theme", "dark");
	playback.queueAlbum(library.albums()->value(0, "albumId").toLongLong());
	ASSERT_TRUE(until([&] { return playback.queue()->count() == 2; }));
	const auto finished = [&] { return !profiles.status()["busy"].toBool(); };
	profiles.backup(QUrl::fromLocalFile(parent));
	ASSERT_TRUE(until(finished));
	ASSERT_EQ(profiles.status()["stage"].toString(), "saved") << profiles.status()["reason"].toString().toStdString();
	const auto saved = QUrl::fromLocalFile(profiles.status()["path"].toString());
	profiles.inspect(saved);
	ASSERT_TRUE(until(finished));
	ASSERT_EQ(profiles.status()["stage"].toString(), "preview");
	EXPECT_EQ(profiles.status()["queue"].toInt(), 2);
	profiles.cancel();
	profiles.restore();
	EXPECT_TRUE(profiles.status().isEmpty());
	EXPECT_FALSE(profiles.switchProfile(false));
	EXPECT_FALSE(QFileInfo::exists(shelf.state + ".profile"));
	profiles.inspect(saved);
	ASSERT_TRUE(until(finished));
	profiles.restore();
	ASSERT_TRUE(until(finished));
	ASSERT_EQ(profiles.status()["stage"].toString(), "restored") << profiles.status()["reason"].toString().toStdString();
	EXPECT_EQ(Profiles(shelf.db, shelf.state).current(), shelf.db);
	ASSERT_TRUE(profiles.switchProfile(false));
	Profiles restored(shelf.db, shelf.state);
	EXPECT_NE(restored.current(), shelf.db);
	LibraryStore copy(restored.current());
	Playback other(&copy, restored.state(), nowhere());
	EXPECT_EQ(other.setting("theme").toString(), "dark");
	EXPECT_TRUE(other.setting("listenbrainzToken").toString().isEmpty());
	EXPECT_EQ(copy.albums()->count(), 1);
	EXPECT_TRUE(until([&] { return other.queue()->count() == 2; }));
	ASSERT_TRUE(restored.canUndo());
	ASSERT_TRUE(restored.switchProfile(true));
	Profiles original(shelf.db, shelf.state);
	EXPECT_EQ(original.current(), shelf.db);
	EXPECT_EQ(original.state(), shelf.state);
	EXPECT_TRUE(original.canUndo());
	EXPECT_FALSE(original.canGoToFirst());
	// One restored after the other: the library there was at first can be chosen still.
	const auto restore = [&](Profiles& from) {
		from.inspect(saved);
		ASSERT_TRUE(until([&] { return !from.status()["busy"].toBool(); }));
		from.restore();
		ASSERT_TRUE(until([&] { return !from.status()["busy"].toBool(); }));
		ASSERT_TRUE(from.switchProfile(false));
	};
	restore(original);
	Profiles once(shelf.db, shelf.state);
	EXPECT_FALSE(once.canGoToFirst());                      // "previous" is that one
	restore(once);
	Profiles twice(shelf.db, shelf.state);
	EXPECT_NE(twice.current(), once.current());
	ASSERT_TRUE(twice.canGoToFirst());
	ASSERT_TRUE(twice.switchToFirst());
	EXPECT_EQ(Profiles(shelf.db, shelf.state).current(), shelf.db);
}

TEST(App, RelatedTracksIncludeCompilationCreditsWithoutChangingFilters) {
	Shelf shelf("app-related");
	fs::create_directories(shelf.dir / "music/Collection");
	test_files::write_file("app-related/music/Collection/one.flac",
	                       test_files::flac_tagged({{"TITLE","One"}, {"ARTIST","Solo Guest"}, {"ALBUM","Collection"}, {"ALBUMARTIST","Various Artists"},
	                                                {"DATE","1994"}, {"GENRE","Rock \"and\" Roll"}}));
	LibraryStore library(shelf.db);
	library.rescan();
	library.waitForScan();
	const auto before = library.tracksView();
	std::unique_ptr<RowModel> artist(library.relatedTracks("artist", "Solo Guest"));
	ASSERT_EQ(artist->count(), 1);
	const auto links = library.trackLinks(artist->value(0, "trackId").toLongLong());
	EXPECT_EQ(links["artists"].toStringList(), QStringList{"Solo Guest"});
	EXPECT_EQ(links["year"].toInt(), 1994);
	std::unique_ptr<RowModel> genre(library.relatedTracks("genre", "Rock \"and\" Roll"));
	std::unique_ptr<RowModel> year(library.relatedTracks("year", "1994"));
	EXPECT_EQ(genre->count(), 1);
	EXPECT_EQ(year->count(), 1);
	EXPECT_EQ(library.tracksView(), before);
}
