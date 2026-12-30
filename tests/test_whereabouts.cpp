// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Which recording lies in which file (library/whereabouts.h), judged by what the test put there and never by what a scan says of it.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#ifdef __linux__
#include <sys/inotify.h>
#include <unistd.h>
#endif

#include "library/db.h"
#include "library/file_signature.h"
#include "library/library.h"
#include "library/names_job.h"
#include "library/player_import.h"
#include "library/scanner.h"
#include "library/tag_writer.h"
#include "ogg_flac.h"
#include "portable.h"
#include "tag_test_files.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kDay = 86400;

Bytes noise(size_t frames, unsigned seed) {
	std::minstd_rand r(seed * 7919 + 1);
	Bytes pcm(frames * 2);
	for (size_t i = 0; i < pcm.size(); i += 2) {
		const auto v = (int16_t)((int)((r() >> 8) % 16001) - 8000);
		std::memcpy(pcm.data() + i, &v, 2);
	}
	return pcm;
}

Bytes wave(size_t frames, unsigned seed, unsigned rate = 8000) { return test_files::wav(1, rate, 16, noise(frames, seed)); }
Bytes song(const std::string& title, const std::string& artist, double seconds, unsigned seed) {
	return test_files::flac_with_block(test_files::flac_verbatim(1, 8000, noise((size_t)(seconds * 8000), seed)), 4, test_files::vorbis_comments({{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", "Album"}}));
}

struct Shelf {
	fs::path root;
	std::string file;
	Library lib;
	int64_t id;
	int64_t clock = 1700000000;
	static std::string fresh(const std::string& name) {
		const fs::path dir = test_files::temp_dir() / ("where-" + name);
		std::error_code e;
		fs::remove_all(dir, e);
		fs::create_directories(dir / "music");
		fs::create_directories(dir / "aside");
		return (dir / "library.db").generic_string();
	}
	explicit Shelf(const std::string& name) : root(test_files::temp_dir() / ("where-" + name) / "music"), file(fresh(name)), lib(file) {
		id = lib.add_root(root.generic_string());
		lib.set_clock([this] { return clock; });
	}
	std::string at(const std::string& inside) const { return (root / inside).generic_string(); }
	fs::path aside(const std::string& name) const { return root.parent_path() / "aside" / name; }
	void put(const std::string& inside, const Bytes& data, int time = 0) {
		fs::create_directories((root / inside).parent_path());
		std::ofstream(root / inside, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
		timed(inside, time);
	}
	// Every change of a file gives it a time of its own, unless it is to have a certain one.
	void timed(const std::string& inside, int time = 0) {
		static int tick = 1000;
		static const fs::file_time_type base = fs::file_time_type::clock::now() - std::chrono::hours(24 * 200);
		fs::last_write_time(root / inside, base + std::chrono::seconds(10 * (time ? time : ++tick)));
	}
	void rename(const std::string& from, const std::string& to) {
		fs::create_directories((root / to).parent_path());
		fs::rename(root / from, root / to);
	}
	void swap(const std::string& a, const std::string& b) {
		fs::rename(root / a, aside("between"));
		fs::rename(root / b, root / a);
		fs::rename(aside("between"), root / b);
	}
	void tag(const std::string& inside, const std::string& title) {
		const NamesWrite w = write_names(at(inside), {{"title", title}});
		ASSERT_TRUE(w.ok) << w.problem;
		timed(inside);
	}
	ScanResult scan() {
		ScanOptions options;
		options.helper = "/nonexistent/arietta-probe";
		options.workers = 1;
		return arietta::scan(lib, options);
	}
	int64_t track(const std::string& inside) {
		for (const TrackRow& t : lib.tracks_under(id, ""))
			if (t.path == at(inside)) return t.id;
		return 0;
	}
	// All that can be said of a track, by a word that is said of no other.
	void say(const std::string& inside, const std::string& word = "ours") {
		const int64_t t = track(inside);
		ASSERT_NE(t, 0) << inside;
		lib.set_rating(t, 9);
		lib.count_play(t);
		lib.set_track_note(t, word);
		ASSERT_TRUE(lib.correct(t, "composer", word));
		scan();
	}
	// What is said at a path: the word; "" for nothing; "?" where only a part of it is; "-" where the library has nothing there.
	std::string said(const std::string& inside) {
		TrackRow t;
		const int64_t track_there = track(inside);
		if (track_there == 0 || !lib.track(track_there, t)) return "-";
		const auto put_right = lib.corrections(t.id);
		if (t.rating == 0 && t.play_count == 0 && t.note.empty() && put_right.empty()) return "";
		return t.rating == 9 && t.play_count == 1 && put_right.size() == 1 && put_right[0].second == t.note ? t.note : "?";
	}
	// The words kept of what is missing.
	std::vector<std::string> kept() {
		Db db(file);
		Statement s = db.prepare("SELECT n.text FROM notes n JOIN tracks t ON t.id = n.track JOIN files f ON f.id = t.file WHERE t.present = 0 ORDER BY n.text");
		std::vector<std::string> out;
		while (s.step()) out.push_back(s.text(0));
		return out;
	}
	// The library as one of the versions 0.6.3 to 0.6.5 leaves it (made again with the same code for its signatures).
	void of_an_older_arietta() {
		Db db(file);
		std::vector<std::pair<int64_t, std::string>> files;
		{
			Statement all = db.prepare("SELECT f.id, r.path || '/' || f.path, f.signature FROM files f JOIN roots r ON r.id = f.root WHERE f.missing_since IS NULL AND f.signature IS NOT NULL");
			while (all.step())
				if (all.text(2) == file_signature(all.text(1))) files.emplace_back(all.integer(0), all.text(1));
		}
		// (Of a file that could not be read it kept nothing.)
		db.prepare("UPDATE files SET signature = NULL, fingerprint = NULL WHERE missing_since IS NULL AND id NOT IN (SELECT file FROM tracks WHERE present = 1)").run();
		for (const auto& [id_of, path] : files) db.prepare("UPDATE files SET signature = ? WHERE id = ?").bind(1, file_signature(path, 4)).bind(2, id_of).run();
		db.prepare("DELETE FROM numbers WHERE kind LIKE 'looked %' OR kind LIKE 'partly %' OR kind LIKE 'days %' OR kind = 'counted'").run();
	}
	NamesResult would_write() { return names_plan(lib, 0, 0); }
};

const std::vector<std::string> kOurs = {"ours"}, kNone = {};

}  // namespace

// A copy of a rated file, taken in by a scan, is replaced by another recording, of the same size and time or of others, and the
// original goes in the meantime: what was said of that one does not go to what lies there now, and is there when it is back.
TEST(Whereabouts, ACopyThatWasReplacedIsNoCopy) {
	for (const int time : {7, 0}) {
		SCOPED_TRACE(time);
		Shelf s("replaced");
		s.put("a.wav", wave(8000, 1), 7);
		s.put("keep.wav", wave(4000, 4));
		s.scan();
		s.say("a.wav");
		fs::copy_file(s.root / "a.wav", s.root / "b.wav");
		s.timed("b.wav", 7);
		s.scan();
		fs::rename(s.root / "a.wav", s.aside("a.wav"));
		s.put("b.wav", wave(8000, 2), time);
		s.scan();
		EXPECT_EQ(s.said("b.wav"), "");
		EXPECT_EQ(s.kept(), kOurs);
		s.scan();
		EXPECT_EQ(s.said("b.wav"), "");
		EXPECT_EQ(s.would_write().written, 0u);
		fs::rename(s.aside("a.wav"), s.root / "a.wav");
		s.scan();
		EXPECT_EQ(s.said("a.wav"), "ours");
	}
}

// The first scan of a library an older Arietta left, after files changed their names among each other: also of small ones, which that one signed
// with their tags, and whatever their lengths.
TEST(Whereabouts, FilesOfAnOlderLibraryAtEachOthersNames) {
	for (const bool older : {true, false})
		for (const size_t frames : {8000, 8001, 160000, 176000}) {
			SCOPED_TRACE(std::to_string(frames) + (older ? ", older" : ""));
			const bool small = frames < 100000;
			Shelf s("names");
			s.put("a.wav", wave(small ? 8000 : 160000, 1));
			s.put("b.wav", wave(frames, 2));
			s.put("c.flac", song("Apple", "Ann", small ? 1 : 20, 3));
			s.put("d.flac", song("Cranberry", "Ben", small ? 1 : 20, 4));
			s.scan();
			s.say("a.wav", "a");
			s.say("c.flac", "c");
			if (older) s.of_an_older_arietta();
			s.swap("a.wav", "b.wav");
			s.swap("c.flac", "d.flac");
			for (int i = 0; i < 2; ++i) {
				s.scan();
				EXPECT_EQ(s.said("b.wav"), "a");
				EXPECT_EQ(s.said("a.wav"), "");
				EXPECT_EQ(s.said("d.flac"), "c");
				EXPECT_EQ(s.said("c.flac"), "");
			}
			EXPECT_EQ(s.kept(), kNone);
			// A gap in the numbers: one out, the next in its place, another in that one's.
			Shelf g("gap");
			g.put("1.wav", wave(8000, 1));
			g.put("2.wav", wave(8001, 2));
			g.scan();
			g.say("1.wav");
			if (older) g.of_an_older_arietta();
			fs::rename(g.root / "1.wav", g.aside("1.wav"));
			g.rename("2.wav", "1.wav");
			g.put("2.wav", wave(8002, 3));
			g.scan();
			EXPECT_EQ(g.said("1.wav"), "");
			EXPECT_EQ(g.said("2.wav"), "");
			EXPECT_EQ(g.kept(), kOurs);
			fs::rename(g.aside("1.wav"), g.root / "original.wav");
			g.scan();
			EXPECT_EQ(g.said("original.wav"), "ours");
		}
}

// Noise and silence, of one size, change their names: the noise is known at its new one, and what is said of either stays with it.
TEST(Whereabouts, SilenceAndSoundChangePlaces) {
	for (const bool older : {false, true}) {
		SCOPED_TRACE(older);
		Shelf s("silence");
		s.put("a.wav", wave(8000, 1));
		s.put("b.wav", test_files::wav(1, 8000, 16, Bytes(16000, 0)));
		s.scan();
		s.say("a.wav", "sound");
		s.say("b.wav", "silence");
		if (older) s.of_an_older_arietta();
		s.swap("a.wav", "b.wav");
		s.scan();
		EXPECT_EQ(s.said("b.wav"), "sound");
		EXPECT_EQ(s.said("a.wav"), "silence");
	}
}

// Copied to another folder, a scan, and deleted at the first place, over two versions of Arietta: with other times, another name, other
// tags in the copy.
TEST(Whereabouts, CopiedUnderOneVersionAndDeletedUnderTheNext) {
	for (const std::string how : {"another name", "another time", "other names in it"})
		for (const double seconds : {1.0, 20.0})
			for (const int older : {2, 1, 0}) {          // (so many of the scans are the older one's)
				if (older == 2 && seconds < 12 && how == "other names in it") continue;          // (signed with their names both times)
				SCOPED_TRACE(how + ", " + std::to_string(seconds) + ", older: " + std::to_string(older));
				Shelf s("versions");
				s.put("a.flac", song("Apple", "Ann", seconds, 1), 7);
				s.put("a.wav", wave((size_t)(seconds * 8000), 2), 8);
				s.put("keep.wav", wave(4000, 3));
				s.scan();
				s.say("a.flac", "flac");
				s.say("a.wav", "wav");
				if (older > 0) s.of_an_older_arietta();
				fs::create_directories(s.root / "new");
				const std::string name = how == "another time" ? "a" : "b";
				for (const std::string ending : {".flac", ".wav"}) {
					fs::copy_file(s.root / ("a" + ending), s.root / ("new/" + name + ending));
					s.timed("new/" + name + ending, how == "another name" ? ending == ".flac" ? 7 : 8 : 0);
				}
				if (how == "other names in it") s.tag("new/b.flac", "Apple, as it was sung on that evening, and at some length");
				s.scan();
				if (older == 2) s.of_an_older_arietta();
				for (const std::string ending : {".flac", ".wav"}) fs::remove(s.root / ("a" + ending));
				s.scan();
				EXPECT_EQ(s.said("new/" + name + ".flac"), "flac");
				EXPECT_EQ(s.said("new/" + name + ".wav"), "wav");
				EXPECT_EQ(s.kept(), kNone);
			}
}

// What comes to the place of a file that is gone is not that one for its size and time; and a copy that is back takes over from an
// original that has gone since.
TEST(Whereabouts, WhatIsBackAtItsPlaceIsLookedInto) {
	for (const bool typed : {false, true}) {
		SCOPED_TRACE(typed);
		Shelf s("back");
		s.put("a.flac", song("Apple", "Ann", 2, 1), 7);
		s.put("keep.wav", wave(4000, 3));
		s.scan();
		s.say("a.flac");
		fs::rename(s.root / "a.flac", s.aside("a.flac"));
		s.scan();
		if (typed) {                                                               // (then it is to be read again whatever it looks like)
			Db db(s.file);
			db.prepare("UPDATE files SET again = 1 WHERE missing_since IS NOT NULL").run();
		}
		s.put("a.flac", song("Berry", "Bob", 2, 2), 7);
		s.scan();
		EXPECT_EQ(s.said("a.flac"), "");
		EXPECT_EQ(s.kept(), kOurs);
	}
	Shelf s("copy-back");
	s.put("a.flac", song("Apple", "Ann", 2, 1));
	s.put("keep.wav", wave(4000, 3));
	s.scan();
	fs::copy_file(s.root / "a.flac", s.root / "b.flac");
	s.tag("b.flac", "Apple of another name");
	s.scan();
	s.say("a.flac");
	fs::rename(s.root / "b.flac", s.aside("b.flac"));
	s.scan();
	fs::rename(s.root / "a.flac", s.aside("a.flac"));
	s.scan();
	EXPECT_EQ(s.kept(), kOurs);
	fs::rename(s.aside("b.flac"), s.root / "b.flac");
	s.timed("b.flac");
	s.scan();
	EXPECT_EQ(s.said("b.flac"), "ours");
}

// A small file an older Arietta signed with its tags: once a scan has seen it as it was, other names may be written into it and it may be called by
// them, in one go.
TEST(Whereabouts, SmallFilesOfAnOlderLibraryAreSignedAnew) {
	Shelf s("small");
	s.put("a.flac", song("Apple", "Ann", 3, 1));
	s.put("b.flac", song("Berry", "Bob", 20, 2));
	s.scan();
	s.say("a.flac", "a");
	s.say("b.flac", "b");
	s.of_an_older_arietta();
	EXPECT_EQ(s.scan().unchanged, 2u);
	EXPECT_EQ(signature_kind(s.lib.signature_of(s.track("a.flac"))), kSignatureKind);
	EXPECT_EQ(signature_kind(s.lib.signature_of(s.track("b.flac"))), 4);          // (which can be compared as it is)
	for (const std::string name : {"a", "b"}) {
		s.tag(name + ".flac", "Cherry in disguise");
		s.rename(name + ".flac", name + " again.flac");
	}
	s.scan();
	EXPECT_EQ(s.said("a again.flac"), "a");
	EXPECT_EQ(s.said("b again.flac"), "b");
	EXPECT_EQ(s.kept(), kNone);
}

#ifndef _WIN32
// A file that is back under its name and cannot be opened at that moment is not forgotten in that scan, though it has been away
// for long; nor is one that may lie, unreadable, under a new name.
TEST(Whereabouts, WhatCannotBeOpenedIsNotForgotten) {
	if (::getuid() == 0) GTEST_SKIP() << "to root every file is open";
	for (const std::string back : {"a.wav", "b.wav"}) {
		SCOPED_TRACE(back);
		Shelf s("shut");
		s.put("a.wav", wave(8000, 1));
		s.put("keep.wav", wave(4000, 3));
		s.scan();
		s.say("a.wav");
		fs::rename(s.root / "a.wav", s.aside("a.wav"));
		for (const int days : {1, 10, 10, 9}) s.clock += days * kDay, s.scan();
		EXPECT_EQ(s.kept(), kOurs);
		fs::rename(s.aside("a.wav"), s.root / back);
		s.timed(back);
		fs::permissions(s.root / back, fs::perms::none);
		s.clock += 2 * kDay;
		s.scan();
		EXPECT_EQ(s.kept(), kOurs);
		fs::permissions(s.root / back, fs::perms::owner_all);
		s.clock += kDay;
		s.scan();
		EXPECT_EQ(s.said(back), "ours");
	}
}

// A link whose file the system can say nothing of for a while is neither gone nor forgotten.
TEST(Whereabouts, ALinkOfWhichNothingCanBeSaid) {
	if (::getuid() == 0) GTEST_SKIP() << "to root every folder is open";
	Shelf s("link");
	const fs::path locked = s.aside("locked");
	fs::create_directories(locked);
	s.put("../aside/locked/target.wav", wave(8000, 1));
	fs::create_symlink(locked / "target.wav", s.root / "a.wav");
	s.put("keep.wav", wave(4000, 3));
	s.scan();
	s.say("a.wav");
	fs::permissions(locked, fs::perms::none);
	for (const int days : {1, 10, 10, 12}) {
		s.clock += days * kDay;
		const ScanResult r = s.scan();
		EXPECT_EQ(r.missing, 0u);
		EXPECT_EQ(r.unseen, std::vector<std::string>{s.at("a.wav")});
	}
	EXPECT_EQ(s.said("a.wav"), "ours");
	fs::permissions(locked, fs::perms::owner_all);
	EXPECT_EQ(s.scan().unchanged, 2u);
	EXPECT_EQ(s.said("a.wav"), "ours");
}

// Two files of one size and time changed their names, and the scan after it can read neither: it does not count as one that has looked, and
// the next that can finds them.
TEST(Whereabouts, AScanThatCouldNotLookDoesNotCountAsOne) {
	if (::getuid() == 0) GTEST_SKIP() << "to root every file is open";
	Shelf s("looked");
	s.put("a.wav", wave(8000, 1), 7);
	s.put("b.wav", wave(8000, 2), 7);
	s.scan();
	s.say("a.wav");
	const int64_t looked = s.lib.looked_at(s.id);
	EXPECT_GT(looked, 0);
	s.swap("a.wav", "b.wav");
	for (const std::string name : {"a.wav", "b.wav"}) fs::permissions(s.root / name, fs::perms::none);
	s.lib.set_looked_at(s.id, looked - 100);
	s.scan();
	EXPECT_EQ(s.lib.looked_at(s.id), looked - 100);
	EXPECT_TRUE(s.lib.partly_looked_at(s.id));
	for (const std::string name : {"a.wav", "b.wav"}) fs::permissions(s.root / name, fs::perms::owner_all);
	s.scan();
	EXPECT_EQ(s.said("b.wav"), "ours");
	EXPECT_EQ(s.said("a.wav"), "");
	EXPECT_FALSE(s.lib.partly_looked_at(s.id));
	// A look that lies ahead of today was made by a wrong clock, and says nothing either.
	s.swap("a.wav", "b.wav");
	s.lib.set_looked_at(s.id, (int64_t)std::time(nullptr) + 400 * kDay);
	s.scan();
	EXPECT_EQ(s.said("a.wav"), "ours");
	EXPECT_LE(s.lib.looked_at(s.id), (int64_t)std::time(nullptr));
}
#endif

// A scan while a file is replaced finds a few bytes there, which cannot be read; the next finds another song. The one from before is
// known again wherever it turns up.
TEST(Whereabouts, AScanWhileAFileIsReplaced) {
	for (const bool older : {false, true})
		for (const double seconds : {1.0, 20.0}) {
			SCOPED_TRACE(std::to_string(seconds) + (older ? ", older" : ""));
			Shelf s("part");
			s.put("a.flac", song("Apple", "Ann", seconds, 1));
			s.scan();
			s.say("a.flac");
			if (older) s.of_an_older_arietta();
			fs::rename(s.root / "a.flac", s.aside("a.flac"));
			const std::string part = "partial";
			s.put("a.flac", Bytes(part.begin(), part.end()));
			s.scan();
			EXPECT_EQ(s.kept(), kOurs);
			s.put("a.flac", song("Berry", "Bob", 40, 2));
			s.scan();
			EXPECT_EQ(s.said("a.flac"), "");
			fs::rename(s.aside("a.flac"), s.root / "other.flac");
			s.scan();
			EXPECT_EQ(s.said("other.flac"), "ours");
			EXPECT_EQ(s.said("a.flac"), "");
		}
}

// Another part of a work under a part's name: "Part 10" is not "Part 1" spelt otherwise. A remaster is.
TEST(Whereabouts, APartOfAnotherNumberIsAnotherSong) {
	const struct {
		const char *was, *is;
		bool same;
	} pairs[] = {{"Part 1", "Part 10", false}, {"Part 1", "Part 2", false}, {"Intro", "Intro 2", false}, {"Song", "Song (2011 Remaster)", true}, {"Part 1", "Part 1 (live)", true}, {"Songe", "Song", true}};
	for (const auto& [was, is, same] : pairs) {
		SCOPED_TRACE(std::string(was) + " / " + is);
		Shelf s("parts");
		s.put("a.flac", song(was, "Ann", 40, 1));
		s.scan();
		s.say("a.flac");
		fs::rename(s.root / "a.flac", s.aside("a.flac"));
		s.put("a.flac", song(is, "Ann", 3, 2));
		s.scan();
		EXPECT_EQ(s.said("a.flac"), same ? "ours" : "");
		EXPECT_EQ(s.kept(), same ? kNone : kOurs);
		EXPECT_EQ(s.would_write().written, 0u);
		if (same) continue;
		fs::rename(s.aside("a.flac"), s.root / "other.flac");
		s.scan();
		EXPECT_EQ(s.said("other.flac"), "ours");
	}
}

// One scan with a date far ahead counts as a day, so that what went the week before is not forgotten for it.
TEST(Whereabouts, OneWrongDateForgetsNothing) {
	Shelf s("date");
	const int64_t first = s.clock;
	s.put("a.wav", wave(8000, 1));
	s.put("keep.wav", wave(4000, 3));
	s.scan();
	s.say("a.wav");
	fs::remove(s.root / "a.wav");
	for (const int day : {1, 11, 20, 400, 21, 25, -9000, 27}) {
		s.clock = first + day * kDay;
		s.scan();
		EXPECT_EQ(s.kept(), kOurs) << day;
	}
	for (const int day : {36, 45}) s.clock = first + day * kDay, s.scan();
	EXPECT_EQ(s.kept(), kNone);
}

// An entry of a playlist whose song went, and at whose path another lies: that one is not it, neither while the library knows what lay there nor once
// it has forgotten that; in the list, and in the files it is written as.
TEST(Whereabouts, APlaylistsEntryIsNotWhatLiesAtItsPathNow) {
	Shelf s("entry");
	s.put("a.flac", song("Apple", "Ann", 20, 1));
	s.put("keep.wav", wave(4000, 3));
	s.scan();
	const int64_t list = s.lib.add_playlist("Mix");
	s.lib.add_to_playlist(list, {PlaylistAddition{s.track("a.flac"), {}, {}, {}, {}, 0}});
	fs::rename(s.root / "a.flac", s.aside("a.flac"));
	s.put("a.flac", song("Berry", "Bob", 3, 2));
	for (int i = 0; i < 6; ++i) {
		s.scan();
		const auto entries = s.lib.playlist_entries(list);
		ASSERT_EQ(entries.size(), 1u);
		EXPECT_FALSE(entries[0].there) << i;
		s.clock += 9 * kDay;
		s.put("new " + std::to_string(i) + ".wav", wave(1000, 50 + (unsigned)i));
	}
	EXPECT_EQ(s.lib.summary().missing_files, 0);
	fs::rename(s.aside("a.flac"), s.root / "a.flac");
	s.scan();
	EXPECT_TRUE(s.lib.playlist_entries(list)[0].there);
}

// Another player's record names a song by its path: that very path counts before one that is spelt alike, also where
// the first is away just now; and one whose title and artist are others is not it.
TEST(Whereabouts, AnImportGoesByThePathAsItIsWritten) {
	Shelf s("import");
	s.put("a.flac", song("Apple", "Ann", 20, 1));
	s.put("A.flac", song("Berry", "Bob", 3, 2));
	if (!fs::exists(s.root / "a.flac") || fs::file_size(s.root / "a.flac") == fs::file_size(s.root / "A.flac")) GTEST_SKIP() << "this disk takes capitals and small letters for the same";
	s.scan();
	fs::rename(s.root / "a.flac", s.aside("a.flac"));
	s.scan();
	const auto record = [&](const std::string& name) {
		PlayerRecord r;
		r.kind = "rhythmbox";
		ImportedTrack song;
		song.path = s.at(name);
		song.title = "Apple";
		song.artist = "Ann";
		song.rating = 8;
		song.plays = 17;
		r.tracks.push_back(song);
		return r;
	};
	EXPECT_EQ(s.lib.import_player(record("a.flac"), true).matched, 1);
	// Spelt like both: the names say which.
	EXPECT_EQ(s.lib.import_player(record("Á.flac"), true).matched, 1);
	TrackRow t;
	ASSERT_TRUE(s.lib.track(s.track("A.flac"), t));
	EXPECT_EQ(t.rating, 0);
	EXPECT_EQ(t.play_count, 0);
	fs::rename(s.aside("a.flac"), s.root / "a.flac");
	s.scan();
	ASSERT_TRUE(s.lib.track(s.track("a.flac"), t));
	EXPECT_EQ(t.rating, 8);
	EXPECT_EQ(t.play_count, 17);
}

// Where a signature does not look at all of the music, it does not say that two files hold the same: an MP4 file in fragments is
// signed by all of them, and samples with their form.
TEST(FileSignature, OfAllOfTheMusicAndItsForm) {
	const auto atom = [](const std::string& name, const Bytes& data) {
		Bytes out;
		const uint32_t size = (uint32_t)data.size() + 8;
		for (int i = 3; i >= 0; --i) out.push_back((uint8_t)(size >> (8 * i)));
		out.insert(out.end(), name.begin(), name.end());
		out.insert(out.end(), data.begin(), data.end());
		return out;
	};
	const auto fragmented = [&](const std::vector<unsigned>& sounds, size_t head) {
		Bytes file = atom("ftyp", Bytes(16, 'M'));
		const auto add = [&](const Bytes& more) { file.insert(file.end(), more.begin(), more.end()); };
		add(atom("moov", Bytes(head, 'h')));
		for (size_t i = 0; i < sounds.size(); ++i) add(atom("moof", Bytes(100, (uint8_t)i))), add(atom("mdat", noise(i == 0 ? 3000 : 2000, sounds[i])));
		return test_files::write_file("fragments-" + std::to_string(sounds.back()) + "-" + std::to_string(sounds.size()) + "-" + std::to_string(head) + ".m4a", file);
	};
	std::vector<unsigned> one, other;
	for (unsigned i = 0; i < 60; ++i) one.push_back(i), other.push_back(i == 0 ? 0 : 100 + i);
	const FileSignature a = sign_file(fragmented(one, 500));
	EXPECT_TRUE(a.strong);
	EXPECT_EQ(sign_file(fragmented(one, 70000)).text, a.text);                 // (other names in it)
	EXPECT_NE(sign_file(fragmented(other, 500)).text, a.text);
	EXPECT_NE(sign_file(fragmented({0, 1}, 500)).text, sign_file(fragmented({0, 101}, 500)).text);
	EXPECT_FALSE(sign_file(fragmented(one, 500), 4).strong);                   // (the kind before looked at the largest alone)
	const std::string slow = test_files::write_file("rate-8.wav", wave(160000, 1, 8000)), fast = test_files::write_file("rate-32.wav", wave(160000, 1, 32000));
	EXPECT_NE(file_signature(slow), file_signature(fast));
	EXPECT_NE(file_signature(test_files::write_file("rate-64.dsf", test_files::dsf(2, noise(200000, 1)))), file_signature(test_files::write_file("rate-128.dsf", test_files::dsf(2, noise(200000, 1), 5644800))));
	EXPECT_NE(file_signature(test_files::write_file("rate-64.dff", test_files::dsdiff_plain(2, noise(200000, 1)))), file_signature(test_files::write_file("rate-128.dff", test_files::dsdiff_plain(2, noise(200000, 1), 5644800))));
	// As several sizes at one reading, what each would be by itself.
	for (const std::string& path : {slow, fragmented(one, 500), test_files::write_file("as.flac", song("Apple", "Ann", 30, 1))}) {
		const std::vector<int64_t> sizes = {300000, (int64_t)fs::file_size(path), 100, 250000, (int64_t)fs::file_size(path) + 77};
		const std::vector<FileSignature> all = sign_file_as(path, sizes);
		for (size_t i = 0; i < sizes.size(); ++i) {
			const FileSignature alone = sign_file(path, 4, sizes[i]);
			EXPECT_EQ(all[i].text, alone.text) << path << " " << sizes[i];
			EXPECT_EQ(all[i].strong, alone.strong) << path << " " << sizes[i];
		}
	}
}

#ifdef __linux__
// A library of an older Arietta, all of its files as long as one another, written to and called otherwise at once: each is opened a few times
// and not once for every other, and the scan can be stopped meanwhile.
TEST(Whereabouts, FilesOfOneLengthAreNotComparedByOpeningEachForEach) {
	Shelf s("many");
	const auto padded = [](unsigned seed, size_t more) {
		Bytes data = wave(144000, seed);
		const std::string mark = "JUNK";
		data.insert(data.end(), mark.begin(), mark.end());
		for (int i = 0; i < 4; ++i) data.push_back((uint8_t)(more >> (8 * i)));
		data.insert(data.end(), more, 0);
		const auto size = (uint32_t)data.size() - 8;
		std::memcpy(data.data() + 4, &size, 4);
		return data;
	};
	constexpr unsigned count = 60;
	for (unsigned i = 0; i < count; ++i) s.put(std::to_string(i) + ".wav", padded(i + 1, 2 * i));
	s.scan();
	{
		Library::Together change(s.lib);
		for (unsigned i = 0; i < count; ++i) s.lib.set_track_note(s.track(std::to_string(i) + ".wav"), "word " + std::to_string(i));
		change.done();
	}
	s.of_an_older_arietta();
	for (unsigned i = 0; i < count; ++i) fs::remove(s.root / (std::to_string(i) + ".wav")), s.put("b" + std::to_string(i) + ".wav", padded(i + 1, 2 * i + 500));
	const int watch = ::inotify_init1(IN_NONBLOCK);
	ASSERT_GE(watch, 0);
	ASSERT_GE(::inotify_add_watch(watch, s.root.c_str(), IN_OPEN), 0);
	EXPECT_EQ(s.scan().moved, (size_t)count);
	int opened = 0;
	alignas(inotify_event) char buffer[65536];
	for (ssize_t n; (n = ::read(watch, buffer, sizeof buffer)) > 0;)
		for (ssize_t at = 0; at < n;) {
			const auto* e = (const inotify_event*)(buffer + at);
			opened += !(e->mask & IN_ISDIR);
			at += (ssize_t)(sizeof(inotify_event) + e->len);
		}
	::close(watch);
	EXPECT_LT(opened, (int)count * 20);
	for (unsigned i = 0; i < count; ++i) {
		TrackRow t;
		ASSERT_TRUE(s.lib.track(s.track("b" + std::to_string(i) + ".wav"), t));
		EXPECT_EQ(t.note, "word " + std::to_string(i));
	}
}
#endif

namespace {

// A made-up listener. The truth is which recording's samples the test has put at which path (`now`), and for which recording each word
// was said (`words`): both are the test's own, and after each scan the library is held against them.
class Listener {
public:
	Listener(unsigned seed, const std::string& name) : s_(name), r_(seed * 2654435761u + 17) {
		for (const std::string folder : {"A", "B"}) fs::create_directories(s_.root / folder);
		// (A folder with nothing in it could be the place of a disk that is not there.)
		for (const std::string folder : {"", "A/", "B/"}) s_.put(folder + "stays.wav", wave(3000, 1));
		list_ = s_.lib.add_playlist("Mix");
		older_ = n(0, 1) ? n(1, 4) : 0;
	}

	// Empty if all went as it should; else what did not.
	std::string live() {
		try {
			go_on();
		} catch (const std::exception& e) {
			wrong_ += std::string("\n") + e.what();
		}
		return wrong_.empty() ? "" : wrong_ + "\nwhat was done:" + story_;
	}

private:
	void go_on() {
		for (int i = n(3, 6); i > 0; --i) put_new(name());
		look(false);
		for (int round = n(6, 9); round > 0 && wrong_.empty(); --round) {
			for (int i = n(1, 4); i > 0; --i) one_thing();
			while (n(0, 4) == 0 && wrong_.empty()) look(true);
			if (wrong_.empty()) look(false);
		}
	}

	struct Recording {
		std::string kind;              // .wav, .flac, .oga; "": some bytes that are no music
		int frames = 0;
		bool silent = false;
		bool known = false;            // a scan that could look at everything has read it
		bool signed_older = false;     // the library has an older Arietta's signature of it, or had
		bool blurred = false;          // a small one was written to before a version that knows its music alone had seen it
	};
	struct Lies {
		int recording = 0;
		std::string title, artist;     // what the file says
		int from = 0, until = 0;       // the scans one of which took it in: more than one where some could not look at everything
	};
	struct Word {
		int of = 0;                    // the recording it was said of
		std::string at;                // where the library had it last; "" while it is missing
		std::string last;              // and then where it had it before
		Lies lay;                      // and what lay there
		bool unclear = false;          // it went, and which of several files is it cannot be said
		bool rival = false;            // something else was said of the same recording at another place
		bool spoilt = false;           // some bytes that are no music were put over it
		int64_t entry = 0;
	};

	int n(int from, int to) { return from + (int)(r_() % (unsigned)(to - from + 1)); }
	template <typename T>
	const T& any(const std::vector<T>& of) { return of[(size_t)n(0, (int)of.size() - 1)]; }
	void tell(const std::string& what) { story_ += "\n  " + what; }
	std::string letters(int count) {
		std::string out;
		for (int i = 0; i < count; ++i) out += (char)('a' + n(0, 25));
		return out;
	}
	std::string name() { return std::string(1, (char)('A' + n(0, 1))) + "/" + std::to_string(n(1, 9)); }
	std::string ending(const std::string& path) const { return fs::path(path).extension().generic_string(); }
	std::vector<std::string> paths(const std::string& kind = {}) const {
		std::vector<std::string> out;
		for (const auto& [path, lies] : now_)
			if (kind.empty() || ending(path) == kind) out.push_back(path);
		return out;
	}

	Bytes sound(int recording) const {
		const Recording& r = recordings_[(size_t)recording];
		return r.silent ? Bytes((size_t)r.frames * 2, 0) : noise((size_t)r.frames, 1000 + (unsigned)recording);
	}
	Bytes bytes(const Lies& lies) {
		const Recording& r = recordings_[(size_t)lies.recording];
		if (r.kind.empty()) return Bytes((size_t)r.frames, 'x');
		const Bytes pcm = sound(lies.recording);
		if (r.kind == ".wav") return test_files::wav(1, 8000, 16, pcm);
		if (r.kind == ".oga") {
			std::vector<int16_t> samples(pcm.size() / 2);
			std::memcpy(samples.data(), pcm.data(), pcm.size());
			samples.resize(samples.size() / 2 * 2);
			// (What makes it gives the stream another number each time: a file that comes back is the one that went.)
			Bytes& made = made_[{lies.recording, lies.title + "/" + lies.artist}];
			if (made.empty()) made = test_files::ogg_flac(samples, 8000, lies.title, lies.artist);
			return made;
		}
		return test_files::flac_with_block(test_files::flac_verbatim(1, 8000, pcm), 4, test_files::vorbis_comments({{"TITLE", lies.title}, {"ARTIST", lies.artist}, {"ALBUM", "Album"}}));
	}
	int new_recording(const std::string& kind) {
		Recording r;
		r.kind = kind;
		// (Lengths that come again and again, so that sizes do; now and then one that is some frames longer, and one of minutes.)
		static const int seconds[] = {1, 1, 2, 3, 12, 20, 20, 21, 33};
		r.frames = n(0, 40) == 0 ? 8000 * 100 : 8000 * seconds[n(0, 8)] + (n(0, 3) == 0 ? n(1, 3) : 0);
		if (n(0, 7) == 0) {
			// (Of one length all silence is the same: each has its own.)
			r.silent = true;
			r.frames = 8000 + 4 * (int)recordings_.size();
		}
		recordings_.push_back(r);
		return (int)recordings_.size() - 1;
	}
	void write(const std::string& path, const Lies& lies, int time) {
		s_.put(path, bytes(lies), time);
		now_[path] = lies;
	}
	// Times are of a few kinds: files copied or unpacked together share theirs.
	int some_time() { return n(0, 1) ? n(1, 3) : 0; }
	void put_new(const std::string& stem, const std::string& kind_or_any = {}) {
		const std::string kind = !kind_or_any.empty() ? kind_or_any : ogg_ && n(0, 5) == 0 ? ".oga" : n(0, 1) ? ".wav" : ".flac";
		Lies lies;
		lies.recording = new_recording(kind);
		if (kind != ".wav") lies.title = letters(8), lies.artist = letters(8);
		tell("new: " + std::to_string(lies.recording) + (recordings_.back().silent ? " (silence)" : "") + " of " + std::to_string(recordings_.back().frames) + " frames at " + stem + kind + (now_.count(stem + kind) ? ", over " + std::to_string(now_[stem + kind].recording) : ""));
		write(stem + kind, lies, some_time());
	}
	void move(const std::string& from, const std::string& to) {
		s_.rename(from, to);
		now_[to] = now_.at(from);
		now_.erase(from);
	}
	std::string shown(const std::string& path) const { return path + " (" + std::to_string(now_.at(path).recording) + ")"; }
	void tag(const std::string& path) {
		Lies& lies = now_.at(path);
		const std::string kind = recordings_[(size_t)lies.recording].kind;
		if (kind != ".flac" && kind != ".oga") return;
		lies.title = letters(n(0, 1) ? 8 : 40);
		if (n(0, 1)) lies.artist = letters(8);
		tell("other names in " + shown(path));
		s_.put(path, bytes(lies), some_time());
		// (Of a small one the older kind of signature holds the tags, and an Ogg file's pages are numbered anew.)
		if ((older_ > 0 || recordings_[(size_t)lies.recording].signed_older) && (kind == ".oga" || fs::file_size(s_.root / path) < 200000)) recordings_[(size_t)lies.recording].blurred = true;
	}

	void one_thing() {
		const std::vector<std::string> all = paths();
		const int what = n(1, 100);
		if (what <= 12 || all.empty()) {
			put_new(name());
		} else if (what <= 26) {
			const std::string from = any(all), to = name() + ending(from);
			if (to == from) return;
			if (n(0, 2) == 0) tag(from);
			tell(shown(from) + " is called " + to + (now_.count(to) ? ", over " + std::to_string(now_[to].recording) : ""));
			move(from, to);
		} else if (what <= 44) {
			// Names go round among some of a kind; or the last stays out, and there is a gap.
			std::vector<std::string> round = paths(ending(any(all)));
			std::shuffle(round.begin(), round.end(), r_);
			if (round.size() < 2) return;
			round.resize((size_t)n(2, std::min(4, (int)round.size())));
			const bool gap = n(0, 2) == 0;
			std::string told = gap ? "out: " + shown(round[0]) + ", and into the gap" : "names go round:";
			const Lies first = now_.at(round[0]);
			fs::rename(s_.root / round[0], s_.aside("first"));
			for (size_t i = 0; i + 1 < round.size(); ++i) told += " " + shown(round[i + 1]), move(round[i + 1], round[i]);
			tell(told);
			if (!gap) {
				fs::rename(s_.aside("first"), s_.root / round.back());
				now_[round.back()] = first;
			} else {
				away_.push_back(first);
				if (n(0, 1)) put_new(round.back().substr(0, round.back().rfind('.')), ending(round.back()));
			}
		} else if (what <= 58) {
			const std::string from = any(all), to = name() + ending(from);
			if (to == from) return;
			tell(shown(from) + " is copied to " + to + (now_.count(to) ? ", over " + std::to_string(now_[to].recording) : ""));
			const Lies lies = now_.at(from);
			fs::copy_file(s_.root / from, s_.root / to, fs::copy_options::overwrite_existing);
			now_[to] = lies;
			if (n(0, 1)) fs::last_write_time(s_.root / to, fs::last_write_time(s_.root / from));
			else s_.timed(to);
			if (n(0, 3) == 0) tag(to);
		} else if (what <= 70) {
			const std::string path = any(all);
			tell("out: " + shown(path));
			away_.push_back(now_.at(path));
			fs::remove(s_.root / path);
			now_.erase(path);
		} else if (what <= 80 && !away_.empty()) {
			const Lies lies = any(away_);
			if (recordings_[(size_t)lies.recording].kind.empty()) return;
			const std::string to = name() + recordings_[(size_t)lies.recording].kind;
			tell("back: " + std::to_string(lies.recording) + " at " + to + (now_.count(to) ? ", over " + std::to_string(now_[to].recording) : ""));
			write(to, lies, some_time());
		} else if (what <= 88) {
			const std::string path = any(all);
			put_new(path.substr(0, path.rfind('.')), ending(path));
		} else if (what <= 93) {
			tag(any(all));
		} else if (what <= 96) {
			// Another program is at it: a few bytes for now.
			const std::string path = any(all);
			tell("a few bytes over " + shown(path));
			away_.push_back(now_.at(path));
			Lies lies;
			lies.recording = (int)recordings_.size();
			recordings_.emplace_back().frames = n(1, 90);
			write(path, lies, 0);
		} else {
			// Cut short, a recording without names is another one.
			const std::string path = any(paths());
			if (ending(path) != ".wav" || recordings_[(size_t)now_.at(path).recording].kind.empty()) return;
			tell("cut short: " + shown(path));
			Lies lies;
			lies.recording = new_recording(".wav");
			recordings_.back().silent = false;
			write(path, lies, 0);
		}
	}

	// One that looks to a scan as it did before is not read: that is what sizes and times are for. (Where several look alike they are looked into.)
	void no_quiet_changes() {
		for (const auto& [path, lies] : now_) {
			const auto before = stats_.equal_range(path);
			const std::pair<int64_t, fs::file_time_type> is = {(int64_t)fs::file_size(s_.root / path), fs::last_write_time(s_.root / path)};
			bool quiet = false;
			for (auto at = before.first; at != before.second; ++at) quiet = quiet || (at->second.stat == is && at->second.recording != lies.recording);
			if (quiet && alike_[is].size() < 2) s_.timed(path), tell("(another time for " + path + ")");
		}
	}

	void look(bool shaky) {
		no_quiet_changes();
		++scan_;
		// The library's own day: an hour or some on, or anywhere. (An older Arietta believes any date.)
		if (older_ == 0 && jumps_ < 6 && n(0, 9) == 0) ++jumps_, s_.clock += n(-3000, 9000) * kDay, tell("the date is another");
		else s_.clock += n(1, 6) * 3600;
		std::set<std::string> shut;
		int stop = -1;
#ifndef _WIN32
		if (shaky && ::getuid() != 0 && n(0, 2)) {
			for (const auto& [path, lies] : now_)
				if (n(0, 2) == 0) shut.insert(path), fs::permissions(s_.root / path, fs::perms::none);
			if (n(0, 3) == 0) {
				for (const std::string folder : {"A", "B"})
					if (n(0, 1) && fs::exists(s_.root / folder)) shut.insert(folder), fs::permissions(s_.root / folder, fs::perms::none);
			}
		}
#endif
		if (shaky && shut.empty()) stop = n(0, 12);
		ScanOptions options;
		options.helper = "/nonexistent/arietta-probe";
		options.workers = 1;
		int polls = 0;
		if (stop >= 0) options.cancelled = [&] { return polls++ >= stop; };
		const ScanResult r = arietta::scan(s_.lib, options);
		for (const std::string folder : {"A", "B"})
			if (shut.count(folder)) fs::permissions(s_.root / folder, fs::perms::owner_all);
		std::string told;
		for (const std::string& path : shut) fs::permissions(s_.root / path, fs::perms::owner_all), told += " " + path;
		const bool whole = !r.cancelled && shut.empty();
		tell("scan " + std::to_string(scan_) + (r.cancelled ? ", stopped" : "") + (shut.empty() ? "" : ", shut:" + told));
		check(whole);
		if (!wrong_.empty()) return;
		if (older_ > 0 && --older_ >= 0) {
			tell("(as an older Arietta leaves it)");
			s_.of_an_older_arietta();
			for (const auto& [path, lies] : now_) recordings_[(size_t)lies.recording].signed_older = true;
		}
		if (whole && wrong_.empty())
			for (int i = n(0, 3); i > 0; --i) say();
	}

	// Two that name what they are, are called otherwise, and are not as long as one another.
	bool contradict(const Lies& a, const Lies& b) const {
		const double x = recordings_[(size_t)a.recording].frames / 8000.0, y = recordings_[(size_t)b.recording].frames / 8000.0;
		if (recordings_[(size_t)a.recording].kind == ".oga" || recordings_[(size_t)b.recording].kind == ".oga") return false;        // (these do not say how long they are)
		return !a.title.empty() && !b.title.empty() && a.title != b.title && std::max(x, y) - std::min(x, y) > 8 + 0.03 * std::max(x, y);
	}

	void check(bool whole) {
		const auto fault = [&](const std::string& what) { wrong_ += "\n" + what; };
		// Where each recording lies, by the bytes.
		std::map<int, std::vector<std::string>> lies_in;
		std::map<int, Lies> moved;                     // (one that has another path now came when it came)
		for (const auto& [path, was] : found_)
			if (const auto is = now_.find(path); is == now_.end() || is->second.recording != was.recording) {
				Lies& when = moved.emplace(was.recording, was).first->second;
				when.from = std::min(when.from, was.from), when.until = std::max(when.until, was.until);
			}
		for (auto& [path, lies] : now_) {
			lies_in[lies.recording].push_back(path);
			if (const auto was = found_.find(path); was != found_.end() && was->second.recording == lies.recording) lies.from = was->second.from, lies.until = was->second.until;
			else if (moved.count(lies.recording)) lies.from = moved[lies.recording].from, lies.until = whole ? moved[lies.recording].until : kNever;
			else lies.from = scan_, lies.until = kNever;
			if (whole && lies.until == kNever) lies.until = scan_;
			// (An older Arietta keeps nothing of a file that it could not read.)
			if (older_ > 0 && recordings_[(size_t)lies.recording].kind.empty()) {
				if (const auto was = found_.find(path); was != found_.end()) recordings_[(size_t)was->second.recording].blurred = true;
				for (const auto& [text, w] : words_)
					if (w.last == path) recordings_[(size_t)w.of].blurred = true;
			}
		}
		// What the library says, by the words.
		struct Row {
			std::string path, note;
			int rating;
			bool present;
			int64_t id;
		};
		std::multimap<std::string, Row> rows;
		rows_.clear();
		std::set<std::string> there;
		size_t typed_at_their_own = 0;
		{
			Db db(s_.file);
			Statement q = db.prepare("SELECT f.path, COALESCE(n.text, ''), COALESCE(t.rating, 0), t.present, t.id, COALESCE(f.signature, ''), f.came FROM tracks t JOIN files f ON f.id = t.file LEFT JOIN notes n ON n.track = t.id");
			while (q.step()) {
				Row row{q.text(0), q.text(1), (int)q.integer(2), q.integer(3) != 0, q.integer(4)};
				if (row.present) there.insert(row.path);
				rows_ += "\n  " + row.path + (row.present ? " " : " (missing) ") + row.note + " " + q.text(5).substr(0, 8) + " came " + std::to_string(q.integer(6));
				if (row.note.empty() != (row.rating == 0)) fault("at " + row.path + " only a part of what was said is left");
				if (!row.note.empty()) rows.emplace(row.note, row);
			}
		}
		if (whole)
			for (const auto& [path, lies] : now_)
				if (!recordings_[(size_t)lies.recording].kind.empty() && !there.count(path)) fault(path + " is not in the library");
		const std::vector<PlaylistEntry> mix = s_.lib.playlist_entries(list_);
		for (auto& [text, w] : words_) {
			const std::string who = "\"" + text + "\", said of " + std::to_string(w.of) + ", ";
			if (rows.count(text) != 1) {
				fault(who + (rows.count(text) == 0 ? "is lost" : "is there more than once"));
				continue;
			}
			const Row& row = rows.find(text)->second;
			const std::vector<std::string> in = lies_in[w.of];
			std::string at;
			if (row.present) {
				const auto lies = now_.find(row.path);
				// (What a stopped or a hindered scan has not looked at may be as it was.)
				if (lies == now_.end()) {
					if (whole) fault(who + "is at " + row.path + ", where nothing lies");
				} else if (lies->second.recording != w.of) {
					const Recording& other = recordings_[(size_t)lies->second.recording];
					const bool unseen = !whole && row.path == w.at && !(found_.count(row.path) && found_.at(row.path).recording != w.of && last_whole_);
					// It goes on at its own path to what lies there now, where that may be the same song in a better file: not if it is known, nor if the
					// recording lies elsewhere, nor if the names contradict.
					const bool back = w.at.empty() && row.path == w.last && (w.spoilt || std::abs(other.frames - recordings_[(size_t)w.of].frames) <= 160);
					const bool may = (row.path == w.at || back) && (!other.known || other.silent || other.blurred || other.kind.empty()) && (in.empty() || recordings_[(size_t)w.of].silent || recordings_[(size_t)w.of].blurred || !whole) &&
					                 !contradict(w.lay, lies->second);
					if (may && !other.kind.empty()) {
						if (whole) tell("(" + text + " goes on with " + std::to_string(lies->second.recording) + ")"), w.of = lies->second.recording, w.unclear = true, others_.insert(text);
						at = row.path;
					} else if (!unseen) {
						fault(who + "is at " + row.path + ", where " + std::to_string(lies->second.recording) + " lies");
					}
				} else {
					at = row.path;
				}
				const auto put_right = s_.lib.corrections(row.id);
				if (!others_.count(text) && (put_right.size() != 1 || put_right[0].second != text)) fault(who + "is without its correction");
				typed_at_their_own += lies != now_.end() && lies->second.recording == w.of;
			}
			if (now_.count(w.last) && recordings_[(size_t)now_.at(w.last).recording].kind.empty()) w.spoilt = true;
			if (whole) {
				const Recording& own = recordings_[(size_t)w.of];
				if (at.empty()) {
					// It went. Which of several it is, or whether what was there all along is a copy of it, nobody can say.
					if (in.size() > 1) w.unclear = true;
					if (!w.at.empty()) {
						if (in.size() == 1 && now_.at(in[0]).from <= w.lay.until) w.unclear = true;
					}
					if (in.size() == 1 && !w.unclear && !w.rival && !own.silent && !own.blurred) fault(who + "is missing, and lies in " + in[0] + " since " + std::to_string(now_.at(in[0]).from) + " (it was at " + w.last + " since " + std::to_string(w.lay.until) + ")");
				} else {
					w.unclear = w.spoilt = false;
					w.lay = now_.at(at);
				}
				w.at = at;
				if (!at.empty()) w.last = at;
			}
			for (const PlaylistEntry& e : mix) {
				if (e.id != w.entry || !e.there || !whole) continue;
				const std::string path = fs::path(e.track.path).lexically_relative(s_.root).generic_string();
				if (!now_.count(path) || now_.at(path).recording != w.of) fault("the playlist takes " + path + " for " + std::to_string(w.of));
			}
		}
		// What the library knows of a recording goes with it where something else goes on at its path.
		for (const auto& [path, was] : found_) {
			lay_there_[path].insert(was.recording);
			// (Today's signs a small one anew that it finds as it was.)
			if (const auto is = now_.find(path); whole && older_ == 0 && is != now_.end() && is->second.recording == was.recording && fs::file_size(s_.root / path) < 190000) recordings_[(size_t)was.recording].signed_older = false;
		}
		for (const auto& [path, is] : now_)
			if (const Recording& r = recordings_[(size_t)is.recording]; !r.known || r.silent || r.blurred)
				for (const int was : lay_there_[path])
					if (was != is.recording && lies_in[was].empty()) recordings_[(size_t)was].known = false;
		if (whole && s_.would_write().written > typed_at_their_own) fault("what was typed for one recording would be written into another");
		if (whole) {
			stats_.clear();
			alike_.clear();
			for (const auto& [path, lies] : now_) {
				const std::pair<int64_t, fs::file_time_type> stat = {(int64_t)fs::file_size(s_.root / path), fs::last_write_time(s_.root / path)};
				stats_.emplace(path, Seen{stat, lies.recording});
				if (!recordings_[(size_t)lies.recording].kind.empty()) alike_[stat].insert(lies.recording);
				recordings_[(size_t)lies.recording].known = true;
			}
		} else {
			for (const auto& [path, lies] : now_) stats_.emplace(path, Seen{{(int64_t)fs::file_size(s_.root / path), fs::last_write_time(s_.root / path)}, lies.recording});
		}
		if (!wrong_.empty()) wrong_ += "\nwhat the library has:" + rows_;
		found_ = now_;
		last_whole_ = whole;
	}

	void say() {
		const std::vector<std::string> all = paths();
		if (all.empty()) return;
		const std::string path = any(all);
		const Lies& lies = now_.at(path);
		if (recordings_[(size_t)lies.recording].kind.empty() || s_.said(path) != "") return;
		Word w;
		w.of = lies.recording;
		w.at = w.last = path;
		w.lay = lies;
		for (auto& [text, other] : words_)
			if (other.of == w.of) other.rival = w.rival = true;
		if (w.rival && n(0, 3)) return;
		const std::string text = "word" + std::to_string(words_.size() + 1);
		const int64_t t = s_.track(path);
		s_.lib.set_rating(t, 9);
		s_.lib.set_track_note(t, text);
		s_.lib.correct(t, "composer", text);
		s_.lib.add_to_playlist(list_, {PlaylistAddition{t, {}, {}, {}, {}, 0}});
		w.entry = s_.lib.playlist_entries(list_).back().id;
		words_[text] = w;
		tell(text + " is said of " + shown(path));
	}

	struct Seen {
		std::pair<int64_t, fs::file_time_type> stat;
		int recording;
	};
	Shelf s_;
	std::minstd_rand r_;
	std::vector<Recording> recordings_;
	std::map<std::string, Lies> now_, found_;          // as it is, and as it was at the last scan
	std::map<std::string, std::set<int>> lay_there_;   // all that ever lay at a path
	std::vector<Lies> away_;
	std::map<std::pair<int, std::string>, Bytes> made_;
	std::map<std::string, Word> words_;
	std::set<std::string> others_;                     // words that went on with another recording
	std::multimap<std::string, Seen> stats_;
	std::map<std::pair<int64_t, fs::file_time_type>, std::set<int>> alike_;       // the recordings in files of one size and time
	static constexpr int kNever = 1000000;
	int64_t list_ = 0;
	const bool ogg_ = !test_files::ogg_flac({0, 0}, 8000, "", "").empty();        // (made by FFmpeg, if it can)
	int older_ = 0;                                    // so many scans more are an older Arietta's
	int scan_ = 0, jumps_ = 0;
	bool last_whole_ = false;
	std::string story_, wrong_, rows_;
};

}  // namespace

// Made-up listeners who rename, swap, copy, delete, replace, retag, cut short and bring back files of all lengths, from one second to minutes, silence among
// them, many of one size and time; whose libraries were begun by an older Arietta, or not; with scans in between that are stopped or cannot
// open some files or folders, and dates that jump. After each scan nothing that was said is lost, none of it lies with another recording than
// the one it was said of, and it is there where it can be known. ARIETTA_TEST_WHERE_SEEDS="from:count" runs others than the usual ones.
TEST(ScannerTorture, WhichRecordingLiesWhere) {
	unsigned from = 1, count = 60;
	if (const char* seeds = std::getenv("ARIETTA_TEST_WHERE_SEEDS")) ASSERT_EQ(std::sscanf(seeds, "%u:%u", &from, &count), 2);
	for (unsigned seed = from, wrong = 0; seed < from + count && wrong < 5; ++seed)
		if (const std::string said = Listener(seed, "listener").live(); !said.empty()) ADD_FAILURE() << "listener " << seed << ":" << said, ++wrong;
}
