// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The library's playlists, and their way in and out as files.
#include <gtest/gtest.h>
#if defined(__linux__) && GTEST_HAS_DEATH_TEST
#include <csignal>
#include <sqlite3.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "library/db.h"
#include "library/library.h"
#include "library/playlist_file.h"
#include "older_library.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {

using Names = std::vector<std::string>;

FileRecord song(const std::string& title, const std::string& artist, const std::string& album, int track, double seconds = 200) {
	FileRecord f;
	f.size = 1000 + track;
	f.mtime = 5000;
	TrackRecord t;
	t.tags.title = title;
	t.tags.artists = {artist};
	t.tags.album_artists = {artist};
	t.tags.album = album;
	t.tags.track = track;
	t.audio.seconds = seconds;
	t.audio.format = "FLAC";
	t.audio.rate = 44100;
	t.audio.bits = 16;
	t.audio.channels = 2;
	t.audio.lossless = true;
	f.tracks.push_back(t);
	return f;
}

// A library over a folder of the test's own: five songs on two albums. The files need not be
// there for most of what is tested; where they must be, the test makes them.
struct Shelf {
	fs::path dir;
	std::string db;
	std::unique_ptr<Library> lib;
	int64_t root = 0;
	int64_t clock = 1000000;

	explicit Shelf(const std::string& name, bool in_memory = true) {
		dir = test_files::temp_dir() / name;
		fs::remove_all(dir);
		fs::create_directories(dir / "music");
		db = in_memory ? ":memory:" : (dir / "library.db").generic_string();
		open();
		root = lib->add_root((dir / "music").generic_string());
		lib->begin();
		lib->store(root, "Ann/First/01 One.flac", song("One", "Ann", "First", 1, 100));
		lib->store(root, "Ann/First/02 Two.flac", song("Two", "Ann", "First", 2, 110));
		lib->store(root, "Ann/First/03 Three.flac", song("Three", "Ann", "First", 3, 120));
		lib->store(root, "Bob/Second/01 Four.flac", song("Four", "Bob", "Second", 1, 130));
		lib->store(root, "Bob/Second/02 Five.flac", song("Five", "Bob", "Second", 2, 140));
		lib->finish_changes();
		lib->commit();
	}
	void open() {
		lib.reset();
		lib = std::make_unique<Library>(db);
		lib->set_clock([this] { return clock; });
	}
	int64_t track(const std::string& title) {
		for (const TrackRow& t : lib->search(title).tracks)
			if (t.title == title) return t.id;
		return 0;
	}
	std::vector<PlaylistAddition> tracks(const Names& titles) {
		std::vector<PlaylistAddition> out;
		for (const std::string& title : titles) {
			PlaylistAddition a;
			a.track = track(title);
			EXPECT_NE(a.track, 0) << title;
			out.push_back(a);
		}
		return out;
	}
	Names titles(int64_t playlist) {
		Names out;
		for (const PlaylistEntry& e : lib->playlist_entries(playlist)) out.push_back(e.track.title);
		return out;
	}
	std::string path(const std::string& inside) { return (dir / "music" / inside).generic_string(); }
	void touch(const std::string& inside) {
		fs::create_directories(fs::path(path(inside)).parent_path());
		std::ofstream(path(inside)) << "x";
	}
};

// What takes the third version's additions out of a library file again, to make an older one of it.
// Version 14 taken back (playlists found in the folders): its columns are part of a foreign key and
// of an index, which SQLite does not drop, so the table is made again without them. Version 16 (the
// marks of the albums' pictures) goes with it.
void without_version14(Db& db) {
	db.exec(test_files::kWithoutVersion21);
	db.exec("DROP TABLE notes; DROP TABLE editions; DROP TABLE folder_documents; DROP INDEX tracks_release_group; ALTER TABLE files DROP COLUMN signature; ALTER TABLE tracks DROP COLUMN measured_by; ALTER TABLE folder_images DROP COLUMN mtime; ALTER TABLE albums DROP COLUMN cover_mark;"
	        " DROP TABLE passed_lists; DROP INDEX playlists_found;"
	        " CREATE TABLE playlists_before (id INTEGER PRIMARY KEY, name TEXT NOT NULL, folded TEXT NOT NULL, created INTEGER NOT NULL, changed INTEGER NOT NULL, rule TEXT);"
	        " INSERT INTO playlists_before SELECT id, name, folded, created, changed, rule FROM playlists; DROP TABLE playlists;"
	        " ALTER TABLE playlists_before RENAME TO playlists; PRAGMA user_version = 13");
}

const std::string kWithoutVersion3 = "ALTER TABLE tracks DROP COLUMN measured_lufs; ALTER TABLE tracks DROP COLUMN measured_peak; ALTER TABLE tracks DROP COLUMN measured_seconds;"
                                     " ALTER TABLE tracks DROP COLUMN measured_album_lufs; ALTER TABLE tracks DROP COLUMN measured_album_peak;"
                                     " ALTER TABLE tracks DROP COLUMN measured_album_tracks; ";

std::string read(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	std::stringstream all;
	all << in.rdbuf();
	return all.str();
}

}  // namespace

TEST(Playlists, AreMadeNamedAndRemoved) {
	Shelf shelf("lists-names");
	Library& lib = *shelf.lib;
	EXPECT_TRUE(lib.playlists().empty());
	const int64_t evening = lib.add_playlist("  Late\tevening ");
	const int64_t second = lib.add_playlist("late EVENING");       // the name is taken, capitals aside
	const int64_t third = lib.add_playlist("Late evening");
	const int64_t nameless = lib.add_playlist("  ");
	std::vector<PlaylistRow> all = lib.playlists();
	ASSERT_EQ(all.size(), 4u);
	EXPECT_EQ(all[0].name, "Late evening");
	EXPECT_EQ(all[1].name, "late EVENING 2");
	EXPECT_EQ(all[2].name, "Late evening 3");
	EXPECT_EQ(all[3].name, "Playlist");
	EXPECT_EQ(all[0].id, evening);
	EXPECT_EQ(all[0].entries, 0);
	EXPECT_EQ(lib.find_playlist("LATE EVENING"), evening);
	EXPECT_EQ(lib.find_playlist("late evening 3"), third);
	EXPECT_EQ(lib.find_playlist("nothing of the kind"), 0);
	lib.rename_playlist(second, "Morning");
	lib.rename_playlist(third, "morning");                         // another one's name: left as it was
	lib.rename_playlist(nameless, "");                             // no name: left as it was
	lib.rename_playlist(evening, "Late Evening");                  // its own name written differently
	PlaylistRow row;
	ASSERT_TRUE(lib.playlist(second, row));
	EXPECT_EQ(row.name, "Morning");
	ASSERT_TRUE(lib.playlist(third, row));
	EXPECT_EQ(row.name, "Late evening 3");
	ASSERT_TRUE(lib.playlist(evening, row));
	EXPECT_EQ(row.name, "Late Evening");
	lib.remove_playlist(third);
	EXPECT_FALSE(lib.playlist(third, row));
	EXPECT_EQ(lib.playlists().size(), 3u);
}

TEST(Playlists, EntriesAreAddedMovedAndTakenOut) {
	Shelf shelf("lists-entries");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Mix");
	lib.add_to_playlist(list, shelf.tracks({"One", "Two", "Three"}));
	EXPECT_EQ(shelf.titles(list), (Names{"One", "Two", "Three"}));
	lib.add_to_playlist(list, shelf.tracks({"Four", "Five"}), 1);              // before the second
	EXPECT_EQ(shelf.titles(list), (Names{"One", "Four", "Five", "Two", "Three"}));
	lib.add_to_playlist(list, shelf.tracks({"One"}), 99);                      // past the end: at the end; and a track may be in twice
	EXPECT_EQ(shelf.titles(list), (Names{"One", "Four", "Five", "Two", "Three", "One"}));
	lib.add_to_playlist(list, shelf.tracks({"Two"}), 0);
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "One", "Four", "Five", "Two", "Three", "One"}));
	PlaylistRow row;
	ASSERT_TRUE(lib.playlist(list, row));
	EXPECT_EQ(row.entries, 7);
	EXPECT_DOUBLE_EQ(row.seconds, 110 + 100 + 130 + 140 + 110 + 120 + 100);

	lib.move_in_playlist(list, 0, 3);
	EXPECT_EQ(shelf.titles(list), (Names{"One", "Four", "Five", "Two", "Two", "Three", "One"}));
	lib.move_in_playlist(list, 5, 0);
	EXPECT_EQ(shelf.titles(list), (Names{"Three", "One", "Four", "Five", "Two", "Two", "One"}));
	lib.move_in_playlist(list, 1, 99);                                         // past the end: to the end
	EXPECT_EQ(shelf.titles(list), (Names{"Three", "Four", "Five", "Two", "Two", "One", "One"}));
	lib.move_in_playlist(list, 42, 0);                                         // no such entry
	lib.move_in_playlist(list, 2, 2);
	EXPECT_EQ(shelf.titles(list), (Names{"Three", "Four", "Five", "Two", "Two", "One", "One"}));

	lib.remove_from_playlist(list, 1, 2);
	EXPECT_EQ(shelf.titles(list), (Names{"Three", "Two", "Two", "One", "One"}));
	lib.remove_from_playlist(list, 4);
	lib.remove_from_playlist(list, 0);
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "Two", "One"}));
	lib.remove_from_playlist(list, 7);                                         // nothing there
	lib.remove_from_playlist(list, -1);
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "Two", "One"}));
	// The places stay without gaps, so that the next addition lands where it is put.
	lib.add_to_playlist(list, shelf.tracks({"Five"}), 2);
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "Two", "Five", "One"}));
	// The two "Two" are entries of their own.
	const std::vector<PlaylistEntry> entries = lib.playlist_entries(list);
	EXPECT_NE(entries[0].id, entries[1].id);
	EXPECT_EQ(entries[0].track.id, entries[1].track.id);
	EXPECT_TRUE(entries[0].in_library);
	EXPECT_EQ(entries[0].track.artist, "Ann");
	EXPECT_EQ(entries[0].track.album, "First");

	// A playlist that is removed takes its entries with it, and nothing else.
	const int64_t other = lib.add_playlist("Other");
	lib.add_to_playlist(other, shelf.tracks({"Four"}));
	lib.remove_playlist(list);
	EXPECT_TRUE(lib.playlist_entries(list).empty());
	EXPECT_EQ(shelf.titles(other), (Names{"Four"}));
	EXPECT_EQ(lib.summary().tracks, 5);
}

// A file may be in a playlist though the library does not hold it; if the library takes it in
// later, the entry is that track.
// An entry on another computer's share ("//server/share/...") on which no library folder lies is
// not looked for when the list is shown: on Windows looking signs in to that computer. POSIX reads
// "//tmp/x" as this computer's "/tmp/x", which lets the test see whether it was looked for.
TEST(Playlists, AnEntryOnAnotherComputerIsNotLookedFor) {
#ifdef _WIN32
	GTEST_SKIP() << "on Windows such a name would be looked up on the network; the rule is the same code on every system";
#endif
	Shelf shelf("lists-another-computer");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Far");
	shelf.touch("far.flac");
	const std::string here = shelf.path("far.flac");
	ASSERT_EQ(here.substr(0, 1), "/");
	std::vector<PlaylistAddition> what(2);
	what[0].ref.path = here;
	what[1].ref.path = "/" + here;                                 // "//tmp/...": a share of a computer "tmp"
	lib.add_to_playlist(list, what, 0);
	const std::vector<PlaylistEntry> entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_TRUE(entries[0].there);
	EXPECT_FALSE(entries[1].there);
}

// A change that waited in vain for another connection's ("database is locked") leaves this one
// as it was: its next change is a change of its own again. The count of changes used to go up
// before BEGIN could fail, and from then on nothing on that connection began or ended a
// transaction: every statement went in by itself.
TEST(Playlists, AChangeThatWaitedInVainLeavesTheConnectionAsItWas) {
	Shelf shelf("lists-waited-in-vain", false);
	Library& a = *shelf.lib;
	Library b(shelf.db);
	b.wait_at_most(100);
	a.begin();
	EXPECT_THROW(b.add_playlist("x"), DbError);
	a.commit();
	Db look(shelf.db);
	const auto there = [&](const std::string& name) {
		Statement s = look.prepare("SELECT COUNT(*) FROM playlists WHERE name = ?");
		s.bind(1, name);
		s.step();
		return s.integer(0) == 1;
	};
	b.begin();
	b.add_playlist("y");
	EXPECT_FALSE(there("y"));                                      // inside b's change: not yet for others
	b.commit();
	EXPECT_TRUE(there("y"));
}

// A change that fails half way leaves nothing of itself, and the connection goes on as before:
// what it changes next is kept. A statement that threw used to leave the transaction open for
// the rest of the session, so that nothing written on that connection was ever kept.
TEST(Playlists, AChangeThatFailsHalfWayLeavesNothingOfItself) {
	Shelf shelf("lists-half-way", false);
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Half");
	Db look(shelf.db);
	look.exec("CREATE TRIGGER fails_half_way BEFORE INSERT ON playlist_items WHEN NEW.title = 'fails'"
	          " BEGIN SELECT RAISE(ABORT, 'made to fail'); END");
	const auto there = [&](const std::string& name) {              // as another connection sees it
		Statement s = look.prepare("SELECT COUNT(*) FROM playlists WHERE name = ?");
		s.bind(1, name);
		s.step();
		return s.integer(0) == 1;
	};
	std::vector<PlaylistAddition> what(2);
	what[0].ref.path = shelf.path("first.flac");
	what[0].title = "first";
	what[1].ref.path = shelf.path("second.flac");
	what[1].title = "fails";
	EXPECT_THROW(lib.add_to_playlist(list, what), DbError);
	EXPECT_TRUE(lib.playlist_entries(list).empty());              // all or nothing
	lib.add_playlist("after");
	EXPECT_TRUE(there("after"));                                   // kept, and seen by others

	// A part of a larger change that fails spoils all of it, also where the failure was caught.
	{
		Library::Together change(lib);
		lib.add_playlist("with a part that failed");
		EXPECT_THROW(lib.add_to_playlist(list, what), DbError);
		EXPECT_THROW(change.done(), DbError);
	}
	EXPECT_FALSE(there("with a part that failed"));
	EXPECT_TRUE(lib.playlist_entries(list).empty());
	lib.add_playlist("after that");
	EXPECT_TRUE(there("after that"));
}

TEST(Playlists, FilesTheLibraryDoesNotHold) {
	Shelf shelf("lists-outside");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Mixed");
	shelf.touch("elsewhere.flac");
	std::vector<PlaylistAddition> what;
	PlaylistAddition inside;                                       // named by its file, and the library knows it
	inside.ref.path = shelf.path("Ann/First/02 Two.flac");
	inside.title = "what the list called it";
	what.push_back(inside);
	PlaylistAddition outside;
	outside.ref.path = shelf.path("elsewhere.flac");
	outside.title = "Elsewhere";
	outside.artist = "Somebody";
	outside.seconds = 77;
	what.push_back(outside);
	PlaylistAddition gone;
	gone.ref.path = shelf.path("not there.flac");
	what.push_back(gone);
	PlaylistAddition nothing;                                      // names no file: passed over
	what.push_back(nothing);
	PlaylistAddition part;
	part.ref.path = shelf.path("elsewhere.flac");
	part.ref.subtrack = 1;
	part.ref.from = 10;
	part.ref.to = 20;
	what.push_back(part);
	lib.add_to_playlist(list, what, 0);
	std::vector<PlaylistEntry> entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 4u);
	EXPECT_TRUE(entries[0].in_library);
	EXPECT_EQ(entries[0].track.title, "Two");                      // the library's word for it
	EXPECT_FALSE(entries[1].in_library);
	EXPECT_TRUE(entries[1].there);
	EXPECT_EQ(entries[1].track.title, "Elsewhere");
	EXPECT_EQ(entries[1].track.artist, "Somebody");
	EXPECT_DOUBLE_EQ(entries[1].track.seconds, 77);
	EXPECT_EQ(entries[1].track.ref().path, shelf.path("elsewhere.flac"));
	EXPECT_FALSE(entries[2].there);
	EXPECT_EQ(entries[2].track.title, "not there");                // nothing was said about it: its name
	EXPECT_EQ(entries[3].track.ref().subtrack, 1);
	EXPECT_DOUBLE_EQ(entries[3].track.ref().from, 10);
	EXPECT_DOUBLE_EQ(entries[3].track.ref().to, 20);
	PlaylistRow row;
	ASSERT_TRUE(lib.playlist(list, row));
	EXPECT_DOUBLE_EQ(row.seconds, 110 + 77);
	// The gap the nameless one would have left is closed.
	lib.add_to_playlist(list, shelf.tracks({"One"}));
	lib.move_in_playlist(list, 4, 3);
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "Elsewhere", "not there", "One", "elsewhere"}));

	// The library takes the file in: the entry is its track from then on.
	lib.begin();
	lib.store(shelf.root, "elsewhere.flac", song("Elsewhere, Properly", "Somebody Else", "Third", 1, 78));
	lib.finish_changes();
	lib.commit();
	entries = lib.playlist_entries(list);
	EXPECT_TRUE(entries[1].in_library);
	EXPECT_EQ(entries[1].track.title, "Elsewhere, Properly");
	EXPECT_FALSE(entries[4].in_library);                           // the part of that file is not a track the library has
}

// The library's file has no place for a length that is no number (its rule for the column makes
// the whole change fail), so an entry has none where it is given one, wherever it came from.
TEST(Playlists, ALengthThatIsNoNumberIsNone) {
	Shelf shelf("lists-no-length");
	const int64_t list = shelf.lib->add_playlist("Mix");
	std::vector<PlaylistAddition> what;
	for (const double seconds : {std::nan(""), HUGE_VAL, -HUGE_VAL, -5.0, 12.5}) {
		PlaylistAddition a;
		a.ref.path = "/elsewhere/" + std::to_string(what.size()) + ".flac";
		a.seconds = seconds;
		what.push_back(a);
	}
	ASSERT_NO_THROW(shelf.lib->add_to_playlist(list, what));
	const std::vector<PlaylistEntry> entries = shelf.lib->playlist_entries(list);
	ASSERT_EQ(entries.size(), 5u);
	for (size_t i = 0; i < 4; ++i) EXPECT_EQ(entries[i].track.seconds, 0.0) << i;
	EXPECT_EQ(entries[4].track.seconds, 12.5);
	// A list handed over that says so.
	const fs::path file = shelf.dir / "said.m3u";
	std::ofstream(file) << "#EXTM3U\n#EXTINF:NaN,Gone\ngone.mp3\n";
	PlaylistImport made;
	std::string error;
	ASSERT_NO_THROW(EXPECT_TRUE(import_playlist(*shelf.lib, file.generic_string(), "", made, &error))) << error;
	EXPECT_EQ(made.entries, 1);
}

// Entries the library does not hold (a list from another computer) are looked for again only when
// a track came or came back, and then without a question for those under none of the library's
// folders. Until 2026-12-11 each such entry cost a statement prepared anew and a reading of the
// folders at every step of a scan: fifty thousand of them seconds every two seconds, while the
// window's changes waited (the library's second pass of the audit of 2026-12-11).
TEST(Playlists, EntriesFromElsewhereAreNotLookedForAtEveryStep) {
	Shelf shelf("lists-elsewhere");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("From another computer");
	std::vector<PlaylistAddition> many(50000);
	for (size_t i = 0; i < many.size(); ++i) {
		many[i].ref.path = "C:/Users/x/Music/" + std::to_string(i) + ".flac";
		many[i].title = "Song " + std::to_string(i);
	}
	PlaylistAddition later;
	later.ref.path = shelf.path("Later/01 Later.flac");
	later.title = "Later";
	many.push_back(later);
	lib.add_to_playlist(list, many);
	lib.begin();
	lib.finish_changes();
	lib.commit();
	const auto seconds = [](auto&& work) {
		const auto t0 = std::chrono::steady_clock::now();
		work();
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	};
	// A step that changed nothing.
	const double idle = seconds([&] {
		lib.begin();
		lib.finish_changes();
		lib.commit();
	});
	// Speed says nothing under an emulator (tools/distro_check.sh debian-13-arm64).
	const bool timed = !std::getenv("ARIETTA_TEST_EMULATED");
	if (timed) EXPECT_LT(idle, 0.05);   // (0.38 s before, 0.0001 s after on a desktop machine)
	// A track that comes is linked, and the others cost no question each.
	const double linking = seconds([&] {
		lib.begin();
		lib.store(shelf.root, "Later/01 Later.flac", song("Later", "Ann", "Later", 1, 100));
		lib.finish_changes();
		lib.commit();
	});
	if (timed) EXPECT_LT(linking, 0.1);   // (0.006 s)
	const std::vector<PlaylistEntry> entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), many.size());
	EXPECT_TRUE(entries.back().in_library);
	EXPECT_EQ(entries.back().track.title, "Later");
	EXPECT_FALSE(entries.front().in_library);
}

// What happens to the music happens to the entries: a file that is tagged anew or moved is the
// same entry, a file that goes missing stays in the list as what it was, and comes back.
TEST(Playlists, FollowTheirTracks) {
	Shelf shelf("lists-follow");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Mix");
	lib.add_to_playlist(list, shelf.tracks({"One", "Four", "Five"}));
	const int64_t four = shelf.track("Four");

	// Tagged anew and moved.
	lib.begin();
	lib.store(shelf.root, "Ann/First/01 One.flac", song("One, Remastered", "Ann", "First", 1, 101));
	lib.finish_changes();
	lib.commit();
	for (const auto& [path, known] : lib.known_files(shelf.root))
		if (path == "Bob/Second/01 Four.flac") lib.move_file(known.id, shelf.root, "Moved/Four.flac");
	lib.finish_changes();
	std::vector<PlaylistEntry> entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 3u);
	EXPECT_EQ(entries[0].track.title, "One, Remastered");
	EXPECT_EQ(entries[1].track.id, four);
	EXPECT_EQ(entries[1].track.path, shelf.path("Moved/Four.flac"));

	// Missing: still in the list, marked.
	for (const auto& [path, known] : lib.known_files(shelf.root))
		if (path == "Moved/Four.flac") lib.mark_missing(known.id);
	lib.finish_changes();
	entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 3u);
	EXPECT_TRUE(entries[1].in_library);
	EXPECT_FALSE(entries[1].there);
	EXPECT_EQ(entries[1].track.title, "Four");

	// Away for so long that the library forgets the file: the entry keeps what it was, with the
	// place the file was last seen in.
	shelf.clock += 40 * 86400;
	lib.finish_changes();
	EXPECT_EQ(lib.summary().tracks, 4);
	entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 3u);
	EXPECT_FALSE(entries[1].in_library);
	EXPECT_FALSE(entries[1].there);
	EXPECT_EQ(entries[1].track.title, "Four");
	EXPECT_EQ(entries[1].track.artist, "Bob");
	EXPECT_EQ(entries[1].track.album, "Second");
	EXPECT_DOUBLE_EQ(entries[1].track.seconds, 130);
	EXPECT_EQ(entries[1].track.path, shelf.path("Moved/Four.flac"));
	PlaylistRow row;
	ASSERT_TRUE(lib.playlist(list, row));
	EXPECT_DOUBLE_EQ(row.seconds, 101 + 130 + 140);

	// And it comes back: the same entry is the new track.
	lib.begin();
	lib.store(shelf.root, "Moved/Four.flac", song("Four", "Bob", "Second", 1, 130));
	lib.finish_changes();
	lib.commit();
	entries = lib.playlist_entries(list);
	EXPECT_TRUE(entries[1].in_library);
	EXPECT_TRUE(entries[1].there);
	EXPECT_NE(entries[1].track.id, 0);

	// A folder taken out of the library takes no entry out of a playlist.
	lib.remove_root(shelf.root);
	entries = lib.playlist_entries(list);
	ASSERT_EQ(entries.size(), 3u);
	EXPECT_FALSE(entries[0].in_library);
	EXPECT_EQ(entries[0].track.title, "One, Remastered");
	EXPECT_EQ(entries[2].track.title, "Five");
}

TEST(Playlists, GoOutAndComeInAsFiles) {
	Shelf shelf("lists-files");
	Library& lib = *shelf.lib;
	for (const char* file : {"Ann/First/01 One.flac", "Ann/First/02 Two.flac", "Bob/Second/01 Four.flac"}) shelf.touch(file);
	const int64_t list = lib.add_playlist("Evening");
	lib.add_to_playlist(list, shelf.tracks({"Four", "One", "Two"}));
	const fs::path file = shelf.dir / "music" / "Lists" / "evening.m3u8";
	std::string error;
	EXPECT_FALSE(export_playlist(lib, list, file.generic_string(), &error));           // no such folder yet
	fs::create_directories(file.parent_path());
	ASSERT_TRUE(export_playlist(lib, list, file.generic_string(), &error)) << error;
	EXPECT_EQ(read(file), "#EXTM3U\n"
	                      "#PLAYLIST:Evening\n"
	                      "#EXTINF:130,Bob - Four\n"
	                      "../Bob/Second/01 Four.flac\n"
	                      "#EXTINF:100,Ann - One\n"
	                      "../Ann/First/01 One.flac\n"
	                      "#EXTINF:110,Ann - Two\n"
	                      "../Ann/First/02 Two.flac\n");
	EXPECT_FALSE(export_playlist(lib, 4242, file.generic_string(), &error));
	// As XSPF and as PLS, by the file's ending: artist, title and album apart in the first.
	const fs::path xspf = file.parent_path() / "evening.xspf";
	ASSERT_TRUE(export_playlist(lib, list, xspf.generic_string(), &error)) << error;
	EXPECT_NE(read(xspf).find("<track>\n      <location>../Bob/Second/01%20Four.flac</location>\n      <title>Four</title>\n      <creator>Bob</creator>\n"
	                          "      <album>Second</album>\n      <duration>130000</duration>\n    </track>"),
	          std::string::npos)
	    << read(xspf);
	const fs::path pls = file.parent_path() / "evening.pls";
	ASSERT_TRUE(export_playlist(lib, list, pls.generic_string(), &error)) << error;
	EXPECT_NE(read(pls).find("File1=../Bob/Second/01 Four.flac\nTitle1=Bob - Four\nLength1=130\n"), std::string::npos) << read(pls);
	for (const fs::path& kind : {xspf, pls}) {
		PlaylistImport again;
		ASSERT_TRUE(import_playlist(lib, kind.generic_string(), "", again, &error)) << error;
		EXPECT_EQ(again.in_library, 3) << kind;
		EXPECT_EQ(shelf.titles(again.playlist), (Names{"Four", "One", "Two"})) << kind;
		lib.remove_playlist(again.playlist);
	}

	// In again: a playlist of its own, with a name of its own, of the same tracks.
	PlaylistImport in;
	ASSERT_TRUE(import_playlist(lib, file.generic_string(), "", in, &error)) << error;
	EXPECT_NE(in.playlist, list);
	EXPECT_EQ(in.name, "Evening 2");
	EXPECT_EQ(in.entries, 3);
	EXPECT_EQ(in.in_library, 3);
	EXPECT_EQ(in.not_there, 0);
	EXPECT_EQ(shelf.titles(in.playlist), (Names{"Four", "One", "Two"}));

	// A list from somewhere else: a file the library does not hold, one that is not there, an
	// address, and a list in the list.
	shelf.touch("loose.flac");
	const fs::path other = shelf.dir / "music" / "from elsewhere.m3u";
	std::ofstream(other) << "#EXTM3U\n#EXTINF:42,Loose One\nloose.flac\nAnn/First/02 Two.flac\nhttp://radio.example/stream\nmissing.flac\nLists/evening.m3u8\n";
	ASSERT_TRUE(import_playlist(lib, other.generic_string(), "", in, &error)) << error;
	EXPECT_EQ(in.name, "from elsewhere");
	EXPECT_EQ(in.entries, 3);
	EXPECT_EQ(in.in_library, 1);
	EXPECT_EQ(in.not_there, 1);
	EXPECT_EQ(in.passed_over, 1);
	EXPECT_EQ(shelf.titles(in.playlist), (Names{"Loose One", "Two", "missing"}));
	ASSERT_TRUE(import_playlist(lib, other.generic_string(), "Named Here", in, &error));
	EXPECT_EQ(in.name, "Named Here");

	// Nothing to take in.
	std::ofstream(shelf.dir / "empty.m3u") << "#EXTM3U\n";
	const size_t before = lib.playlists().size();
	EXPECT_FALSE(import_playlist(lib, (shelf.dir / "empty.m3u").generic_string(), "", in, &error));
	EXPECT_FALSE(import_playlist(lib, (shelf.dir / "none.m3u").generic_string(), "", in, &error));
	EXPECT_EQ(lib.playlists().size(), before);
}

#if defined(__linux__) && GTEST_HAS_DEATH_TEST
// Install a trace only in the test child. Kill it after the schema changes, before
// recording their version or committing. No sleeps or test hooks in the upgrader.
static int stop_before_version(sqlite3* db, char**, const sqlite3_api_routines*) {
	return sqlite3_trace_v2(db, SQLITE_TRACE_STMT, [](unsigned, void*, void*, void* sql) {
		if (std::string_view(static_cast<const char*>(sql)).starts_with("PRAGMA user_version = ")) std::raise(SIGKILL);
		return 0;
	}, nullptr);
}

TEST(Playlists, AProcessKilledDuringUpgradeCanRetry) {
	Shelf shelf("lists-killed", false);
	const int64_t two = shelf.track("Two");
	shelf.lib->set_rating(two, 9);
	shelf.lib.reset();
	{
		Db db(shelf.db);
		db.exec(test_files::kWithoutVersion21);
		db.exec("DROP TABLE notes; DROP TABLE editions; DROP TABLE folder_documents; DROP INDEX tracks_release_group;"
		        " ALTER TABLE files DROP COLUMN signature; PRAGMA user_version = 17");
	}
	ASSERT_EXIT({
		sqlite3_auto_extension(reinterpret_cast<void (*)()>(stop_before_version));
		shelf.open();
		std::_Exit(1);
	}, ::testing::KilledBySignal(SIGKILL), "");
	const std::string copy = shelf.db + ".before-v17";
	for (const auto& file : {shelf.db, copy}) {
		Db db(file, Db::Opening::ReadOnly);
		auto version = db.prepare("PRAGMA user_version");
		ASSERT_TRUE(version.step());
		EXPECT_EQ(version.integer(0), 17);
		auto old = db.prepare("SELECT rating FROM tracks WHERE id=? AND NOT EXISTS (SELECT 1 FROM pragma_table_info('files') WHERE name='signature')");
		old.bind(1, two);
		ASSERT_TRUE(old.step());
		EXPECT_EQ(old.integer(0), 9);
	}
	shelf.open();
	TrackRow row;
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
}
#endif

TEST(Playlists, APartialCopyDoesNotCountAsABackup) {
	Shelf shelf("lists-partial", false);
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
	}
	const std::string copy = shelf.db + ".before-v13";
	std::ofstream(copy) << "interrupted";
	std::ofstream(copy + ".part") << "partial";
	std::ofstream(copy + ".notes") << "keep";
	shelf.open();
	EXPECT_FALSE(fs::exists(copy + ".part"));
	EXPECT_EQ(read(copy + ".notes"), "keep");
	Db before(copy, Db::Opening::ReadOnly);
	auto check = before.prepare("PRAGMA integrity_check");
	ASSERT_TRUE(check.step());
	EXPECT_EQ(check.text(0), "ok");
	auto version = before.prepare("PRAGMA user_version");
	ASSERT_TRUE(version.step());
	EXPECT_EQ(version.integer(0), 13);
}

// Two programs that open an older library at once (the app and arietta-library, or two of the
// app's own threads): the first brings it along, the second finds it brought along. Until
// 2026-12-11 the second had read the version before it waited for the lock, ran the steps again
// from it and failed on the first ("duplicate column"). And before any step the file is copied
// beside itself as it was (`library.db.before-v13`), one such copy kept.
TEST(Playlists, AnOlderLibraryOpenedByTwoAtOnce) {
	Shelf shelf("lists-older-twice", false);
	const int64_t two = shelf.track("Two");
	shelf.lib->set_rating(two, 9);
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
	}
	fs::remove(shelf.db + ".before-v13");
	{
		std::ofstream(shelf.db + ".before-v9") << "an older copy";
	}
	// Both read the version while another holds the lock, and wait for it.
	Db holder(shelf.db);
	holder.exec("BEGIN IMMEDIATE");
	std::string faults[2];
	std::vector<std::thread> openers;
	for (int i = 0; i < 2; ++i)
		openers.emplace_back([&, i] {
			try {
				Library lib(shelf.db);
			} catch (const std::exception& e) {
				faults[i] = e.what();
			}
		});
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	holder.exec("COMMIT");
	for (std::thread& t : openers) t.join();
	EXPECT_EQ(faults[0], "");
	EXPECT_EQ(faults[1], "");
	shelf.open();
	TrackRow row;
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	// The copy from before the steps, and no other.
	ASSERT_TRUE(fs::exists(shelf.db + ".before-v13"));
	EXPECT_FALSE(fs::exists(shelf.db + ".before-v9"));
	Db before(shelf.db + ".before-v13");
	Statement version = before.prepare("PRAGMA user_version");
	ASSERT_TRUE(version.step());
	EXPECT_EQ(version.integer(0), 13);
	Statement rating = before.prepare("SELECT rating FROM tracks WHERE id = ?");
	rating.bind(1, two);
	ASSERT_TRUE(rating.step());
	EXPECT_EQ(rating.integer(0), 9);
}

// A library file of an earlier version is brought along: what it holds stays, and what the
// newer version adds is there.
// A step of the upgrade that fails part way (here: version 14 adds its columns to the playlists,
// then makes a table whose name is taken) leaves the library as it was before the first step,
// its version and everything in it, and the next opening brings it along whole. The steps are one
// transaction: SQLite undoes a change of the tables as it undoes one of their rows.
TEST(Playlists, AnUpgradeThatFailsPartWayLeavesTheLibraryAsItWas) {
	Shelf shelf("lists-older-fails", false);
	const int64_t two = shelf.track("Two");
	shelf.lib->set_rating(two, 9);
	const int64_t list = shelf.lib->add_playlist("Before");
	shelf.lib->add_to_playlist(list, shelf.tracks({"Two"}));
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("CREATE TABLE passed_lists (left_behind INTEGER)");
	}
	const auto columns_of_playlists = [&] {
		Db db(shelf.db);
		std::vector<std::string> names;
		Statement s = db.prepare("PRAGMA table_info(playlists)");
		while (s.step()) names.push_back(s.text(1));
		return names;
	};
	const std::vector<std::string> before = columns_of_playlists();
	EXPECT_THROW(shelf.open(), DbError);
	{
		Db db(shelf.db);
		Statement version = db.prepare("PRAGMA user_version");
		ASSERT_TRUE(version.step());
		EXPECT_EQ(version.integer(0), 13);
		Statement rating = db.prepare("SELECT rating FROM tracks WHERE id = ?");
		rating.bind(1, two);
		ASSERT_TRUE(rating.step());
		EXPECT_EQ(rating.integer(0), 9);
	}
	EXPECT_EQ(columns_of_playlists(), before) << "a part of the step that failed was kept";
	EXPECT_TRUE(fs::exists(shelf.db + ".before-v13"));
	{
		Db db(shelf.db);
		db.exec("DROP TABLE passed_lists");
	}
	shelf.open();
	TrackRow row;
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(shelf.titles(list), (Names{"Two"}));
	EXPECT_NE(columns_of_playlists(), before);
}

TEST(Playlists, AnOlderLibraryFileIsBroughtAlong) {
	Shelf shelf("lists-older", false);
	const int64_t two = shelf.track("Two");
	shelf.lib->set_rating(two, 9);
	shelf.lib->count_play(two);
	shelf.lib.reset();
	{
		// As the first version left it; once with, once without the columns that went into that
		// version without a number of their own.
		Db db(shelf.db);
		without_version14(db);
		db.exec((kWithoutVersion3 + "DROP TABLE listens; DROP TABLE track_edits; DROP TRIGGER playlist_track_gone; DROP TABLE playlist_items; DROP TABLE playlists; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 1").c_str());
	}
	shelf.open();
	TrackRow row;
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(row.play_count, 1);
	EXPECT_EQ(shelf.lib->summary().tracks, 5);
	int64_t list = shelf.lib->add_playlist("After the upgrade");
	shelf.lib->add_to_playlist(list, shelf.tracks({"Two"}));
	EXPECT_EQ(shelf.titles(list), (Names{"Two"}));
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec((kWithoutVersion3 + "DROP TABLE listens; DROP TABLE track_edits; DROP TRIGGER playlist_track_gone; DROP TABLE playlist_items; DROP TABLE playlists; ALTER TABLE tracks DROP COLUMN part_from;"
		                            " ALTER TABLE tracks DROP COLUMN part_to; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 1")
		                .c_str());
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(row.from, 0);
	EXPECT_EQ(shelf.lib->album_tracks(row.album_id).size(), 3u);
	list = shelf.lib->add_playlist("Again");
	shelf.lib->add_to_playlist(list, shelf.tracks({"Two", "One"}));
	EXPECT_EQ(shelf.titles(list), (Names{"Two", "One"}));
	// From the second version (playlists, no measured loudness) to the third: the playlists stay.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec((kWithoutVersion3 + "DROP TABLE listens; DROP TABLE track_edits; ALTER TABLE playlists DROP COLUMN rule; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 2").c_str());
	}
	shelf.open();
	EXPECT_EQ(shelf.titles(shelf.lib->find_playlist("Again")), (Names{"Two", "One"}));
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	// From the third (no playlists that keep themselves) to the fourth: the playlists made by
	// hand are what they were, and one that keeps itself can be made.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE listens; DROP TABLE track_edits; ALTER TABLE playlists DROP COLUMN rule; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 3");
	}
	shelf.open();
	PlaylistRow by_hand;
	ASSERT_TRUE(shelf.lib->playlist(shelf.lib->find_playlist("Again"), by_hand));
	EXPECT_FALSE(by_hand.smart);
	EXPECT_EQ(by_hand.entries, 2);
	EXPECT_EQ(shelf.titles(by_hand.id), (Names{"Two", "One"}));
	const int64_t rated = shelf.lib->add_smart_playlist("Rated", "rated");
	ASSERT_NE(rated, 0);
	EXPECT_EQ(shelf.titles(rated), (Names{"Two"}));
	EXPECT_FALSE(row.measured);
	shelf.lib->store_loudness({{two, -9.5, 0.9}}, -11.0, 0.95);
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_TRUE(row.measured);
	EXPECT_DOUBLE_EQ(row.loudness.track_gain_db, -8.5);
	// From the fourth (no corrections) to the fifth: everything is what it was, and a
	// correction can be made.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE listens; DROP TABLE track_edits; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 4");
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_TRUE(row.measured);
	EXPECT_EQ(shelf.titles(shelf.lib->find_playlist("Rated")), (Names{"Two"}));
	EXPECT_TRUE(shelf.lib->corrections(two).empty());
	EXPECT_TRUE(shelf.lib->correct(two, "title", "Two, corrected"));
	EXPECT_EQ(shelf.lib->corrections(two).size(), 1u);
	// From the fifth (no record of what was listened to) to the sixth: all is what it was, and
	// what had been played is in the record once, at the time it was played last and for the
	// length that is certain of a counted play (half of the track here: 55 of 110 seconds).
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE listens; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 5");
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(row.play_count, 1);
	EXPECT_EQ(shelf.lib->corrections(two).size(), 1u);
	{
		const std::vector<Library::ListenRow> heard = shelf.lib->listens(10);
		ASSERT_EQ(heard.size(), 1u);
		EXPECT_EQ(heard[0].track, two);
		EXPECT_EQ(heard[0].at, row.last_played);
		EXPECT_DOUBLE_EQ(heard[0].seconds, 55);
		EXPECT_TRUE(heard[0].counted);
		const Library::ListeningTotals all = shelf.lib->listening_totals();
		EXPECT_EQ(all.plays, 1);
		EXPECT_DOUBLE_EQ(all.lossless_seconds, 55);
	}
	Library::Listen more;
	more.track = shelf.track("One");
	more.seconds = 100;
	more.counted = true;
	EXPECT_TRUE(shelf.lib->add_listen(more));
	EXPECT_EQ(shelf.lib->listens(10).size(), 2u);
	// From the sixth to the seventh: the files whose album and artist were both taken from their
	// names are read again at the next scan (an artist in a file's name is no longer the album's).
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("UPDATE tracks SET guessed = 23 WHERE title = 'One'; DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 6");
	}
	shelf.open();
	{
		std::vector<std::string> again;
		for (const auto& [path, known] : shelf.lib->known_files(shelf.root))
			if (known.mtime == -1) again.push_back(path);
		EXPECT_EQ(again, (std::vector<std::string>{"Ann/First/01 One.flac"}));
		ASSERT_TRUE(shelf.lib->track(two, row));
		EXPECT_EQ(row.rating, 9);
	}
	// From the seventh to the eighth: everything as it was, and stations can be kept.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE stations; DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 7");
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(shelf.lib->listens(10).size(), 2u);
	EXPECT_TRUE(shelf.lib->stations().empty());
	StationRow radio;
	radio.name = "Some Radio";
	radio.url = "https://radio.example/live";
	EXPECT_NE(shelf.lib->add_station(radio), 0);
	EXPECT_EQ(shelf.lib->stations().size(), 1u);
	// From the eighth to the ninth: everything as it was, and listens can wait to be sent.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE outbox; DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 8");
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(shelf.lib->stations().size(), 1u);
	EXPECT_EQ(shelf.lib->waiting("listenbrainz"), 0);
	shelf.lib->post_later("listenbrainz", 1765000000, "{}");
	EXPECT_EQ(shelf.lib->waiting("listenbrainz"), 1);
	// From the ninth to the tenth: everything as it was, a note of what other players had, and
	// of what each file said of its rating (nothing yet: not read since).
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("DROP TABLE imported; ALTER TABLE tracks DROP COLUMN file_rating; DROP TABLE left_off; PRAGMA user_version = 9");
	}
	shelf.open();
	ASSERT_TRUE(shelf.lib->track(two, row));
	EXPECT_EQ(row.rating, 9);
	EXPECT_EQ(row.play_count, 1);
	EXPECT_EQ(shelf.lib->waiting("listenbrainz"), 1);
	{
		Db db(shelf.db);
		Statement s = db.prepare("SELECT COUNT(*) FROM imported");
		ASSERT_TRUE(s.step());
		EXPECT_EQ(s.integer(0), 0);
		Statement noted = db.prepare("SELECT COUNT(*) FROM tracks WHERE file_rating IS NOT NULL");
		ASSERT_TRUE(noted.step());
		EXPECT_EQ(noted.integer(0), 0);
	}
	// From the tenth to the eleventh: a file that may name its own parts (FLAC's cue sheet block,
	// chapters: cue.h) and is one track of nine minutes or more is read again at the next scan;
	// one that is a part already, or shorter, is not.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("UPDATE files SET mtime = 1; UPDATE tracks SET seconds = 3000 WHERE title IN ('One', 'Two');"
		        " UPDATE tracks SET part_to = 1500 WHERE title = 'Two'; DROP TABLE left_off; PRAGMA user_version = 10");
	}
	shelf.open();
	{
		std::vector<std::string> again;
		for (const auto& [path, known] : shelf.lib->known_files(shelf.root))
			if (known.mtime == -1) again.push_back(path);
		EXPECT_EQ(again, (std::vector<std::string>{"Ann/First/01 One.flac"}));
		ASSERT_TRUE(shelf.lib->track(two, row));
		EXPECT_EQ(row.rating, 9);
	}
	// And to the twelfth: where a long track was left can be noted.
	EXPECT_DOUBLE_EQ(shelf.lib->left_off(two), 0);
	shelf.lib->note_left(two, 600, 3000, false);
	EXPECT_DOUBLE_EQ(shelf.lib->left_off(two), 600);
	// And to the thirteenth: a search index written before finds letters inside a run of
	// Japanese (search_words).
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec(("UPDATE track_search SET title = '東京事変 one' WHERE rowid = " + std::to_string(two) + "; PRAGMA user_version = 12").c_str());
	}
	shelf.open();
	{
		const SearchResult found = shelf.lib->search("事変");
		ASSERT_EQ(found.tracks.size(), 1u);
		EXPECT_EQ(found.tracks[0].id, two);
		Db db(shelf.db);
		Statement s = db.prepare("SELECT title FROM track_search WHERE rowid = ?");
		s.bind(1, two);
		ASSERT_TRUE(s.step());
		EXPECT_EQ(s.text(0), "東 京 事 変 one");
	}
	// And to the fifteenth: a file whose track names writers joined by commas is read again at
	// the next scan (writers_apart); the others are not.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		db.exec(test_files::kWithoutVersion21);
		db.exec(("DROP TABLE notes; DROP TABLE editions; DROP TABLE folder_documents; DROP INDEX tracks_release_group; ALTER TABLE files DROP COLUMN signature; ALTER TABLE tracks DROP COLUMN measured_by; ALTER TABLE folder_images DROP COLUMN mtime; ALTER TABLE albums DROP COLUMN cover_mark;"
		         " UPDATE files SET mtime = 1; INSERT INTO people (key, name, sort) VALUES ('tolhurst smith', 'Laurence Tolhurst, Robert Smith', 'Laurence Tolhurst, Robert Smith');"
		         " INSERT INTO credits (track, person, role, position) VALUES (" + std::to_string(two) + ", last_insert_rowid(), 3, 0); PRAGMA user_version = 14").c_str());
	}
	shelf.open();
	{
		std::vector<std::string> again;
		for (const auto& [path, known] : shelf.lib->known_files(shelf.root))
			if (known.mtime == -1) again.push_back(path);
		ASSERT_TRUE(shelf.lib->track(two, row));
		EXPECT_EQ(row.rating, 9);
		EXPECT_EQ(again.size(), 1u);
		Db db(shelf.db);
		Statement s = db.prepare("SELECT f.path FROM files f JOIN tracks t ON t.file = f.id WHERE t.id = ?");
		s.bind(1, two);
		ASSERT_TRUE(s.step());
		EXPECT_EQ(again, (std::vector<std::string>{s.text(0)}));
	}
	// And to the sixteenth: the albums' pictures carry a mark of their files, 0 until the next scan
	// chooses them (refresh_covers), and the folders' pictures their times.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		db.exec(test_files::kWithoutVersion21);
		db.exec("DROP TABLE notes; DROP TABLE editions; DROP TABLE folder_documents; DROP INDEX tracks_release_group; ALTER TABLE files DROP COLUMN signature; ALTER TABLE tracks DROP COLUMN measured_by; ALTER TABLE folder_images DROP COLUMN mtime; ALTER TABLE albums DROP COLUMN cover_mark; PRAGMA user_version = 15");
	}
	shelf.open();
	{
		ASSERT_TRUE(shelf.lib->track(two, row));
		EXPECT_EQ(row.rating, 9);
		Db db(shelf.db);
		Statement s = db.prepare("SELECT COUNT(*), SUM(cover_mark) FROM albums");
		ASSERT_TRUE(s.step());
		EXPECT_GT(s.integer(0), 0);
		EXPECT_EQ(s.integer(1), 0);
		Statement images = db.prepare("SELECT COUNT(mtime) FROM folder_images");
		EXPECT_TRUE(images.step());
	}
	// A file from a newer version is refused, not misread.
	shelf.lib.reset();
	{
		Db db(shelf.db);
		without_version14(db);
		db.exec("PRAGMA user_version = 9999");
	}
	EXPECT_THROW(Library{shelf.db}, DbError);
}

// Stations of internet radio kept in the library: in the order they were kept, an address once,
// renamed, moved, taken away, and counted when listened to.
TEST(Stations, KeptInTheLibrary) {
	Shelf shelf("stations");
	Library& lib = *shelf.lib;
	StationRow one;
	one.name = "  Radio\tOne ";
	one.url = "https://one.example/live";
	one.genre = "Jazz";
	one.source = "radio-browser:abc";
	const int64_t a = lib.add_station(one);
	StationRow two;
	two.url = "http://two.example/stream";
	const int64_t b = lib.add_station(two);
	StationRow again = one;
	again.name = "Another Name";
	EXPECT_EQ(lib.add_station(again), a);            // kept already
	StationRow none;
	EXPECT_EQ(lib.add_station(none), 0);             // no address, nothing kept
	std::vector<StationRow> all = lib.stations();
	ASSERT_EQ(all.size(), 2u);
	EXPECT_EQ(all[0].name, "Radio One");
	EXPECT_EQ(all[0].genre, "Jazz");
	EXPECT_EQ(all[0].source, "radio-browser:abc");
	EXPECT_EQ(all[0].added, shelf.clock);
	EXPECT_EQ(all[1].name, "http://two.example/stream");   // no name: its address
	EXPECT_EQ(lib.find_station("http://two.example/stream"), b);
	EXPECT_EQ(lib.find_station("http://three.example/"), 0);

	lib.rename_station(b, "Two FM");
	lib.rename_station(b, "  ");                     // no name is no name
	lib.move_station(b, 0);
	all = lib.stations();
	ASSERT_EQ(all.size(), 2u);
	EXPECT_EQ(all[0].name, "Two FM");
	EXPECT_EQ(all[1].id, a);

	shelf.clock += 60;
	lib.station_heard("https://one.example/live");
	lib.station_heard("https://one.example/live");
	StationRow row;
	ASSERT_TRUE(lib.station(a, row));
	EXPECT_EQ(row.plays, 2);
	EXPECT_EQ(row.last_played, shelf.clock);

	lib.remove_station(b);
	all = lib.stations();
	ASSERT_EQ(all.size(), 1u);
	EXPECT_EQ(all[0].id, a);
	EXPECT_FALSE(lib.station(b, row));
}

// What of an addition is in a playlist already: the same track, or for music the library does
// not hold, the same file and part. Nothing is refused by the library: a track may be in twice.
TEST(Playlists, WhatIsInAPlaylistAlreadyIsSaid) {
	Shelf shelf("lists-already");
	Library& lib = *shelf.lib;
	const int64_t list = lib.add_playlist("Mix");
	lib.add_to_playlist(list, shelf.tracks({"One", "Three"}));
	PlaylistAddition outside;
	outside.ref.path = shelf.path("Elsewhere/song.flac");
	outside.title = "Song";
	lib.add_to_playlist(list, {outside});
	std::vector<PlaylistAddition> what = shelf.tracks({"One", "Two", "Three", "Four"});
	what.push_back(outside);
	PlaylistAddition other_part = outside;
	other_part.ref.from = 60;
	what.push_back(other_part);
	// One of the library's tracks named by its file alone is that track.
	PlaylistAddition by_file;
	by_file.ref.path = shelf.path("Bob/Second/02 Five.flac");
	what.push_back(by_file);
	EXPECT_EQ(lib.in_playlist_already(list, what), (std::vector<bool>{true, false, true, false, true, false, false}));
	lib.add_to_playlist(list, shelf.tracks({"Five"}));
	EXPECT_TRUE(lib.in_playlist_already(list, {by_file})[0]);
	EXPECT_EQ(lib.in_playlist_already(lib.add_playlist("Empty"), what), std::vector<bool>(what.size(), false));
}

// The listener's own words on a track and on an album: kept as typed, with the track row, an
// album's following its tracks when the album is renamed (another row), gone with the tracks.
TEST(Notes, OnATrackAndOnAnAlbum) {
	Shelf shelf("notes");
	Library& lib = *shelf.lib;
	const int64_t one = shelf.track("One"), two = shelf.track("Two");
	TrackRow row;
	ASSERT_TRUE(lib.track(one, row));
	const int64_t first = row.album_id;
	EXPECT_EQ(row.note, "");
	EXPECT_EQ(lib.album_note(first), "");

	lib.set_track_note(one, "The live take is better.\nSecond line, ünïcode.");
	EXPECT_EQ(lib.track_note(one), "The live take is better.\nSecond line, ünïcode.");
	ASSERT_TRUE(lib.track(one, row));
	EXPECT_EQ(row.note, "The live take is better.\nSecond line, ünïcode.");
	for (const TrackRow& t : lib.album_tracks(first)) EXPECT_EQ(t.note, t.id == one ? row.note : "") << t.title;
	lib.set_track_note(one, "Changed.");
	EXPECT_EQ(lib.track_note(one), "Changed.");
	EXPECT_EQ(lib.track_note(two), "");

	lib.set_album_note(first, "Bought at the fair, 1994.");
	EXPECT_EQ(lib.album_note(first), "Bought at the fair, 1994.");
	EXPECT_EQ(lib.track_note(two), "");                          // an album's note is no track's
	ASSERT_TRUE(lib.track(shelf.track("Four"), row));
	EXPECT_EQ(lib.album_note(row.album_id), "");

	// Renamed, the album is another row: its note goes with its tracks.
	lib.begin();
	for (int n = 1; n <= 3; ++n) {
		const std::string title = n == 1 ? "One" : n == 2 ? "Two" : "Three";
		lib.store(shelf.root, "Ann/First/0" + std::to_string(n) + " " + title + ".flac", song(title, "Ann", "First (Remastered)", n, 100 + 10 * (n - 1)));
	}
	lib.finish_changes();
	lib.commit();
	ASSERT_TRUE(lib.track(one, row));
	EXPECT_NE(row.album_id, first);
	EXPECT_EQ(lib.album_note(row.album_id), "Bought at the fair, 1994.");
	EXPECT_EQ(lib.track_note(one), "Changed.");

	// A track filed under another album since brings its old album's note there: the one most tracks carry is
	// that album's own, though it is the older.
	const int64_t stray = shelf.track("Three"), other = [&] {
		TrackRow four;
		EXPECT_TRUE(lib.track(shelf.track("Four"), four));
		return four.album_id;
	}();
	const size_t own = lib.album_tracks(other).size();
	lib.set_album_note(other, "The other's own.");
	lib.set_clock([] { return (int64_t)4000000000; });
	lib.set_album_note(row.album_id, "Newer.");
	TrackRow of_other;
	ASSERT_TRUE(lib.track(shelf.track("Four"), of_other));
	lib.begin();
	for (const auto& [path, known] : lib.known_files(shelf.root)) {
		if (path != "Ann/First/03 Three.flac") continue;
		const std::string to = "Bob/Second/09 Three.flac";
		lib.move_file(known.id, shelf.root, to);
		lib.store(shelf.root, to, song("Three", of_other.album_artist, of_other.album, 9, 120));
	}
	lib.finish_changes();
	lib.commit();
	TrackRow moved;
	ASSERT_TRUE(lib.track(stray, moved));
	ASSERT_EQ(moved.album_id, other);
	ASSERT_GT(own, 1u);
	EXPECT_EQ(lib.album_note(other), "The other's own.");
	EXPECT_EQ(lib.album_note(row.album_id), "Newer.");
	lib.set_clock([&] { return shelf.clock; });

	// Blank is none.
	lib.set_album_note(row.album_id, "  \n ");
	EXPECT_EQ(lib.album_note(row.album_id), "");
	lib.set_track_note(one, "");
	EXPECT_EQ(lib.track_note(one), "");
	lib.set_track_note(two, "Kept.");
	lib.set_track_note(999999, "No such track: nothing kept.");
	EXPECT_EQ(lib.track_note(999999), "");

	// A track the library forgets takes its notes with it.
	for (const auto& [path, known] : lib.known_files(shelf.root))
		if (path == "Ann/First/02 Two.flac") lib.mark_missing(known.id);
	lib.finish_changes();
	shelf.clock += 40 * 86400;
	lib.finish_changes();
	EXPECT_EQ(lib.track_note(two), "");
}

// Names that differ in signs are two names; one another playlist has is refused, and that is said.
TEST(Playlists, NamesThatDifferInSignsAreTwo) {
	Shelf shelf("lists-signs");
	Library& lib = *shelf.lib;
	const int64_t c = lib.add_playlist("C"), things = lib.add_playlist("Things"), signs = lib.add_playlist("!!!");
	EXPECT_FALSE(lib.rename_playlist(things, "c"));
	EXPECT_FALSE(lib.rename_playlist(things, "  "));
	EXPECT_TRUE(lib.rename_playlist(things, "C#"));
	EXPECT_EQ(lib.find_playlist("c#"), things);
	EXPECT_EQ(lib.find_playlist("c"), c);
	EXPECT_EQ(lib.find_playlist("C?"), c);                          // nobody's: the nearest
	EXPECT_EQ(lib.find_playlist("!!!"), signs);
	EXPECT_NE(lib.add_playlist("???"), signs);
	PlaylistRow row;
	ASSERT_TRUE(lib.playlist(lib.add_playlist("c"), row));
	EXPECT_EQ(row.name, "c 2");
	ASSERT_TRUE(lib.rename_playlist(c, "c"));                       // its own name, written otherwise
	// A rule means the one it names.
	PlaylistAddition one, two;
	one.track = shelf.track("One");
	two.track = shelf.track("Two");
	lib.add_to_playlist(c, {one});
	lib.add_to_playlist(things, {two});
	std::vector<TrackRow> found;
	ASSERT_TRUE(lib.find_by_rule("in \"C#\"", found));
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].title, "Two");
}
