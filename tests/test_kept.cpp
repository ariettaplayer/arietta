// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What a listener cannot make again (ratings, plays, notes, corrections, places in playlists) and what
// a scan does with it when files, sheets and disks come and go around it: with the real scanner and
// helper, on files written here.
#include <gtest/gtest.h>

#ifdef __linux__
#include <sys/inotify.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <numbers>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "library/db.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/loudness_job.h"
#include "library/query.h"
#include "library/scanner.h"
#include "library/watch.h"
#include "older_library.h"
#include "portable.h"
#include "tag_test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kDay = 86400;
using Lines = std::vector<std::string>;

// (Each song has a sound of its own, whatever else is written into its file.)
Bytes song(const std::string& title, const std::string& artist, const std::string& album, int track, const std::string& date = "1980") {
	return test_files::flac_tagged({{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album}, {"TRACKNUMBER", std::to_string(track)}, {"ALBUMARTIST", artist}, {"DATE", date}},
	                               test_files::sound_of(title + artist));
}

// Some seconds without tags, a sound of its own for each take.
Bytes recording(int take, int seconds = 3) {
	Bytes samples((size_t)(2 * 8000 * seconds), 0);
	std::mt19937 noise((unsigned)take);
	for (auto& b : samples) b = (uint8_t)noise();
	return test_files::wav(1, 8000, 16, samples);
}

// Digital silence with the texts recording programs write at a file's end: its bytes say nothing,
// so its signature is never strong (file_signature.h) and its names tell it from another.
Bytes silence(const std::string& title, const std::string& artist, const std::string& album) {
	Bytes f = test_files::wav(1, 8000, 16, Bytes(2 * 8000 * 20, 0)), list;
	test_files::put_text(list, "INFO");
	for (const auto& [id, value] : test_files::Fields{{"INAM", title}, {"IART", artist}, {"IPRD", album}}) {
		test_files::put_text(list, id.c_str());
		test_files::put_le(list, value.size() + 1, 4);
		list.insert(list.end(), value.begin(), value.end());
		list.push_back(0);
		if ((value.size() + 1) & 1) list.push_back(0);
	}
	test_files::put_text(f, "LIST");
	test_files::put_le(f, list.size(), 4);
	f.insert(f.end(), list.begin(), list.end());
	const uint32_t riff = (uint32_t)f.size() - 8;
	for (int i = 0; i < 4; ++i) f[4 + (size_t)i] = (uint8_t)(riff >> (8 * i));
	return f;
}

// A folder of the test's own with a library beside it, whose clock the test sets.
struct Tree {
	fs::path root;
	std::string file;
	int64_t clock = 1'800'000'000;
	Library lib;
	int tick = 0;
	explicit Tree(const std::string& name) : root(test_files::temp_dir() / name), file((fresh(root) / "library.db").generic_string()), lib(file) {
		lib.set_clock([this] { return clock; });
	}
	static const fs::path& fresh(const fs::path& path) {
		fs::remove_all(path);
		fs::create_directories(path);
		return path;
	}
	void add(const std::string& folder) {
		fs::create_directories(root / folder);
		lib.add_root((root / folder).generic_string());
	}
	void put(const std::string& inside, const Bytes& data) {
		const fs::path path = root / inside;
		fs::create_directories(path.parent_path());
		std::FILE* f = std::fopen(path.generic_string().c_str(), "wb");
		ASSERT_NE(f, nullptr);
		std::fwrite(data.data(), 1, data.size(), f);
		std::fclose(f);
		static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 30);
		fs::last_write_time(path, base + std::chrono::seconds(10 * ++tick));
	}
	void put(const std::string& inside, const std::string& text) { put(inside, Bytes(text.begin(), text.end())); }
	// As cp -p, a move to another disk and the file managers do it: the time is kept.
	void copy(const std::string& from, const std::string& to) {
		fs::create_directories((root / to).parent_path());
		fs::copy(root / from, root / to, fs::copy_options::recursive);
		if (fs::is_regular_file(root / from)) return fs::last_write_time(root / to, fs::last_write_time(root / from));
		for (const auto& e : fs::recursive_directory_iterator(root / from))
			if (e.is_regular_file()) fs::last_write_time(root / to / fs::relative(e.path(), root / from), e.last_write_time());
	}
	void move(const std::string& from, const std::string& to) {
		fs::create_directories((root / to).parent_path());
		fs::rename(root / from, root / to);
	}
	static ScanOptions options() {
		ScanOptions o;
		o.helper = ARIETTA_PROBE_PATH;
		o.workers = 2;
		return o;
	}
	ScanResult scan(const ScanOptions& o = options()) { return arietta::scan(lib, o); }
	std::vector<TrackRow> of(const std::string& artist) {
		std::vector<TrackRow> out;
		for (TrackRow& t : lib.tracks_of_albums())
			if (t.artist == artist) out.push_back(std::move(t));
		return out;
	}
	// The tracks of one file that are there now.
	std::vector<TrackRow> in_file(const std::string& name) {
		std::vector<TrackRow> out;
		QueryError error;
		EXPECT_TRUE(lib.find_by_rule("", out, &error)) << error.what;
		std::erase_if(out, [&](const TrackRow& t) { return !t.path.ends_with("/" + name); });
		return out;
	}
	// Everything a listener can say about a track or do with it, for each of these.
	int64_t use(const std::vector<TrackRow>& tracks) {
		const int64_t list = lib.add_playlist("Mine");
		std::vector<PlaylistAddition> all;
		int rating = 6;
		for (const TrackRow& t : tracks) {
			lib.set_rating(t.id, rating++);
			lib.count_play(t.id);
			lib.count_play(t.id);
			lib.set_track_note(t.id, "words about " + t.title);
			EXPECT_TRUE(lib.correct(t.id, "composer", "Composer of " + t.title));
			PlaylistAddition a;
			a.track = t.id;
			all.push_back(a);
		}
		lib.add_to_playlist(list, all);
		scan();                                     // (a scan brings corrections to bear)
		return list;
	}
	// What is known of each of these, a line each.
	Lines known(const std::vector<TrackRow>& tracks) {
		Lines out;
		for (const TrackRow& t : tracks) {
			std::string line = t.title + ": rating " + std::to_string(t.rating) + ", plays " + std::to_string(t.play_count) + ", note \"" + lib.track_note(t.id) + "\"";
			for (const auto& [field, value] : lib.corrections(t.id)) line += ", " + field + "=" + value;
			out.push_back(line);
		}
		return out;
	}
	int in_library(int64_t list) {
		int linked = 0;
		for (const PlaylistEntry& e : lib.playlist_entries(list)) linked += e.in_library && e.there;
		return linked;
	}
};

// --- An album in one file, and its sheet -------------------------------------------------------------

const char* const kSheet = "PERFORMER \"X\"\nTITLE \"Album\"\nFILE \"Album.wav\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\n"
                           "TRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:03:00\nTRACK 03 AUDIO\nTITLE \"Three\"\nINDEX 01 00:06:00\n";

struct SheetAlbum : Tree {
	explicit SheetAlbum(const std::string& name, bool with_sheet = true) : Tree(name) {
		put("music/Album/Album.wav", recording(5, 9));
		if (with_sheet) put("music/Album/Album.cue", kSheet);
		// (Something else: a library folder with no music at all is taken for a disk not mounted.)
		put("music/Other/other.wav", recording(6));
		add("music");
		scan();
	}
	std::vector<TrackRow> tracks() { return in_file("Album.wav"); }
	Lines known() { return Tree::known(tracks()); }
};

}  // namespace

// The file is one track while its sheet is away, and its tracks were deleted with all that was
// known of them: the very same sheet put back brought them back unrated and unplayed.
TEST(Kept, TheTracksOfAFileWhoseSheetIsAwayForAScan) {
	SheetAlbum a("sheet-away");
	const int64_t list = a.use(a.tracks());
	const Lines before = a.known();
	ASSERT_EQ(before.size(), 3u);
	const AlbumRow album = a.lib.albums().at(0);
	a.move("music/Album/Album.cue", "away/Album.cue");
	a.scan();
	ASSERT_EQ(a.tracks().size(), 1u);                      // the whole file, and nothing else of it anywhere
	EXPECT_EQ(a.lib.search("Two").tracks.size(), 0u);
	EXPECT_EQ(a.lib.summary().tracks, 2);
	EXPECT_EQ(a.lib.ratings_unread(), 0);
	a.scan();
	EXPECT_EQ(a.tracks().size(), 1u);
	a.move("away/Album.cue", "music/Album/Album.cue");
	a.scan();
	EXPECT_EQ(a.known(), before);
	EXPECT_EQ(a.in_library(list), 3);
	EXPECT_EQ(a.lib.albums().at(0).tracks, album.tracks);
}

// The sheet goes first (Album.cue comes before Album.wav) and a scan falls between the two.
TEST(Kept, AnAlbumInOneFileMovedWithAScanBetweenSheetAndFile) {
	SheetAlbum a("sheet-first");
	a.use(a.tracks());
	const Lines before = a.known();
	a.move("music/Album/Album.cue", "music/New/Album.cue");
	a.scan();
	a.move("music/Album/Album.wav", "music/New/Album.wav");
	a.scan();
	EXPECT_EQ(a.known(), before);
	EXPECT_EQ(a.tracks().size(), 3u);
}

// The other way round: a file that is one track, and a sheet that comes and goes again.
TEST(Kept, TheTrackOfAFileThatASheetCutsUpForATime) {
	SheetAlbum a("sheet-comes", false);
	a.use(a.tracks());
	const Lines before = a.known();
	ASSERT_EQ(before.size(), 1u);
	a.put("music/Album/Album.cue", kSheet);
	a.scan();
	EXPECT_EQ(a.tracks().size(), 3u);
	fs::remove(a.root / "music/Album/Album.cue");
	a.scan();
	EXPECT_EQ(a.known(), before);
}

// While its tracks wait for their sheet, the file is the one track it is now, whatever else asks:
// away and back, moved, written into, listed among the files that are gone.
TEST(Kept, AFileIsTheTracksItHoldsNowWhateverWaitsBesideThem) {
	SheetAlbum a("sheet-hidden");
	a.use(a.tracks());
	fs::remove(a.root / "music/Album/Album.cue");
	a.scan();
	ASSERT_EQ(a.tracks().size(), 1u);
	const int64_t whole = a.tracks()[0].id;
	a.move("music/Album/Album.wav", "away/Album.wav");
	a.scan();
	ASSERT_EQ(a.lib.gone_files().size(), 1u);
	EXPECT_EQ(a.lib.gone_files()[0].tracks, 1);
	a.move("away/Album.wav", "music/Album/Album.wav");
	a.scan();
	ASSERT_EQ(a.tracks().size(), 1u);
	a.move("music/Album/Album.wav", "music/Elsewhere/Album.wav");
	EXPECT_EQ(a.scan().moved, 1u);
	ASSERT_EQ(a.tracks().size(), 1u);
	EXPECT_EQ(a.tracks()[0].id, whole);
	a.lib.set_rating(whole, 5);
	const std::vector<Library::NamesWork> work = a.lib.ratings_work();
	ASSERT_EQ(work.size(), 1u);
	EXPECT_EQ(work[0].why_not, "");
	EXPECT_TRUE(a.lib.albums().empty());
}

// What nobody rated, played or wrote about goes with its sheet, as it did.
TEST(Kept, TracksWithNothingOfTheListenersGoWithTheirSheet) {
	SheetAlbum a("sheet-nothing");
	const int64_t second = a.tracks().at(1).id;
	fs::remove(a.root / "music/Album/Album.cue");
	a.scan();
	TrackRow row;
	EXPECT_FALSE(a.lib.track(second, row));
}

// Nobody asking for a scan: the folder watch, which scans once things have been quiet for a moment.
TEST(Kept, TheFolderWatchScansWhileTheSheetIsAway) {
	if (!FolderWatch::available()) GTEST_SKIP();
	SheetAlbum a("sheet-watched");
	a.use(a.tracks());
	const Lines before = a.known();
	std::atomic<int> said{0};
	FolderWatch::Options quick;
	quick.quiet = std::chrono::milliseconds(100);
	FolderWatch watch([&] { ++said; }, quick);
	watch.set_roots({(a.root / "music").generic_string()});
	watch.wait_until_watching();
	const auto scan_when_told = [&] {
		for (int i = 0; i < 500 && said == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
		EXPECT_GT(said.exchange(0), 0);
		a.scan();
	};
	fs::create_directories(a.root / "away");
	a.move("music/Album/Album.cue", "away/Album.cue");
	scan_when_told();
	EXPECT_EQ(a.tracks().size(), 1u);
	a.move("away/Album.cue", "music/Album/Album.cue");
	scan_when_told();
	EXPECT_EQ(a.known(), before);
}

// --- Moved by a copy and a delete --------------------------------------------------------------------

namespace {

// Four tracks in one library folder (a disk), each rated, played, with a note, a correction and a
// place in a playlist, go to another: copied, then the originals deleted.
struct TwoDisks : Tree {
	explicit TwoDisks(const std::string& name) : Tree(name) {
		put("ssd/Rest/01.flac", song("Rest", "Rest", "Rest", 1));
		put("hdd/Other/01.flac", song("Other", "Other", "Other", 1));
		add("ssd");
		add("hdd");
	}
	std::vector<TrackRow> album() {
		std::vector<TrackRow> out;
		QueryError error;
		EXPECT_TRUE(lib.find_by_rule("", out, &error)) << error.what;
		std::erase_if(out, [&](const TrackRow& t) { return t.path.find("/Band - Album/") == std::string::npos; });
		return out;
	}
	static bool all_on(const std::vector<TrackRow>& tracks, const std::string& disk) {
		return std::all_of(tracks.begin(), tracks.end(), [&](const TrackRow& t) { return t.path.find("/" + disk + "/") != std::string::npos; });
	}
	ScanResult copied_scanned_deleted() {
		copy("ssd/Band - Album", "hdd/Band - Album");
		scan();                                     // the watch, 2 s after the copy, or 20 s into a longer one
		EXPECT_EQ(album().size(), 8u);
		fs::remove_all(root / "ssd/Band - Album");
		return scan();
	}
};

Bytes track_of_kind(const std::string& kind, int t) {
	const std::string title = "Song " + std::to_string(t);
	if (kind == "tagged") return song(title, "Band", "Album", t);
	if (kind == "silent") return silence(title, "Band", "Album");
	return recording(t);
}

// A tagged one with something written into it that says nothing else of its music.
Bytes with_gain(int t) {
	return test_files::flac_tagged({{"TITLE", "Song " + std::to_string(t)}, {"ARTIST", "Band"}, {"ALBUM", "Album"}, {"TRACKNUMBER", std::to_string(t)}, {"ALBUMARTIST", "Band"}, {"DATE", "1980"},
	                                {"REPLAYGAIN_TRACK_GAIN", "-6.50 dB"}},
	                               test_files::sound_of("Song " + std::to_string(t) + "Band"));
}

}  // namespace

// The copies had become tracks of their own at the scan in between, and what was known of the
// album went with the originals: out of sight at once, and for good after thirty days.
TEST(Kept, AnAlbumMovedToAnotherDiskWithAScanBetweenCopyAndDelete) {
	for (const std::string kind : {"tagged", "untagged", "silent"}) {
		SCOPED_TRACE(kind);
		TwoDisks tree("disks-" + kind);
		for (int t = 1; t <= 4; ++t) tree.put("ssd/Band - Album/0" + std::to_string(t) + (kind == "tagged" ? " Song.flac" : " Song.wav"), track_of_kind(kind, t));
		tree.scan();
		const int64_t list = tree.use(tree.album());
		const std::vector<TrackRow> old = tree.album();
		const Lines before = tree.known(old);
		ASSERT_EQ(before.size(), 4u);
		const int64_t added = tree.clock;
		tree.clock += kDay;
		const ScanResult r = tree.copied_scanned_deleted();
		EXPECT_EQ(r.moved, 4u);
		EXPECT_EQ(r.missing, 0u);
		EXPECT_EQ(tree.known(tree.album()), before);
		EXPECT_TRUE(TwoDisks::all_on(tree.album(), "hdd"));
		EXPECT_EQ(tree.in_library(list), 4);
		for (const AlbumRow& a : tree.lib.albums()) EXPECT_EQ(a.added, added) << a.title;       // (moved is not newly arrived)
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.added, added) << t.title;
		tree.clock += 31 * kDay;
		EXPECT_EQ(tree.scan().unchanged, 6u);
		EXPECT_EQ(tree.known(tree.album()), before);
		EXPECT_EQ(tree.in_library(list), 4);
	}
}

// What was heard of the copy before the original went is added to what was known of that.
TEST(Kept, WhatWasDoneWithTheCopyIsAddedToWhatIsKnownOfTheOriginal) {
	TwoDisks tree("disks-both");
	for (int t = 1; t <= 4; ++t) tree.put("ssd/Band - Album/0" + std::to_string(t) + " Song.flac", track_of_kind("tagged", t));
	tree.scan();
	std::vector<TrackRow> old = tree.album();
	tree.lib.set_rating(old[0].id, 9);
	for (const TrackRow& t : old) tree.lib.count_play(t.id);
	tree.lib.count_skip(old[1].id);
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	tree.scan();
	std::vector<TrackRow> copies = tree.album();
	std::erase_if(copies, [](const TrackRow& t) { return t.path.find("/hdd/") == std::string::npos; });
	ASSERT_EQ(copies.size(), 4u);
	tree.clock += 1000;
	tree.lib.count_play(copies[0].id);
	tree.lib.count_skip(copies[1].id);
	tree.lib.set_rating(copies[1].id, 4);
	tree.lib.set_track_note(copies[2].id, "said of the copy");
	EXPECT_TRUE(tree.lib.correct(copies[3].id, "title", "Fourth Song"));
	const int64_t list = tree.lib.add_playlist("Of copies");
	PlaylistAddition a;
	a.track = copies[2].id;
	tree.lib.add_to_playlist(list, {a});
	Library::Listen heard;
	heard.track = copies[0].id;
	heard.at = tree.clock;
	heard.seconds = 200;
	heard.counted = true;
	tree.lib.add_listen(heard);
	fs::remove_all(tree.root / "ssd/Band - Album");
	tree.scan();
	const std::vector<TrackRow> now = tree.album();
	ASSERT_EQ(now.size(), 4u);
	for (int i = 0; i < 4; ++i) ASSERT_EQ(now[(size_t)i].path, copies[(size_t)i].path);
	EXPECT_EQ(now[0].rating, 9);
	EXPECT_EQ(now[0].play_count, 2);
	EXPECT_EQ(now[0].last_played, tree.clock);
	EXPECT_EQ(now[1].rating, 4);
	EXPECT_EQ(now[1].play_count, 1);
	EXPECT_EQ(now[1].skip_count, 2);
	EXPECT_EQ(tree.lib.track_note(now[2].id), "said of the copy");
	EXPECT_EQ(now[3].title, "Fourth Song");
	EXPECT_EQ(tree.in_library(list), 1);
	const auto listens = tree.lib.listens(10);
	ASSERT_EQ(listens.size(), 1u);
	EXPECT_EQ(listens[0].track, now[0].id);
}

// Both were given a rating, and not the same: neither is thrown away for the other.
TEST(Kept, ACopyTheListenerSaidSomethingElseOfIsATrackOfItsOwn) {
	TwoDisks tree("disks-differ");
	tree.put("ssd/Band - Album/01 Song.flac", track_of_kind("tagged", 1));
	tree.scan();
	const int64_t old = tree.album().at(0).id;
	tree.lib.set_rating(old, 9);
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	tree.scan();
	for (const TrackRow& t : tree.album())
		if (t.id != old) tree.lib.set_rating(t.id, 3);
	fs::remove_all(tree.root / "ssd/Band - Album");
	EXPECT_EQ(tree.scan().missing, 1u);
	ASSERT_EQ(tree.album().size(), 1u);
	EXPECT_EQ(tree.album()[0].rating, 3);
	tree.copy("hdd/Band - Album", "ssd/Band - Album");
	tree.scan();
	std::multiset<int> ratings;
	for (const TrackRow& t : tree.album()) ratings.insert(t.rating);
	EXPECT_EQ(ratings, (std::multiset<int>{3, 9}));
}

// A copy that stays beside its original is a second track, and so are two recordings that share
// their names and not their sound.
TEST(Kept, ACopyBesideItsOriginalStaysATrackOfItsOwn) {
	TwoDisks tree("disks-copy");
	tree.put("ssd/Band - Album/01 Song.flac", track_of_kind("tagged", 1));
	tree.scan();
	tree.lib.set_rating(tree.album().at(0).id, 9);
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	for (int i = 0; i < 2; ++i) {
		tree.scan();
		std::multiset<int> ratings;
		for (const TrackRow& t : tree.album()) ratings.insert(t.rating);
		EXPECT_EQ(ratings, (std::multiset<int>{0, 9}));
	}
	// Of two copies that stay neither is the one that went.
	tree.copy("ssd/Band - Album", "hdd/Again/Band - Album");
	tree.scan();
	fs::remove_all(tree.root / "ssd/Band - Album");
	EXPECT_EQ(tree.scan().missing, 1u);
	for (const TrackRow& t : tree.album()) EXPECT_EQ(t.rating, 0);
}

// Two copies that came in one scan were two tracks from the beginning (a second copy on a disk mounted
// in the library folder, say): when one goes it is gone, and it is itself when it is back.
TEST(Kept, TwoCopiesThatCameTogetherAreTwoTracks) {
	for (const bool older : {false, true}) {
		SCOPED_TRACE(older ? "a library of version 20" : "a library of now");
		TwoDisks tree(older ? "disks-together-older" : "disks-together");
		for (int t = 1; t <= 24; ++t) tree.put("ssd/Band - Album/" + std::to_string(t) + " Song.flac", track_of_kind("tagged", t));
		tree.copy("ssd/Band - Album", "hdd/Band - Album");
		tree.scan();
		// (Then the files' times tell: those of one long scan can be hours apart.)
		if (older) Db(tree.file).exec("UPDATE files SET came = 0, added = added + 700 * id");
		std::set<int64_t> rated;
		for (const TrackRow& t : tree.album())
			if (t.path.find("/ssd/") != std::string::npos) {
				tree.lib.set_rating(t.id, 9);
				rated.insert(t.id);
			}
		ASSERT_EQ(rated.size(), 24u);
		tree.clock += kDay;
		tree.move("ssd/Band - Album", "away");
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.missing, 24u);
		EXPECT_EQ(r.moved, 0u);
		ASSERT_EQ(tree.album().size(), 24u);
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.rating, 0) << t.path;
		tree.move("away", "ssd/Band - Album");
		tree.scan();
		ASSERT_EQ(tree.album().size(), 48u);
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.rating, rated.count(t.id) ? 9 : 0) << t.path;
	}
}

TEST(Kept, AnotherRecordingThatWasThereIsNotTheOneThatWent) {
	TwoDisks tree("disks-other");
	tree.put("ssd/Band - Album/01 Song.wav", recording(1));
	tree.scan();
	tree.lib.set_rating(tree.album().at(0).id, 9);
	tree.put("hdd/Band - Album/01 Song.wav", recording(2));
	fs::last_write_time(tree.root / "hdd/Band - Album/01 Song.wav", fs::last_write_time(tree.root / "ssd/Band - Album/01 Song.wav"));
	tree.scan();
	fs::remove_all(tree.root / "ssd/Band - Album");
	EXPECT_EQ(tree.scan().missing, 1u);
	ASSERT_EQ(tree.album().size(), 1u);
	EXPECT_EQ(tree.album()[0].rating, 0);
}

// A library from before: the original's signature is of the first kind, the copy's of today's; and
// the original went at an earlier scan, by an Arietta that did not look among the files there were.
TEST(Kept, AnOriginalThatWentBeforeIsStillFoundInItsCopy) {
	TwoDisks tree("disks-older");
	tree.put("ssd/Band - Album/01 Song.wav", recording(1));
	tree.scan();
	tree.lib.set_rating(tree.album().at(0).id, 9);
	Db(tree.file).prepare("UPDATE files SET signature = ? WHERE path LIKE 'Band%'").bind(1, file_signature((tree.root / "ssd/Band - Album/01 Song.wav").generic_string(), 1)).run();
	tree.clock += 2 * kDay;
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	tree.scan();
	Db(tree.file).exec("UPDATE files SET came = 0");
	fs::remove_all(tree.root / "ssd/Band - Album");
	for (const auto& [path, file] : tree.lib.known_files(tree.lib.roots().at(1).id))
		if (path.starts_with("Band")) tree.lib.mark_missing(file.id);
	tree.lib.finish_changes();
	EXPECT_EQ(tree.scan().moved, 1u);
	ASSERT_EQ(tree.album().size(), 1u);
	EXPECT_EQ(tree.album()[0].rating, 9);
	EXPECT_TRUE(TwoDisks::all_on(tree.album(), "hdd"));
}

// The names of an untagged file come from where it lies now, and an album in one file has all its
// tracks' ratings again, with its sheet.
TEST(Kept, WhatCameByACopyIsCalledByWhereItLies) {
	TwoDisks tree("disks-names");
	tree.put("ssd/Nina Example - Wrong (1971)/01 - Moonlight.wav", recording(1));
	tree.put("ssd/One File/Album.wav", recording(5, 9));
	tree.put("ssd/One File/Album.cue", kSheet);
	tree.scan();
	const Lines before = [&] {
		tree.use(tree.in_file("Album.wav"));
		return tree.known(tree.in_file("Album.wav"));
	}();
	ASSERT_EQ(before.size(), 3u);
	tree.lib.set_rating(tree.in_file("01 - Moonlight.wav").at(0).id, 8);
	tree.copy("ssd/Nina Example - Wrong (1971)", "hdd/Nina Example - Right (1972)");
	tree.copy("ssd/One File", "hdd/One File");
	tree.scan();
	fs::remove_all(tree.root / "ssd/Nina Example - Wrong (1971)");
	fs::remove_all(tree.root / "ssd/One File");
	EXPECT_EQ(tree.scan().moved, 2u);
	EXPECT_EQ(tree.known(tree.in_file("Album.wav")), before);
	const std::vector<TrackRow> now = tree.in_file("01 - Moonlight.wav");
	ASSERT_EQ(now.size(), 1u);
	EXPECT_EQ(now[0].rating, 8);
	EXPECT_EQ(now[0].album, "Right");
	EXPECT_EQ(tree.scan().unchanged, 4u);
}

// A tagger, ReplayGain or a picture put into the copies before the originals are deleted: other bytes
// and another size, and what they say of their music is the same. With a scan in between it was lost.
TEST(Kept, CopiesWrittenIntoBeforeTheOriginalsAreDeleted) {
	for (const int scans : {0, 1, 2}) {
		SCOPED_TRACE(scans == 0 ? "no scan between" : scans == 1 ? "a scan after the copy" : "scans after the copy and the writing");
		TwoDisks tree("disks-written-" + std::to_string(scans));
		for (int t = 1; t <= 4; ++t) tree.put("ssd/Band - Album/0" + std::to_string(t) + " Song.flac", track_of_kind("tagged", t));
		tree.scan();
		const int64_t list = tree.use(tree.album());
		const Lines before = tree.known(tree.album());
		tree.clock += kDay;
		tree.copy("ssd/Band - Album", "hdd/Band - Album");
		if (scans > 0) tree.scan();
		for (int t = 1; t <= 4; ++t) tree.put("hdd/Band - Album/0" + std::to_string(t) + " Song.flac", with_gain(t));
		if (scans > 1) tree.scan();
		fs::remove_all(tree.root / "ssd/Band - Album");
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 4u);
		EXPECT_EQ(r.missing + r.added, 0u);
		EXPECT_EQ(tree.known(tree.album()), before);
		EXPECT_TRUE(TwoDisks::all_on(tree.album(), "hdd"));
		EXPECT_EQ(tree.in_library(list), 4);
		EXPECT_EQ(tree.scan().unchanged, 6u);
	}
}

// By what a file says of its music, one of several is the one that went only where nothing else could be:
// the same album is there in another kind of file, or the tags say too little to tell two songs apart.
TEST(Kept, WhatAFileSaysOfItsMusicFindsItOnlyWhereNothingElseCouldBeIt) {
	const auto tagged = [](const std::string& extra) {
		return test_files::flac_tagged({{"TITLE", "Song"}, {"ARTIST", "Band"}, {"ALBUM", "Album"}, {"TRACKNUMBER", "1"}, {"COMMENT", extra}}, test_files::sound_of(extra));
	};
	// Under its own name; the other file of the same song is no candidate, being called otherwise.
	{
		TwoDisks tree("disks-says-name");
		tree.put("ssd/Band - Album/01 Song.flac", tagged("a"));
		tree.put("hdd/Other kind/Band - Album/Song.flac", tagged("another encoding"));
		tree.scan();
		const std::vector<TrackRow> both = tree.album();
		for (const TrackRow& t : both)
			if (TwoDisks::all_on({t}, "ssd")) tree.lib.set_rating(t.id, 9);
		tree.put("hdd/Band - Album/01 Song.flac", tagged("written into"));
		tree.scan();
		fs::remove_all(tree.root / "ssd/Band - Album");
		EXPECT_EQ(tree.scan().moved, 1u);
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.rating, t.path.ends_with("/hdd/Band - Album/01 Song.flac") ? 9 : 0) << t.path;
	}
	// Two of that name that came later: neither.
	{
		TwoDisks tree("disks-says-two");
		tree.put("ssd/Band - Album/01 Song.flac", tagged("a"));
		tree.scan();
		tree.lib.set_rating(tree.album().at(0).id, 9);
		tree.put("hdd/One/Band - Album/01 Song.flac", tagged("bb"));
		tree.put("hdd/Two/Band - Album/01 Song.flac", tagged("ccc"));
		tree.scan();
		fs::remove_all(tree.root / "ssd/Band - Album");
		EXPECT_EQ(tree.scan().missing, 1u);
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.rating, 0) << t.path;
	}
	// "Track 01" of a disc nobody named, and another such disc.
	{
		TwoDisks tree("disks-says-little");
		tree.put("ssd/First/01.flac", test_files::flac_tagged({{"TITLE", "Track 01"}, {"COMMENT", "one"}}, test_files::sound_of("one")));
		tree.scan();
		for (const TrackRow& t : tree.in_file("01.flac")) tree.lib.set_rating(t.id, t.path.find("/First/") != std::string::npos ? 9 : 0);
		tree.put("hdd/Second/01.flac", test_files::flac_tagged({{"TITLE", "Track 01"}, {"COMMENT", "another disc"}}, test_files::sound_of("another disc")));
		tree.scan();
		fs::remove_all(tree.root / "ssd/First");
		EXPECT_EQ(tree.scan().missing, 1u);
		for (const TrackRow& t : tree.in_file("01.flac")) EXPECT_EQ(t.rating, 0) << t.path;
	}
}

// Copied, scanned; then the original is deleted and the copy renamed before the next scan (Arietta was
// closed meanwhile): two files are gone and one is new, all of the same bytes. Neither was taken.
TEST(Kept, ACopyRenamedAndItsOriginalDeletedBeforeTheNextScan) {
	for (const std::string kind : {"tagged", "untagged", "silent", "tagged, and written into"}) {
		SCOPED_TRACE(kind);
		TwoDisks tree("disks-renamed-" + kind.substr(0, 8) + std::to_string(kind.size()));
		const std::string ending = kind.starts_with("tagged") ? " Song.flac" : " Song.wav";
		for (int t = 1; t <= 4; ++t) tree.put("ssd/Band - Album/0" + std::to_string(t) + ending, track_of_kind(kind.starts_with("tagged") ? "tagged" : kind, t));
		tree.scan();
		const int64_t list = tree.use(tree.album());
		const Lines before = tree.known(tree.album());
		tree.clock += kDay;
		tree.copy("ssd/Band - Album", "hdd/Band - Album");
		tree.scan();
		// (What was done with the copy goes along.)
		for (const TrackRow& t : tree.album())
			if (TwoDisks::all_on({t}, "hdd") && t.path.find("/01") != std::string::npos) tree.lib.count_skip(t.id);
		fs::remove_all(tree.root / "ssd/Band - Album");
		tree.move("hdd/Band - Album", "hdd/Rock/Band - Album");
		if (kind.size() > 8)
			for (int t = 1; t <= 4; ++t) tree.put("hdd/Rock/Band - Album/0" + std::to_string(t) + ending, with_gain(t));
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 4u);
		EXPECT_EQ(r.added + r.missing, 0u);
		tree.scan();
		EXPECT_EQ(tree.known(tree.album()), before);
		EXPECT_EQ(tree.album().at(0).skip_count, 1);
		EXPECT_EQ(tree.in_library(list), 4);
		EXPECT_TRUE(tree.lib.gone_files().empty());
		tree.clock += 31 * kDay;
		tree.scan();
		EXPECT_EQ(tree.known(tree.album()), before);
	}
}

// The same where the listener said different things of the two: the copy, which they went on with, keeps its
// own word, and what is known of the original waits its thirty days.
TEST(Kept, ACopyTheListenerSaidSomethingElseOfKeepsItsOwnWordWhenItIsRenamed) {
	TwoDisks tree("disks-renamed-differ");
	tree.put("ssd/Band - Album/01 Song.flac", track_of_kind("tagged", 1));
	tree.scan();
	const int64_t old = tree.album().at(0).id;
	tree.lib.set_rating(old, 9);
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	tree.scan();
	for (const TrackRow& t : tree.album())
		if (t.id != old) tree.lib.set_rating(t.id, 3);
	fs::remove_all(tree.root / "ssd/Band - Album");
	tree.move("hdd/Band - Album", "hdd/Rock/Band - Album");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.missing, 1u);
	ASSERT_EQ(tree.album().size(), 1u);
	EXPECT_EQ(tree.album()[0].rating, 3);
	TrackRow row;
	ASSERT_TRUE(tree.lib.track(old, row));
	EXPECT_EQ(row.rating, 9);
}

// A duplicate was deleted once, and its folder left behind (its file stays known then). Whenever the one
// that is left moves, it is that one: the deleted one's row had the same bytes, and neither was taken.
TEST(Kept, ADuplicateThatWentLongAgoIsNotTheOneThatMovesNow) {
	for (const bool folder_stays : {false, true})
		for (const bool written : {false, true}) {
			SCOPED_TRACE(std::string(folder_stays ? "its folder stays" : "with its folder") + (written ? ", written into as it moved" : ""));
			TwoDisks tree(std::string("dup") + (folder_stays ? "-stays" : "-goes") + (written ? "-written" : ""));
			tree.put("ssd/Band - Album/01 Song.flac", track_of_kind("tagged", 1));
			tree.copy("ssd/Band - Album", "hdd/Band - Album");
			tree.scan();
			for (const TrackRow& t : tree.album())
				if (TwoDisks::all_on({t}, "ssd")) tree.lib.set_rating(t.id, 9);
			if (folder_stays) fs::remove(tree.root / "hdd/Band - Album/01 Song.flac");
			else fs::remove_all(tree.root / "hdd/Band - Album");
			tree.scan();
			tree.clock += (folder_stays ? 60 : 5) * kDay;
			tree.scan();
			tree.move("ssd/Band - Album", "ssd/Rock/Band - Album");
			if (written) tree.put("ssd/Rock/Band - Album/01 Song.flac", with_gain(1));
			const ScanResult r = tree.scan();
			EXPECT_EQ(r.moved, 1u);
			EXPECT_EQ(r.added, 0u);
			ASSERT_EQ(tree.album().size(), 1u);
			EXPECT_EQ(tree.album()[0].rating, 9);
		}
}

// A new copy is taken for a duplicate that was deleted long ago (or comes back to its place), and is the copy of
// the one that is there all the same: when that goes, what is known of it goes to the copy.
TEST(Kept, ACopyThatTookThePlaceOfADuplicateDeletedBefore) {
	for (const bool same_place : {false, true}) {
		SCOPED_TRACE(same_place ? "where that one was" : "elsewhere");
		TwoDisks tree(same_place ? "dup-replaced-there" : "dup-replaced");
		tree.put("ssd/Band - Album/01 Song.flac", track_of_kind("tagged", 1));
		tree.copy("ssd/Band - Album", "hdd/Band - Album");
		tree.scan();
		for (const TrackRow& t : tree.album())
			if (TwoDisks::all_on({t}, "ssd")) tree.lib.set_rating(t.id, 9);
		fs::remove_all(tree.root / "hdd/Band - Album");
		tree.scan();
		tree.copy("ssd/Band - Album", same_place ? "hdd/Band - Album" : "hdd/Rock/Band - Album");
		tree.scan();
		ASSERT_EQ(tree.album().size(), 2u);
		fs::remove_all(tree.root / "ssd/Band - Album");
		EXPECT_EQ(tree.scan().moved, 1u);
		ASSERT_EQ(tree.album().size(), 1u);
		EXPECT_EQ(tree.album()[0].rating, 9);
	}
}

// Duplicates that move together (the folder above them renamed) are each itself: the ends of their paths say
// which is which. Both had been taken for new files.
TEST(Kept, DuplicatesUnderAFolderThatIsRenamedKeepWhatIsKnownOfEach) {
	for (const std::string kind : {"tagged", "untagged", "silent"}) {
		SCOPED_TRACE(kind);
		TwoDisks tree("dup-together-" + kind);
		const std::string name = kind == "tagged" ? "/01 Song.flac" : "/01 Song.wav";
		for (const char* folder : {"ssd/Old/One/Band - Album", "ssd/Old/Two/Band - Album", "ssd/Old/Three/Band - Album"}) tree.put(folder + name, track_of_kind(kind, 1));
		tree.scan();
		std::map<std::string, int64_t> was;
		int rating = 3;
		for (const TrackRow& t : tree.album()) {
			tree.lib.set_rating(t.id, rating++);
			was[fs::path(t.path).parent_path().parent_path().filename().string()] = t.id;
		}
		ASSERT_EQ(was.size(), 3u);
		tree.move("ssd/Old", "ssd/New");
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 3u);
		EXPECT_EQ(r.added + r.missing, 0u);
		ASSERT_EQ(tree.album().size(), 3u);
		for (const TrackRow& t : tree.album()) EXPECT_EQ(t.id, was[fs::path(t.path).parent_path().parent_path().filename().string()]) << t.path;
	}
}

// The scan that falls into a long copy meets one file half copied. It is read whole at the scan at which
// the originals are gone, and is known for what it is then and not a scan later.
TEST(Kept, ASongThatWasHalfCopiedAtTheScanInBetween) {
	TwoDisks tree("disks-half");
	for (int t = 1; t <= 3; ++t) tree.put("ssd/Band - Album/0" + std::to_string(t) + " Song.wav", recording(t));
	tree.scan();
	tree.use(tree.album());
	const Lines before = tree.known(tree.album());
	const Bytes whole = recording(3);
	tree.copy("ssd/Band - Album", "hdd/Band - Album");
	const fs::path last = tree.root / "hdd/Band - Album/03 Song.wav";
	const auto time = fs::last_write_time(last);
	tree.put("hdd/Band - Album/03 Song.wav", Bytes(whole.begin(), whole.begin() + 20000));
	tree.scan();
	tree.put("hdd/Band - Album/03 Song.wav", whole);
	fs::last_write_time(last, time);
	fs::remove_all(tree.root / "ssd/Band - Album");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(r.moved, 3u);
	EXPECT_EQ(tree.known(tree.album()), before);
	EXPECT_EQ(tree.scan().unchanged, 5u);
}

// A copy whose reader took too long when it came is the file that went, and that one was read well: it was
// joined, and out of sight until it changed.
TEST(Kept, ACopyThatCouldNotBeReadWhenItCame) {
	for (const bool before : {false, true}) {
		SCOPED_TRACE(before ? "it could be read once before that" : "never read");
		TwoDisks tree(before ? "disks-unread-once" : "disks-unread");
		tree.put("ssd/Band - Album/this will hang.flac", song("One", "Band", "Album", 1));
		tree.put("ssd/Band - Album/this will hang too.flac", song("Two", "Band", "Album", 2));
		tree.scan();
		const int64_t list = tree.use({tree.album().at(0)});       // (nothing is said of the second)
		const Lines known = tree.known(tree.album());
		tree.copy("ssd/Band - Album", "hdd/Band - Album");
		if (before) {
			tree.scan();
			for (const char* name : {"this will hang.flac", "this will hang too.flac"}) {
				const fs::path copy = tree.root / "hdd/Band - Album" / name;
				fs::last_write_time(copy, fs::last_write_time(copy) + std::chrono::seconds(1));
			}
		}
		ScanOptions o = Tree::options();
		o.helper = ARIETTA_FAKE_PROBE_PATH;
		o.seconds_per_file = 0.6;
		EXPECT_EQ(tree.scan(o).unreadable.size(), 2u);
		fs::remove_all(tree.root / "ssd/Band - Album");
		const ScanResult r = tree.scan();
		EXPECT_EQ(r.moved, 2u);
		EXPECT_EQ(r.missing, 0u);
		EXPECT_EQ(tree.known(tree.album()), known);
		EXPECT_TRUE(TwoDisks::all_on(tree.album(), "hdd"));
		EXPECT_EQ(tree.in_library(list), 1);
		EXPECT_TRUE(tree.lib.unreadable_files().empty());
		EXPECT_EQ(tree.scan().unchanged, 4u);
	}
}

#ifdef __linux__
// What cannot be joined, now or ever, costs no later scan a look into a file: on a hard disk or a share
// that is a seek or a journey for each. (Counted by the system: every file opened in these folders.)
TEST(Kept, FilesThatCannotBeJoinedAreNotOpenedAtEveryScan) {
	for (const std::string why : {"two copies stay", "the listener said different things", "the folder stays empty"}) {
		SCOPED_TRACE(why);
		TwoDisks tree("disks-opened-" + std::to_string(why.size()));
		for (int t = 1; t <= 10; ++t) tree.put("ssd/Band - Album/" + std::to_string(t) + " Song.wav", recording(t));
		tree.scan();
		for (const TrackRow& t : tree.album()) tree.lib.set_rating(t.id, 9);
		tree.clock += kDay;
		std::vector<std::string> copies = {"hdd/Band - Album"};
		tree.copy("ssd/Band - Album", copies[0]);
		tree.scan();
		if (why == "two copies stay") {
			copies.push_back("hdd/Again/Band - Album");
			tree.copy("ssd/Band - Album", copies[1]);
			tree.scan();
		} else if (why == "the listener said different things") {
			for (const TrackRow& t : tree.album())
				if (TwoDisks::all_on({t}, "hdd")) tree.lib.set_rating(t.id, 4);
		}
		fs::remove_all(tree.root / "ssd/Band - Album");
		if (why == "the folder stays empty") fs::create_directories(tree.root / "ssd/Band - Album");
		EXPECT_EQ(tree.scan().missing, 10u);
		const int watch = ::inotify_init1(IN_NONBLOCK);
		ASSERT_GE(watch, 0);
		for (const std::string& folder : copies) ASSERT_GE(::inotify_add_watch(watch, (tree.root / folder).c_str(), IN_OPEN), 0);
		for (int i = 0; i < 2; ++i) EXPECT_EQ(tree.scan().unchanged, 2 + 10 * copies.size());
		int opened = 0;
		alignas(inotify_event) char buffer[65536];
		for (ssize_t n; (n = ::read(watch, buffer, sizeof buffer)) > 0;)
			for (ssize_t at = 0; at < n;) {
				const auto* e = (const inotify_event*)(buffer + at);
				opened += !(e->mask & IN_ISDIR);
				at += (ssize_t)(sizeof(inotify_event) + e->len);
			}
		::close(watch);
		EXPECT_EQ(opened, 0);
	}
}
#endif

// A large library moved to another disk is joined a few hundred files at a time: what the window writes
// meanwhile (a rating, a play) goes in, where it had waited for all of them and was given up after five seconds.
TEST(Kept, TheLibraryIsNotHeldWhileManyFilesFindTheirPlace) {
	for (const std::string how : {"moved", "a scan between copy and delete", "renamed and written into"}) {
		SCOPED_TRACE(how);
		TwoDisks tree("disks-many-" + std::to_string(how.size()));
		constexpr int kMany = 1200;
		for (int t = 1; t <= kMany; ++t) tree.put("ssd/Band - Album/" + std::to_string(t) + " Song.flac", track_of_kind("tagged", t));
		tree.scan();
		const int64_t own = tree.of("Rest").at(0).id;
		int64_t ssd = 0;
		for (const Library::Root& r : tree.lib.roots())
			if (r.path.ends_with("/ssd")) ssd = r.id;
		for (const TrackRow& t : tree.album()) tree.lib.set_rating(t.id, 8);
		if (how == "renamed and written into")
			for (int t = 1; t <= kMany; ++t) tree.put("hdd/Band - Album/Band - " + std::to_string(t) + ".flac", with_gain(t));
		else tree.copy("ssd/Band - Album", "hdd/Band - Album");
		if (how == "a scan between copy and delete") tree.scan();
		fs::remove_all(tree.root / "ssd/Band - Album");
		Library window(tree.file);
		window.wait_at_most(0);
		int part_way = 0, kept = 0;
		ScanOptions o = Tree::options();
		o.progress = [&](const ScanProgress&) {
			const size_t left = window.known_files(ssd).size();
			if (left <= 1 || left >= kMany + 1) return;
			++part_way;
			try {
				window.set_rating(own, 1 + part_way % 9);
				++kept;
			} catch (const DbError&) {
			}
		};
		EXPECT_EQ(tree.scan(o).moved, (size_t)kMany);
		EXPECT_GE(part_way, 3);
		EXPECT_EQ(kept, part_way);
		const std::vector<TrackRow> now = tree.album();
		EXPECT_EQ(std::count_if(now.begin(), now.end(), [](const TrackRow& t) { return t.rating == 8; }), kMany);
	}
}

// Music that is always somewhere, whatever is done with it: copied, moved, renamed, deleted here or there, written
// into, its sheet and its disk away for a time, with a scan after some of it. What the test itself knows
// of each recording is compared with the library: its rating is on a file of it, and on no other's.
// ARIETTA_TEST_KEPT_SEEDS="FROM:COUNT" for others than the usual ones (a fifth of a second each).
TEST(Kept, MusicThatIsAlwaysSomewhereKeepsItsRating) {
	int from = 1, count = 25;
	if (const char* given = std::getenv("ARIETTA_TEST_KEPT_SEEDS")) ASSERT_EQ(std::sscanf(given, "%d:%d", &from, &count), 2);
	for (int seed = from; seed < from + count; ++seed) {
		std::mt19937 random((unsigned)seed);
		const auto chance = [&](int percent) { return (int)(random() % 100) < percent; };
		TwoDisks tree("somewhere-" + std::to_string(from));
		// A disk mounted in the second folder, with something of its own on it.
		tree.put("hdd/Mount/Else/01.flac", song("Else", "Else", "Else", 1));
		bool mounted = true;
		std::string log = "seed " + std::to_string(seed);
		struct Album {
			std::string kind, ending, at, copy;           // where it lies, and a copy of it (or nothing)
			int first = 0;                                // of its recordings
			bool sheet_away = false, written = false;
		};
		std::vector<Album> albums(2);
		int next = 0;
		// (Not where something else lay at the last scan: what lies there at the next is taken for that, changed.)
		std::set<std::string> left;
		const auto place = [&] {
			const char* const disks[] = {"ssd/", "hdd/", "hdd/Mount/", "ssd/Folder/"};
			std::string at;
			do at = disks[random() % (mounted ? 4 : 2)] + ("Album " + std::to_string(next && chance(25) ? (int)(random() % (unsigned)next) : next++)) + "/Band - Album";
			while (fs::exists(tree.root / at) || left.count(at));
			return at;
		};
		const auto reachable = [&](const std::string& at) { return mounted || at.find("/Mount/") == std::string::npos; };
		// (With the folder above it once that is empty: one that stays empty could be a disk's.)
		const auto gone_from = [&](const std::string& at) {
			left.insert(at);
			fs::remove_all((tree.root / at).parent_path());
			if (at.starts_with("ssd/Folder/") && fs::is_empty(tree.root / "ssd/Folder")) fs::remove(tree.root / "ssd/Folder");
		};
		const auto moved_to = [&](const std::string& at, const std::string& to) {
			tree.move(at, to);
			gone_from(at);
		};
		const auto scan = [&] {
			const ScanResult r = tree.scan();
			log += " | scan (added " + std::to_string(r.added) + ", changed " + std::to_string(r.changed) + ", moved " + std::to_string(r.moved) + ", missing " + std::to_string(r.missing) + ", back " + std::to_string(r.back) + ")";
			tree.clock += 3600;
			left.clear();
		};
		const auto write = [&](const Album& a, const std::string& at, bool gain) {
			if (a.kind == "sheet") {
				tree.put(at + "/Album.wav", recording(a.first, 9));
				tree.put(at + "/Album.cue", "PERFORMER \"X\"\nTITLE \"Album " + std::to_string(a.first) + std::string(kSheet).substr(std::string(kSheet).find("\"\nFILE")));
			} else {
				for (int t = 1; t <= 2; ++t) tree.put(at + "/0" + std::to_string(t) + a.ending, gain ? with_gain(a.first + t) : track_of_kind(a.kind, a.first + t));
			}
		};
		for (Album& a : albums) {
			a.first = &a == &albums[0] ? 10 : 20;
			a.kind = std::vector<std::string>{"tagged", "untagged", "silent", "sheet"}[random() % 4];
			a.ending = a.kind == "tagged" ? " Song.flac" : " Song.wav";
			a.at = place();
			write(a, a.at, false);
			log += " | " + a.kind + " at " + a.at;
		}
		tree.scan();
		// By album and part (the track's own number in its file, or the file's name).
		const auto which = [&](const TrackRow& t) {
			for (size_t i = 0; i < albums.size(); ++i)
				for (const std::string& at : {albums[i].at, albums[i].copy})
					if (!at.empty() && t.path.starts_with((tree.root / at).generic_string() + "/"))
						return std::to_string(i) + "/" + (t.subtrack >= 0 ? std::to_string(t.subtrack) : fs::path(t.path).filename().string());
			return std::string();
		};
		const auto all = [&] {
			std::vector<TrackRow> out;
			QueryError error;
			EXPECT_TRUE(tree.lib.find_by_rule("", out, &error));
			return out;
		};
		std::map<std::string, int> want;
		for (const TrackRow& t : all())
			if (const std::string track = which(t); !track.empty()) {
				want[track] = (int)want.size() + 2;
				tree.lib.set_rating(t.id, want[track]);
			}
		for (int step = 0; step < 9; ++step) {
			Album& a = albums[random() % 2];
			const std::string name = " album " + std::string(&a == &albums[0] ? "1" : "2");
			if (chance(12)) {
				if (mounted) {
					tree.move("hdd/Mount", "unplugged");
					fs::create_directories(tree.root / "hdd/Mount");
				} else {
					fs::remove(tree.root / "hdd/Mount");
					tree.move("unplugged", "hdd/Mount");
				}
				mounted = !mounted;
				log += mounted ? " | mounted" : " | unmounted";
			} else if (!reachable(a.at) || (!a.copy.empty() && !reachable(a.copy))) {
				continue;
			} else if (!a.copy.empty() && chance(65)) {
				// (Mostly the older one goes, and the listener goes on with the other.)
				if (chance(75)) std::swap(a.at, a.copy);
				log += " | delete" + name + " at " + a.copy;
				gone_from(a.copy);
				a.copy.clear();
			} else if (a.copy.empty() && chance(45)) {
				// Each new file gets a scan of its own: of two that come at once neither is the one that went.
				scan();
				a.copy = place();
				log += " | copy" + name + " to " + a.copy;
				if (a.kind == "sheet" && !a.sheet_away && chance(60)) {
					const bool first = chance(50);
					tree.copy(a.at + (first ? "/Album.wav" : "/Album.cue"), a.copy + (first ? "/Album.wav" : "/Album.cue"));
					if (chance(60)) scan();
					tree.copy(a.at + (first ? "/Album.cue" : "/Album.wav"), a.copy + (first ? "/Album.cue" : "/Album.wav"));
				} else {
					tree.copy(a.at, a.copy);
				}
				scan();
			} else if (a.kind == "sheet" && a.copy.empty() && chance(40)) {
				if (a.sheet_away) tree.move("away/" + name + ".cue", a.at + "/Album.cue");
				else tree.move(a.at + "/Album.cue", "away/" + name + ".cue");
				a.sheet_away = !a.sheet_away;
				log += (a.sheet_away ? " | the sheet away of" : " | the sheet back of") + name;
			} else if (a.kind == "tagged" && !a.written && chance(30)) {
				a.written = true;
				write(a, a.copy.empty() ? a.at : a.copy, true);
				log += " | written into" + name + (a.copy.empty() ? "" : "'s copy");
			} else {
				for (std::string* at : {&a.at, &a.copy}) {
					if (at->empty() || (!a.copy.empty() && chance(30))) continue;
					const std::string to = place();
					log += " | move" + name + " from " + *at + " to " + to;
					moved_to(*at, to);
					*at = to;
				}
			}
			if (chance(60)) scan();
		}
		// At the end everything is where it can be reached, once.
		if (!mounted) {
			fs::remove(tree.root / "hdd/Mount");
			tree.move("unplugged", "hdd/Mount");
			mounted = true;
		}
		for (Album& a : albums) {
			if (!a.copy.empty()) {
				if (chance(75)) std::swap(a.at, a.copy);
				log += " | delete " + a.copy;
				gone_from(a.copy);
				a.copy.clear();
			}
			if (a.sheet_away) tree.move("away/ album " + std::string(&a == &albums[0] ? "1" : "2") + ".cue", a.at + "/Album.cue");
		}
		scan();
		scan();
		std::map<std::string, int> is;
		for (const TrackRow& t : all())
			if (const std::string track = which(t); !track.empty()) is[track] = t.rating;
			else EXPECT_EQ(t.rating, 0) << t.path;
		EXPECT_EQ(is, want) << log;
		if (::testing::Test::HasFailure()) break;
	}
}

// --- The library's file ------------------------------------------------------------------------------

namespace {

// Everything a library file holds, table by table, by the columns another one has: a line a row.
Lines everything_in(Db& db, const std::string& like) {
	Lines out;
	Db model(like, Db::Opening::ReadOnly);
	Statement tables = model.prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' AND name NOT LIKE 'track_search_%' ORDER BY name");
	while (tables.step()) {
		const std::string table = tables.text(0);
		std::string columns;
		Statement of = model.prepare("SELECT name FROM pragma_table_info(?) ORDER BY cid");
		of.bind(1, table);
		while (of.step()) columns += (columns.empty() ? "quote(\"" : " || '|' || quote(\"") + of.text(0) + "\")";
		Statement rows = db.prepare("SELECT " + columns + " FROM \"" + table + "\" ORDER BY 1");
		while (rows.step()) out.push_back(table + ": " + rows.text(0));
	}
	return out;
}

}  // namespace

// Version 21: a file of version 20 (0.6.0 to 0.6.3) with all a listener can put into it comes
// through with every row as it was, and what version 20 left undone is made good by the next scan.
TEST(Kept, ALibraryOfVersion20ComesThroughWhole) {
	Tree tree("version-20");
	for (int a = 1; a <= 3; ++a)
		for (int t = 1; t <= 2; ++t) tree.put("music/Album " + std::to_string(a) + "/0" + std::to_string(t) + ".flac", song("Song " + std::to_string(a) + "." + std::to_string(t), "Band", "Album " + std::to_string(a), t));
	tree.put("music/One File/Album.wav", recording(5, 9));
	tree.put("music/One File/Album.cue", "FILE \"Album.wav\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 00:03:00\n");
	tree.add("music");
	tree.scan();
	const std::vector<TrackRow> songs = tree.of("Band");
	ASSERT_EQ(songs.size(), 6u);
	tree.use(songs);
	tree.lib.note_left(songs[0].id, 700, 3000, false);
	Library::Listen heard;
	heard.track = songs[1].id;
	heard.seconds = 100;
	tree.lib.add_listen(heard);
	tree.lib.group_editions(songs[0].album_id, songs[2].album_id);
	tree.lib.store_loudness({{songs[0].id, -9.5, 0.9}, {songs[1].id, -8, 0.8}}, -9, 0.9);
	// A file that cannot be read now: its track waits out of sight.
	tree.put("music/Album 3/02.flac", Bytes(3000, 0x55));
	tree.scan();
	const int64_t unread = songs[5].id;
	const Lines before = tree.known(songs);
	const std::string old_file = (tree.root / "old.db").generic_string();
	{
		Db db(tree.file);
		db.exec(test_files::kWithoutVersion21);
		// As a scan ended part way left it: an album of which nobody counted the tracks.
		db.exec("UPDATE albums SET tracks = 0, seconds = 0, year = 1900 WHERE title = 'Album 2'; PRAGMA user_version = 20");
		db.prepare("VACUUM INTO ?").bind(1, old_file).run();
	}
	Library lib(tree.file);
	{
		Db was(old_file), is(tree.file);
		EXPECT_EQ(everything_in(is, old_file), everything_in(was, old_file));
	}
	ASSERT_TRUE(fs::exists(tree.file + ".before-v20"));
	{
		Db kept(tree.file + ".before-v20"), was(old_file);
		EXPECT_EQ(everything_in(kept, old_file), everything_in(was, old_file));
	}
	const auto albums = [&] {
		Lines out;
		for (const AlbumRow& a : lib.albums()) out.push_back(a.title + ", " + std::to_string(a.tracks) + " tracks, " + std::to_string(a.year));
		std::sort(out.begin(), out.end());
		return out;
	};
	EXPECT_EQ(albums(), (Lines{"Album 1, 2 tracks, 1980", "Album 3, 1 tracks, 1980", "Album, 2 tracks, 0"}));
	arietta::scan(lib, Tree::options());
	EXPECT_EQ(albums(), (Lines{"Album 1, 2 tracks, 1980", "Album 2, 2 tracks, 1980", "Album 3, 1 tracks, 1980", "Album, 2 tracks, 0"}));
	EXPECT_EQ(tree.known(songs), before);
	TrackRow row;
	ASSERT_TRUE(lib.track(unread, row));
	EXPECT_FALSE(row.present);
	tree.put("music/Album 3/02.flac", song("Song 3.2", "Band", "Album 3", 2));
	arietta::scan(lib, Tree::options());
	ASSERT_TRUE(lib.track(unread, row));
	EXPECT_TRUE(row.present);
	EXPECT_EQ(row.rating, 10);
}

namespace {

// The file as version 20 had it, with something done to it first.
void as_version_20(const std::string& file, const char* first) {
	Db db(file);
	db.exec(first);
	db.exec(test_files::kWithoutVersion21);
	db.exec("PRAGMA user_version = 20");
}

}  // namespace

// Files an earlier Arietta noted as unreadable because their disk had gone while it read them, with their
// right sizes and times: they were unchanged to every later scan. Each is read once more, and
// what cannot be read then is left alone again.
TEST(Kept, FilesNotedAsUnreadableByAnEarlierAriettaAreReadOnceMore) {
	Tree tree("version-20-unread");
	for (int t = 1; t <= 6; ++t) tree.put("music/Album/0" + std::to_string(t) + ".flac", song("Song " + std::to_string(t), "Band", "Album", t));
	tree.put("music/Album/07.flac", Bytes(3000, 0x55));
	tree.put("music/Elsewhere/08.wav", recording(8));
	tree.add("music");
	tree.scan();
	ASSERT_EQ(tree.of("Band").size(), 6u);
	for (const TrackRow& t : tree.in_file("08.wav")) tree.lib.set_rating(t.id, 8);
	as_version_20(tree.file, "DELETE FROM tracks WHERE file IN (SELECT id FROM files WHERE name IN ('02.flac', '03.flac', '04.flac', '05.flac', '06.flac'));"
	                         " UPDATE files SET problem = 'the file cannot be opened; No such file or directory', fingerprint = NULL, signature = NULL WHERE name IN ('02.flac', '03.flac', '04.flac', '05.flac', '06.flac');"
	                         // One that is away at the first scan of now, and one that was read before and could not be since.
	                         " UPDATE files SET missing_since = 5 WHERE name = '06.flac';"
	                         " UPDATE files SET problem = 'reading it took too long', fingerprint = NULL, signature = NULL WHERE name = '08.wav'; UPDATE tracks SET present = 0 WHERE file = (SELECT id FROM files WHERE name = '08.wav')");
	tree.move("music/Album/06.flac", "away/06.flac");
	// (And this one is somewhere else by then: its size and time still tell it.)
	tree.move("music/Elsewhere", "music/Moved");
	Library lib(tree.file);
	arietta::scan(lib, Tree::options());
	EXPECT_EQ(lib.tracks_of_albums().size(), 5u);
	std::vector<TrackRow> all;
	QueryError error;
	ASSERT_TRUE(lib.find_by_rule("rating >= 4", all, &error)) << error.what;
	ASSERT_EQ(all.size(), 1u);
	EXPECT_TRUE(all[0].path.ends_with("/Moved/08.wav"));
	EXPECT_EQ(all[0].rating, 8);
	ASSERT_EQ(lib.unreadable_files().size(), 1u);
	EXPECT_TRUE(lib.unreadable_files()[0].first.ends_with("/07.flac"));
	tree.move("away/06.flac", "music/Album/06.flac");
	arietta::scan(lib, Tree::options());
	EXPECT_EQ(lib.tracks_of_albums().size(), 6u);
	EXPECT_EQ(arietta::scan(lib, Tree::options()).unchanged, 8u);
}

// Untagged files renamed under an earlier Arietta kept the title, artist and album of their old names, and any
// file renamed there was found by its old name alone. They are put right by the first scan of now.
TEST(Kept, FilesRenamedUnderAnEarlierAriettaAreCalledByTheirNames) {
	Tree tree("version-20-renamed");
	tree.put("music/Nina Example - Wrong Album (1971)/01 - Sunlight.wav", recording(1));
	tree.put("music/Nina Example - Wrong Album (1971)/02 - Corrected.wav", recording(2));
	tree.put("music/Nina Example - Wrong Album (1971)/track03.wav", recording(3));
	tree.put("music/Tagged/oldname.flac", song("Tagged", "Band", "Tagged", 1));
	tree.put("music/Nina Example - Another (1973)/01 - Never Renamed.wav", recording(4));
	tree.put("music/Tagged/never.flac", song("Never", "Band", "Tagged", 2));
	tree.add("music");
	tree.scan();
	EXPECT_TRUE(tree.lib.correct(tree.in_file("02 - Corrected.wav").at(0).id, "title", "By Hand"));
	tree.scan();
	std::map<std::string, int64_t> was;
	int rating = 3;
	std::vector<TrackRow> all;
	QueryError error;
	ASSERT_TRUE(tree.lib.find_by_rule("", all, &error));
	for (const TrackRow& t : all) {
		tree.lib.set_rating(t.id, rating++);
		was[t.title] = t.id;
	}
	ASSERT_EQ(was.size(), 6u);
	// Renamed as that Arietta did it: the files' rows, and nothing else.
	tree.move("music/Nina Example - Wrong Album (1971)/01 - Sunlight.wav", "music/Nina Example - Wrong Album (1971)/01 - Moonlight.wav");
	tree.move("music/Nina Example - Wrong Album (1971)/track03.wav", "music/Nina Example - Wrong Album (1971)/03 - Starlight.wav");
	tree.move("music/Nina Example - Wrong Album (1971)", "music/Nina Example - Right Album (1972)");
	tree.move("music/Tagged/oldname.flac", "music/Tagged/freshname.flac");
	as_version_20(tree.file, "UPDATE files SET path = replace(replace(replace(replace(path, 'Wrong Album (1971)', 'Right Album (1972)'), 'Sunlight', 'Moonlight'), 'track03', '03 - Starlight'), 'oldname', 'freshname');"
	                         " UPDATE files SET folder = replace(folder, 'Wrong Album (1971)', 'Right Album (1972)'), name = replace(replace(replace(name, 'Sunlight', 'Moonlight'), 'track03', '03 - Starlight'), 'oldname', 'freshname')");
	Library lib(tree.file);
	const ScanResult r = arietta::scan(lib, Tree::options());
	EXPECT_EQ(r.changed, 3u);                                  // read again: these, and none that was called rightly
	EXPECT_EQ(r.unchanged, 3u);
	const auto called = [&](const char* title) {
		TrackRow row;
		EXPECT_TRUE(lib.track(was[title], row)) << title;
		return row.title + " / " + row.artist + " / " + row.album + " / " + std::to_string(row.track);
	};
	EXPECT_EQ(called("Sunlight"), "Moonlight / Nina Example / Right Album / 1");
	EXPECT_EQ(called("By Hand"), "By Hand / Nina Example / Right Album / 2");
	EXPECT_EQ(called("track03"), "Starlight / Nina Example / Right Album / 3");
	EXPECT_EQ(called("Never Renamed"), "Never Renamed / Nina Example / Another / 1");
	for (const auto& [words, found] : std::vector<std::pair<std::string, size_t>>{{"moonlight", 1}, {"sunlight", 0}, {"starlight", 1}, {"track03", 0}, {"wrong album", 0}, {"freshname", 1}, {"oldname", 0}, {"never", 2}})
		EXPECT_EQ(lib.search(words).tracks.size(), found) << words;
	EXPECT_EQ(arietta::scan(lib, Tree::options()).unchanged, 6u);
}

// --- A scan that is ended part way --------------------------------------------------------------------

namespace {

constexpr int kAlbums = 30, kTracks = 5;

void albums_of(Tree& tree, const std::string& date) {
	for (int a = 0; a < kAlbums; ++a)
		for (int t = 1; t <= kTracks; ++t)
			tree.put("music/Album " + std::to_string(a) + "/0" + std::to_string(t) + ".flac", song("S" + std::to_string(a) + "-" + std::to_string(t), "Band", "Album " + std::to_string(a), t, date));
}

// Ended by an exception once 120 of the 150 files are read ("database is locked", a full disk):
// as with a crash or Ctrl+C, the scan and its own Library are gone in the middle.
void ended_part_way(Tree& tree) {
	Library its_own(tree.file);
	ScanOptions o = Tree::options();
	o.progress = [](const ScanProgress& p) {
		if (p.read >= 120) throw std::runtime_error("made to end here");
	};
	EXPECT_THROW(arietta::scan(its_own, o), std::runtime_error);
}

}  // namespace

// The albums are put together every 500 files or two seconds, and which of them were due was known
// to the ended scan alone: the next one found their files unchanged, and they were missing from the
// albums for good.
TEST(Kept, AFirstScanEndedBetweenTwoStepsIsMadeWholeByTheNext) {
	Tree tree("ended-first");
	albums_of(tree, "1980");
	tree.add("music");
	ended_part_way(tree);
	tree.scan();
	EXPECT_EQ(tree.lib.albums().size(), (size_t)kAlbums);
	EXPECT_EQ(tree.lib.tracks_of_albums().size(), (size_t)(kAlbums * kTracks));
	for (const AlbumRow& a : tree.lib.albums()) EXPECT_EQ(a.tracks, kTracks) << a.title;
}

TEST(Kept, FilesTaggedAnewInAScanEndedBetweenTwoStepsChangeTheirAlbums) {
	Tree tree("ended-anew");
	albums_of(tree, "1980");
	tree.add("music");
	tree.scan();
	albums_of(tree, "1999");
	ended_part_way(tree);
	tree.scan();
	ASSERT_EQ(tree.lib.albums().size(), (size_t)kAlbums);
	for (const AlbumRow& a : tree.lib.albums()) EXPECT_EQ(a.year, 1999) << a.title;
}

// Files gone and come back are noted before anything is read, in changes of their own.
TEST(Kept, AlbumsThatComeBackInAScanThatIsEndedAreShownByTheNext) {
	Tree tree("ended-back");
	albums_of(tree, "1980");
	tree.add("music");
	tree.scan();
	fs::create_directories(tree.root / "away");
	for (int a = 0; a < 5; ++a) tree.move("music/Album " + std::to_string(a), "away/Album " + std::to_string(a));
	tree.scan();
	ASSERT_EQ(tree.lib.albums().size(), (size_t)kAlbums - 5);
	for (int a = 0; a < 5; ++a) tree.move("away/Album " + std::to_string(a), "music/Album " + std::to_string(a));
	{
		Library its_own(tree.file);
		ScanOptions o = Tree::options();
		o.progress = [](const ScanProgress& p) {
			if (p.stage == ScanProgress::Stage::Finishing) throw std::runtime_error("made to end here");
		};
		EXPECT_THROW(arietta::scan(its_own, o), std::runtime_error);
	}
	EXPECT_EQ(tree.scan().unchanged, (size_t)(kAlbums * kTracks));
	EXPECT_EQ(tree.lib.albums().size(), (size_t)kAlbums);
}

// --- Disks and files that cannot be reached while they are read --------------------------------------

namespace {

void forty_albums(Tree& tree) {
	for (int a = 0; a < 40; ++a)
		for (int t = 1; t <= 5; ++t)
			tree.put("disk/music/Album " + std::to_string(a) + "/0" + std::to_string(t) + ".flac", song("S" + std::to_string(a) + "-" + std::to_string(t), "Band", "Album " + std::to_string(a), t));
}

}  // namespace

#ifndef _WIN32       // (a folder with open files in it cannot be renamed there)
namespace {

// The disk goes away once 20 files are read: a folder above the library's is renamed.
ScanResult scan_while_the_disk_goes(Tree& tree) {
	ScanOptions o = Tree::options();
	bool gone = false;
	o.progress = [&](const ScanProgress& p) {
		if (p.read < 20 || gone) return;
		gone = true;
		fs::rename(tree.root / "disk", tree.root / "unplugged");
	};
	const ScanResult r = tree.scan(o);
	EXPECT_TRUE(gone);
	return r;
}

}  // namespace

// The rest of its files had been noted as read and unreadable, with their right sizes and times, and
// no scan read them again. What is in the other folders is read all the same.
TEST(Kept, ADiskThatGoesDuringAFirstScanIsReadOnceItIsBack) {
	Tree tree("disk-first");
	forty_albums(tree);
	for (int t = 1; t <= 9; ++t) tree.put("here/Album/0" + std::to_string(t) + ".flac", song("Here " + std::to_string(t), "Someone", "Here", t));
	tree.add("disk/music");
	tree.add("here");
	const ScanResult r = scan_while_the_disk_goes(tree);
	ASSERT_EQ(r.skipped_roots.size(), 1u);
	EXPECT_EQ(r.skipped_roots[0].first, (tree.root / "disk/music").generic_string());
	EXPECT_TRUE(r.unreadable.empty());
	EXPECT_EQ(r.missing, 0u);
	EXPECT_EQ(tree.of("Someone").size(), 9u);
	EXPECT_LT(tree.of("Band").size(), 200u);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	tree.move("unplugged", "disk");
	const ScanResult back = tree.scan();
	EXPECT_EQ(tree.of("Band").size(), 200u);
	EXPECT_EQ(r.added + back.added, 209u);
	EXPECT_EQ(tree.lib.albums().size(), 41u);
}

TEST(Kept, ADiskThatGoesWhileKnownFilesAreReadAgainKeepsThem) {
	Tree tree("disk-known");
	forty_albums(tree);
	tree.add("disk/music");
	tree.scan();
	for (const TrackRow& t : tree.of("Band")) tree.lib.set_rating(t.id, 8);
	forty_albums(tree);                         // the same files with other times: copied back without them, say
	scan_while_the_disk_goes(tree);
	EXPECT_EQ(tree.of("Band").size(), 200u);    // (out of reach is not out of the library)
	tree.move("unplugged", "disk");
	tree.scan();
	EXPECT_EQ(tree.of("Band").size(), 200u);
	EXPECT_EQ(tree.scan().unchanged, 200u);
	// Their signatures are kept too: renamed after that, they are the same files.
	for (int a = 0; a < 40; ++a) tree.move("disk/music/Album " + std::to_string(a), "disk/music/Renamed " + std::to_string(a));
	EXPECT_EQ(tree.scan().moved, 200u);
	const std::vector<TrackRow> now = tree.of("Band");
	EXPECT_EQ(std::count_if(now.begin(), now.end(), [](const TrackRow& t) { return t.rating == 8; }), 200);
}

// A share that stops answering holds a reader until its time is up; then it is asked for as well.
TEST(Kept, AFileThatTookTooLongOnADiskThatIsGoneIsReadOnceItIsBack) {
	Tree tree("disk-stalls");
	tree.put("disk/music/Album/this will hang.flac", song("One", "Band", "Album", 1));
	tree.add("disk/music");
	ScanOptions o = Tree::options();
	o.helper = ARIETTA_FAKE_PROBE_PATH;
	o.seconds_per_file = 0.6;
	o.progress = [&](const ScanProgress& p) {
		if (p.stage == ScanProgress::Stage::Reading && fs::exists(tree.root / "disk")) fs::rename(tree.root / "disk", tree.root / "unplugged");
	};
	EXPECT_EQ(tree.scan(o).skipped_roots.size(), 1u);
	tree.move("unplugged", "disk");
	tree.scan();
	EXPECT_EQ(tree.of("Band").size(), 1u);
}

// A file that may not be opened: a new one is named and read as soon as it can be, though neither its
// size nor its time changes with that; what is known of one stays.
TEST(Kept, AFileThatCannotBeOpenedIsReadOnceItCanBe) {
	if (test_system::above_protection()) GTEST_SKIP() << "every file can be opened by this user";
	Tree tree("not-opened");
	tree.put("music/Album/01.flac", song("One", "Band", "Album", 1));
	tree.put("music/Album/02.flac", song("Two", "Band", "Album", 2));
	const fs::path second = tree.root / "music/Album/02.flac";
	tree.add("music");
	fs::permissions(second, fs::perms::none);
	ScanResult r = tree.scan();
	EXPECT_EQ(r.unreadable.size(), 1u);
	EXPECT_EQ(tree.lib.unreadable_files().size(), 1u);
	EXPECT_EQ(tree.of("Band").size(), 1u);
	fs::permissions(second, fs::perms::owner_all);
	tree.scan();
	ASSERT_EQ(tree.of("Band").size(), 2u);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	tree.lib.set_rating(tree.of("Band").at(1).id, 7);
	tree.put("music/Album/02.flac", song("Two anew", "Band", "Album", 2));
	fs::permissions(second, fs::perms::none);
	r = tree.scan();
	EXPECT_EQ(r.unreadable.size(), 1u);
	EXPECT_EQ(tree.of("Band").size(), 2u);
	fs::permissions(second, fs::perms::owner_all);
	tree.scan();
	ASSERT_EQ(tree.of("Band").size(), 2u);
	EXPECT_EQ(tree.of("Band").at(1).title, "Two anew");
	EXPECT_EQ(tree.of("Band").at(1).rating, 7);
}

// A file the library knows, changed and not to be opened, is named like every other that could not be read,
// for as long as that is so. The scan had counted it, and the list the count points to was empty.
TEST(Kept, AKnownFileThatCannotBeOpenedIsNamed) {
	if (test_system::above_protection()) GTEST_SKIP() << "every file can be opened by this user";
	Tree tree("not-opened-known");
	tree.put("music/Album/01.flac", song("One", "Band", "Album", 1));
	tree.put("music/Album/02.flac", song("Two", "Band", "Album", 2));
	tree.add("music");
	tree.scan();
	tree.use(tree.of("Band"));
	const Lines known = tree.known(tree.of("Band"));
	const fs::path second = tree.root / "music/Album/02.flac";
	const auto when = fs::last_write_time(second);
	const auto shut = [&](const std::string& title) {
		tree.put("music/Album/02.flac", song(title, "Band", "Album", 2));
		fs::permissions(second, fs::perms::none);
		for (int i = 0; i < 2; ++i) {
			EXPECT_EQ(tree.scan().unreadable.size(), 1u);
			ASSERT_EQ(tree.lib.unreadable_files().size(), 1u);
			EXPECT_EQ(tree.lib.unreadable_files()[0].first, second.generic_string());
			EXPECT_FALSE(tree.lib.unreadable_files()[0].second.empty());
			EXPECT_EQ(tree.lib.summary().unreadable_files, 1);
			EXPECT_EQ(tree.known(tree.of("Band")), known);         // what is known of it stays, in sight
		}
		fs::permissions(second, fs::perms::owner_all);
	};
	// Read as soon as it can be.
	shut("Two");
	tree.scan();
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	EXPECT_EQ(tree.known(tree.of("Band")), known);
	// Or found as it was, there or in another place, or gone and back.
	const auto as_known = fs::last_write_time(second);
	EXPECT_NE(as_known, when);
	const auto put_back = [&] {
		tree.put("music/Album/02.flac", song("Two", "Band", "Album", 2));
		fs::last_write_time(second, as_known);
	};
	shut("Another");
	put_back();
	EXPECT_EQ(tree.scan().unchanged, 2u);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	shut("Another");
	put_back();
	tree.move("music/Album/02.flac", "music/Moved/02.flac");
	EXPECT_EQ(tree.scan().moved, 1u);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	tree.move("music/Moved/02.flac", "music/Album/02.flac");
	tree.scan();
	shut("Another");
	fs::remove(second);
	tree.scan();
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	put_back();
	EXPECT_EQ(tree.scan().back, 1u);
	EXPECT_TRUE(tree.lib.unreadable_files().empty());
	EXPECT_EQ(tree.known(tree.of("Band")), known);
}
#endif

// The disk away before the scan begins: as it was, all of it is read once it is back.
TEST(Kept, ADiskThatIsAwayBeforeTheScanIsReadOnceItIsBack) {
	Tree tree("disk-before");
	forty_albums(tree);
	tree.add("disk/music");
	tree.move("disk", "unplugged");
	EXPECT_EQ(tree.scan().skipped_roots.size(), 1u);
	tree.move("unplugged", "disk");
	EXPECT_EQ(tree.scan().added, 200u);
}

// --- Files under other names -------------------------------------------------------------------------

// Where a file has no tags, renaming it is how its names are put right. It was moved unread, and kept
// the title, artist and album its old name and folder gave it.
TEST(Kept, UntaggedFilesRenamedAreCalledByTheirNewNames) {
	Tree tree("renamed-untagged");
	tree.put("music/Nina Example - Wrong Album (1971)/track01.wav", recording(1));
	tree.put("music/Nina Example - Wrong Album (1971)/track02.wav", recording(2));
	tree.put("music/loose.wav", recording(3));
	tree.add("music");
	tree.scan();
	for (const char* name : {"track01.wav", "track02.wav", "loose.wav"}) {
		ASSERT_EQ(tree.in_file(name).size(), 1u);
		tree.lib.set_rating(tree.in_file(name)[0].id, 8);
	}
	const int64_t first = tree.in_file("track01.wav")[0].id;
	EXPECT_TRUE(tree.lib.correct(tree.in_file("track02.wav")[0].id, "title", "By Hand"));
	tree.scan();
	tree.move("music/Nina Example - Wrong Album (1971)/track01.wav", "music/Nina Example - Wrong Album (1971)/01 - Moonlight.wav");
	tree.move("music/Nina Example - Wrong Album (1971)", "music/Nina Example - Right Album (1972)");
	tree.move("music/loose.wav", "music/tight.wav");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 3u);
	EXPECT_EQ(r.changed + r.added + r.missing, 0u);
	// What a library that never knew the old names says of the same files.
	Library fresh((tree.root / "fresh.db").generic_string());
	fresh.add_root((tree.root / "music").generic_string());
	arietta::scan(fresh, Tree::options());
	const auto called = [](Library& lib) {
		Lines out;
		std::vector<TrackRow> all;
		QueryError error;
		EXPECT_TRUE(lib.find_by_rule("", all, &error));
		for (const TrackRow& t : all)
			if (!t.path.ends_with("track02.wav")) out.push_back(t.title + " / " + t.artist + " / " + t.album + " / " + std::to_string(t.track));
		return out;
	};
	EXPECT_EQ(called(tree.lib), called(fresh));
	const std::vector<TrackRow> now = tree.in_file("01 - Moonlight.wav");
	ASSERT_EQ(now.size(), 1u);
	EXPECT_EQ(now[0].id, first);
	EXPECT_EQ(now[0].rating, 8);
	EXPECT_EQ(now[0].title, "Moonlight");
	EXPECT_EQ(now[0].album, "Right Album");
	ASSERT_EQ(tree.in_file("track02.wav").size(), 1u);
	EXPECT_EQ(tree.in_file("track02.wav")[0].title, "By Hand");      // the listener's own word stays
	EXPECT_EQ(tree.in_file("tight.wav").at(0).title, "tight");
	EXPECT_EQ(tree.in_file("tight.wav").at(0).rating, 8);
	for (const auto& [words, found] : std::vector<std::pair<std::string, size_t>>{{"moonlight", 1}, {"track01", 0}, {"right album", 2}, {"wrong album", 0}, {"loose", 0}})
		EXPECT_EQ(tree.lib.search(words).tracks.size(), found) << words;
	EXPECT_EQ(tree.scan().unchanged, 3u);
}

// A tagged file is moved unread, and is found by the name it has now: everything else it is found by stays.
TEST(Kept, ATaggedFileRenamedIsFoundByItsNewName) {
	Tree tree("renamed-tagged");
	tree.put("music/Album/oldname.flac", test_files::flac_tagged({{"TITLE", "One"}, {"ARTIST", "Band"}, {"ALBUM", "Album"}, {"TRACKNUMBER", "1"}, {"WORK", "Sinfonietta"}, {"MOVEMENTNAME", "Largo"},
	                                                              {"COMPOSER", "Carla Composer"}, {"CONDUCTOR", "Conrad Conductor"}, {"LYRICIST", "Lyra Lyricist"}, {"LABEL", "Labelled"},
	                                                              {"PERFORMER", "Paula Player (piano)"}, {"GENRE", "Quiet"}, {"SUBTITLE", "Undertitle"}}));
	tree.add("music");
	tree.scan();
	const std::vector<std::string> others = {"one", "band", "album", "sinfonietta", "largo", "carla", "conrad", "lyra", "labelled", "paula", "quiet"};
	for (const std::string& words : others) EXPECT_EQ(tree.lib.search(words).tracks.size(), 1u) << words;
	EXPECT_EQ(tree.lib.search("oldname").tracks.size(), 1u);
	tree.move("music/Album/oldname.flac", "music/Album/freshname.flac");
	EXPECT_EQ(tree.scan().moved, 1u);
	EXPECT_EQ(tree.lib.search("freshname").tracks.size(), 1u);
	EXPECT_EQ(tree.lib.search("oldname").tracks.size(), 0u);
	for (const std::string& words : others) EXPECT_EQ(tree.lib.search(words).tracks.size(), 1u) << words;
}

// --- A disk mounted inside a library folder ----------------------------------------------------------

namespace {

// Away for some days, with the empty folder it is mounted at staying: what is known of its track
// when it is back.
std::string after_the_disk_was_away(const std::string& name, int days, const std::string& inside) {
	Tree tree(name);
	tree.put("music/Here/01.flac", song("Here", "Someone", "Here", 1));
	tree.put("music/Archive/" + inside + "01.flac", song("There", "Band", "There", 1));
	tree.add("music");
	tree.scan();
	const int64_t id = tree.of("Band").at(0).id;
	tree.lib.set_rating(id, 10);
	tree.lib.count_play(id);
	tree.move("music/Archive", "disk");
	fs::create_directory(tree.root / "music/Archive");
	EXPECT_EQ(tree.scan().missing, 1u);
	EXPECT_TRUE(tree.of("Band").empty());                   // out of view meanwhile
	tree.clock += days * kDay;
	tree.scan();
	tree.scan();
	fs::remove(tree.root / "music/Archive");
	tree.move("disk", "music/Archive");
	tree.scan();
	return tree.known(tree.of("Band")).at(0);
}

}  // namespace

TEST(Kept, ADiskMountedInsideALibraryFolderIsNotForgottenWhileItIsAway) {
	const std::string known = "There: rating 10, plays 1, note \"\"";
	EXPECT_EQ(after_the_disk_was_away("mount-29", 29, "There/"), known);
	EXPECT_EQ(after_the_disk_was_away("mount-31", 31, "There/"), known);
	EXPECT_EQ(after_the_disk_was_away("mount-31-flat", 31, ""), known);
}

// The same with a later copy of its music elsewhere in the library: the disk is only unmounted, and its music is
// itself again when it is back. It was taken for moved into the copy. Once the folder is gone too, or
// holds something else, the music is where the copy is.
TEST(Kept, AnUnmountedDiskKeepsItsMusicWhereACopyOfItLiesElsewhere) {
	for (const bool deleted : {false, true}) {
		SCOPED_TRACE(deleted ? "deleted in the end" : "mounted again");
		Tree tree(deleted ? "mount-copy-deleted" : "mount-copy");
		tree.put("music/Here/01.flac", song("Here", "Someone", "Here", 1));
		tree.put("music/Archive/There/01.flac", song("There", "Band", "There", 1));
		tree.add("music");
		tree.scan();
		const int64_t id = tree.of("Band").at(0).id, list = tree.use(tree.of("Band"));
		const Lines known = tree.known(tree.of("Band"));
		tree.clock += 3 * kDay;
		tree.copy("music/Archive/There", "music/Travel/There");
		tree.scan();
		tree.move("music/Archive", "disk");
		fs::create_directory(tree.root / "music/Archive");
		ScanResult r = tree.scan();
		EXPECT_EQ(r.missing, 1u);
		EXPECT_EQ(r.moved, 0u);
		tree.clock += 40 * kDay;
		tree.scan();
		TrackRow row;
		ASSERT_TRUE(tree.lib.track(id, row));
		if (!deleted) {
			fs::remove(tree.root / "music/Archive");
			tree.move("disk", "music/Archive");
			r = tree.scan();
			EXPECT_EQ(r.back, 1u);
			EXPECT_EQ(r.added, 0u);
			ASSERT_TRUE(tree.lib.track(id, row));
			EXPECT_TRUE(row.present);
			EXPECT_EQ(tree.known({row}), known);
			EXPECT_EQ(tree.lib.playlist_entries(list).at(0).track.id, id);
			for (const TrackRow& t : tree.of("Band"))
				if (t.id != id) EXPECT_EQ(t.rating, 0);
		} else {
			tree.put("music/Archive/something else.flac", song("Else", "Someone", "Else", 1));
			EXPECT_EQ(tree.scan().moved, 1u);
			ASSERT_EQ(tree.of("Band").size(), 1u);
			EXPECT_TRUE(tree.of("Band")[0].path.ends_with("/Travel/There/01.flac"));
			EXPECT_EQ(tree.known(tree.of("Band")), known);
			EXPECT_EQ(tree.in_library(list), 1);
		}
	}
}

// What is deleted is forgotten after its thirty days: from a folder with something else in it, and
// with its folder. And a file moved out of a folder that stays behind empty is moved.
TEST(Kept, WhatWasDeletedIsForgottenAfterThirtyDays) {
	Tree tree("mount-deleted");
	tree.put("music/Old/01.flac", song("Moved", "Band", "M", 1));
	tree.put("music/One/01.flac", song("Alone", "First", "A", 1));
	tree.put("music/One/02.flac", song("Stays", "Someone", "A", 2));
	tree.put("music/Two/B/01.flac", song("With its folder", "Second", "B", 1));
	tree.put("music/Two/C/01.flac", song("Beside", "Someone", "C", 1));
	tree.add("music");
	tree.scan();
	const int64_t first = tree.of("First").at(0).id, second = tree.of("Second").at(0).id;
	for (const char* who : {"Band", "First", "Second"}) tree.lib.set_rating(tree.of(who).at(0).id, 7);
	tree.move("music/Old/01.flac", "music/New/01.flac");
	fs::remove(tree.root / "music/One/01.flac");
	fs::remove_all(tree.root / "music/Two/B");
	const ScanResult r = tree.scan();
	EXPECT_EQ(r.moved, 1u);
	EXPECT_EQ(r.missing, 2u);
	EXPECT_EQ(tree.of("Band").at(0).rating, 7);
	TrackRow row;
	for (const int days : {10, 10, 9}) {                   // (at most two weeks between two scans are counted)
		tree.clock += days * kDay;
		tree.scan();
	}
	EXPECT_TRUE(tree.lib.track(first, row));
	EXPECT_TRUE(tree.lib.track(second, row));
	tree.clock += 2 * kDay;
	tree.scan();
	EXPECT_FALSE(tree.lib.track(first, row));
	EXPECT_FALSE(tree.lib.track(second, row));
	EXPECT_EQ(tree.lib.gone_files().size(), 0u);
}

// --- Numbers -----------------------------------------------------------------------------------------

// Queues, state files and the converter's records name tracks, albums and playlists by their
// numbers. SQLite gives the highest ones out again once their rows are gone, and then a song still
// in the queue was another recording to the library: its plays and rating went there.
TEST(Kept, ANumberIsNeverGivenOutAgain) {
	Tree tree("numbers");
	for (int t = 1; t <= 3; ++t) {
		tree.put("first/Album/0" + std::to_string(t) + ".flac", song("First " + std::to_string(t), "First", "One", t));
		tree.put("second/Album/0" + std::to_string(t) + ".flac", song("Second " + std::to_string(t), "Second", "Two", t));
		tree.put("third/Album/0" + std::to_string(t) + ".flac", song("Third " + std::to_string(t), "Third", "Three", t));
	}
	tree.add("first");
	tree.scan();
	std::set<int64_t> tracks, albums, lists;
	const auto all_new = [&](Library& lib) {
		size_t before = tracks.size();
		const std::vector<TrackRow> now = lib.tracks_of_albums();
		for (const TrackRow& t : now) tracks.insert(t.id);
		EXPECT_EQ(now.size(), 3u);
		EXPECT_EQ(tracks.size(), before + 3);
		before = albums.size();
		for (const AlbumRow& a : lib.albums()) albums.insert(a.id);
		EXPECT_EQ(albums.size(), before + 1);
		const int64_t list = lib.add_playlist("Mine");
		EXPECT_TRUE(lists.insert(list).second);
		lib.remove_playlist(list);
	};
	all_new(tree.lib);
	tree.lib.remove_root(tree.lib.roots().at(0).id);
	tree.add("second");
	tree.scan();
	all_new(tree.lib);
	// Nor by a later start.
	tree.lib.remove_root(tree.lib.roots().at(0).id);
	Library later(tree.file);
	fs::create_directories(tree.root / "third");
	later.add_root((tree.root / "third").generic_string());
	arietta::scan(later, Tree::options());
	all_new(later);
}

// --- Measurements ------------------------------------------------------------------------------------

// A file that becomes other music while its album is measured: what was measured is not the loudness
// of what lies there now, and it is measured again. It was stored as that of the new music.
TEST(Kept, AFileChangedWhileItsAlbumIsMeasuredIsMeasuredAgain) {
	Tree tree("measured-changed");
	const auto tone = [](double seconds, double level) {
		Bytes pcm;
		for (int i = 0; i < (int)(seconds * 8000); ++i) test_files::put_le(pcm, (uint16_t)(int16_t)std::lround(32767 * level * std::sin(2 * std::numbers::pi * 997 * i / 8000)), 2);
		return test_files::wav(1, 8000, 16, pcm);
	};
	tree.put("music/Band - Album (2020)/01 - One.wav", tone(2, 0.9));
	tree.put("music/Band - Album (2020)/02 - Two.wav", tone(2, 0.9));
	tree.add("music");
	tree.scan();
	MeasureOptions options;
	options.helper = ARIETTA_PROBE_PATH;
	options.workers = 1;
	bool changed = false;
	options.progress = [&](const MeasureProgress& p) {
		if (p.tracks_done != 1 || changed) return;
		changed = true;
		tree.put("music/Band - Album (2020)/01 - One.wav", tone(3, 0.02));
		Library beside(tree.file);
		scan(beside, Tree::options());
	};
	measure_library(tree.lib, options);
	ASSERT_TRUE(changed);
	EXPECT_EQ(tree.lib.loudness_work().size(), 1u);
	EXPECT_EQ(tree.lib.loudness_count().measured, 1);
	options.progress = {};
	measure_library(tree.lib, options);
	EXPECT_TRUE(tree.lib.loudness_work().empty());
	TrackRow one;
	ASSERT_TRUE(tree.lib.track(tree.in_file("01 - One.wav").at(0).id, one));
	EXPECT_GT(one.loudness.track_gain_db, 10);
}
