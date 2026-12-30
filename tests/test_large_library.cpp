// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A library of a hundred thousand tracks: how long the things take that a listener waits for.
// It takes a quarter of a minute to make, so it runs only when asked for: ARIETTA_TEST_LARGE=1
// (or a number of tracks). The limits are generous; what the test prints is what to look at.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "library/library.h"
#include "test_files.h"

using namespace arietta;

namespace {

double seconds_for(const std::function<void()>& work) {
	const auto start = std::chrono::steady_clock::now();
	work();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

const char* const kWords[] = {"Glass", "River", "North", "Signal", "Paper", "Night", "Harbour", "Lantern", "Winter", "Copper", "Meadow", "Static",
                              "Hollow", "Amber", "Tidal", "Orchard", "Granite", "Velvet", "Ember", "Quiet", "Silver", "Marrow", "Cinder", "Willow"};
constexpr size_t kWordCount = sizeof kWords / sizeof kWords[0];

std::string words(unsigned seed, int count) {
	std::string out;
	for (int i = 0; i < count; ++i) {
		seed = seed * 1103515245u + 12345u;
		out += (out.empty() ? "" : " ") + std::string(kWords[(seed >> 16) % kWordCount]);
	}
	return out;
}

}  // namespace

TEST(LargeLibrary, WhatAListenerWaitsFor) {
	const char* asked = std::getenv("ARIETTA_TEST_LARGE");
	if (!asked || !*asked) GTEST_SKIP() << "set ARIETTA_TEST_LARGE=1 to run it";
	const int tracks_wanted = std::atoi(asked) > 1 ? std::atoi(asked) : 100000;
	const int per_album = 10, albums_per_artist = 5;
	const int albums = tracks_wanted / per_album;
	// Kept if a place for it is named (ARIETTA_TEST_LARGE_KEEP=FILE), to look at the app with it.
	const char* keep = std::getenv("ARIETTA_TEST_LARGE_KEEP");
	const std::string file = keep && *keep ? std::string(keep) : (test_files::temp_dir() / "large-library.db").generic_string();
	for (const char* beside : {"", "-wal", "-shm"}) std::filesystem::remove(file + beside);
	Library lib(file);
	const int64_t root = lib.add_root("/music");

	const double made = seconds_for([&] {
		lib.begin();
		for (int a = 0; a < albums; ++a) {
			const int artist_number = a / albums_per_artist;
			const std::string artist = words((unsigned)artist_number * 7919u + 1, 2) + " " + std::to_string(artist_number);
			const std::string album = words((unsigned)a * 104729u + 3, 3) + " " + std::to_string(a);
			for (int t = 0; t < per_album; ++t) {
				FileRecord f;
				f.size = 30000000 + t;
				f.mtime = 5000 + a;
				TrackRecord r;
				r.tags.title = words((unsigned)(a * per_album + t) * 15485863u + 5, 3);
				r.tags.artists = {artist};
				r.tags.album_artists = {artist};
				r.tags.album = album;
				r.tags.track = t + 1;
				r.tags.date = std::to_string(1960 + a % 60);
				r.tags.genres = {kWords[(size_t)a % 6]};
				// Fields of the files' own (rule: "tag"): a mood on every track, a grouping on a third.
				r.tags.other = {{"MOOD", kWords[(size_t)(a * per_album + t) % 7]}};
				if (t % 3 == 0) r.tags.other.emplace_back("GROUPING", "Session " + std::to_string(a % 40));
				// A tenth of the albums are classical, by ten composers: works of four movements.
				if (a % 10 == 0) {
					r.tags.composers = {"Composer " + std::to_string(a / 10 % 10)};
					r.tags.work = "Work No. " + std::to_string((a / 100 * per_album + t) / 4 % 200);
					r.tags.movement_number = t % 4 + 1;
				}
				r.audio.seconds = 180 + t * 7;
				r.audio.format = a % 9 == 0 ? "DSF" : "FLAC";
				r.audio.rate = a % 9 == 0 ? 2822400 : 44100;
				r.audio.bits = a % 9 == 0 ? 1 : 16;
				r.audio.channels = 2;
				r.audio.lossless = true;
				f.tracks.push_back(std::move(r));
				char name[32];
				std::snprintf(name, sizeof name, "%02d.flac", t + 1);
				lib.store(root, artist + "/" + album + "/" + name, f);
			}
			if (a % 500 == 499) {                         // as the scanner does: in steps
				const std::vector<int64_t> touched = lib.finish_changes(-1);
				lib.refresh_covers(&touched);
				lib.commit();
				lib.begin();
			}
		}
		lib.finish_changes();
		lib.refresh_covers();
		lib.commit();
	});
	const LibrarySummary summary = lib.summary();
	ASSERT_EQ(summary.tracks, (int64_t)albums * per_album);
	ASSERT_EQ(summary.albums, albums);
	std::printf("  %lld tracks on %lld albums by %lld artists, written in %.1f s (%.0f tracks a second); the file is %.0f MiB\n", (long long)summary.tracks,
	            (long long)summary.albums, (long long)summary.artists, made, (double)summary.tracks / made, (double)std::filesystem::file_size(file) / (1 << 20));

	struct Timed {
		const char* what;
		double seconds, limit;
	};
	std::vector<Timed> timed;
	const auto time = [&](const char* what, double limit, const std::function<void()>& work) { timed.push_back({what, seconds_for(work), limit}); };

	std::vector<AlbumRow> all_albums;
	time("every album, for the grid", 1.0, [&] { all_albums = lib.albums(); });
	ASSERT_EQ((int)all_albums.size(), albums);
	time("the album artists", 1.0, [&] { EXPECT_EQ((int)lib.people(Role::AlbumArtist).size(), albums / albums_per_artist); });
	// (Each artist's tile asks when it comes into view, LibraryStore::coverOfPerson: a window full of them.)
	const std::vector<PersonRow> people = lib.people(Role::AlbumArtist);
	time("the pictures of forty artists", 0.1, [&] {
		for (size_t i = 0; i < 40 && i < people.size(); ++i) {
			AlbumQuery first;
			first.person = people[i].id;
			first.order = AlbumQuery::Order::Year;
			first.pictured = true;
			first.limit = 1;
			lib.albums(first);
		}
	});
	time("a composer's works with their recordings", 0.5, [&] {
		const std::vector<PersonRow> composers = lib.people(Role::Composer);
		ASSERT_EQ(composers.size(), 10u);
		EXPECT_FALSE(lib.works_of(composers[0].id).empty());
	});
	time("the tracks of one album", 0.05, [&] { EXPECT_EQ((int)lib.album_tracks(all_albums[all_albums.size() / 2].id).size(), per_album); });
	time("one album by its number", 0.05, [&] {
		AlbumRow a;
		EXPECT_TRUE(lib.album(all_albums.back().id, a));
	});
	time("a search for two beginnings of words", 0.3, [&] { EXPECT_FALSE(lib.search("gla riv", 60).tracks.empty()); });
	time("a search for one letter", 0.3, [&] { EXPECT_FALSE(lib.search("s", 60).tracks.empty()); });
	time("a search that finds nothing", 0.3, [&] { EXPECT_TRUE(lib.search("zzzzqq", 60).tracks.empty()); });
	time("what the library holds, in numbers", 1.0, [&] { lib.summary(); });
	const std::string artist0 = words(1, 2) + " 0";
	time("a folder of folders", 0.5, [&] { EXPECT_EQ((int)lib.folder(root, artist0).folders.size(), albums_per_artist); });
	time("the top folder", 1.0, [&] { EXPECT_EQ((int)lib.folder(root, "").folders.size(), albums / albums_per_artist); });
	time("everything under an artist's folder", 0.5, [&] { EXPECT_EQ((int)lib.tracks_under(root, artist0).size(), albums_per_artist * per_album); });
	std::vector<TrackRow> sample;
	time("a thousand tracks by their numbers", 0.5, [&] {
		for (int i = 1; i <= 1000; ++i) {
			TrackRow t;
			if (lib.track(i * 97 % (albums * per_album) + 1, t)) sample.push_back(std::move(t));
		}
	});
	ASSERT_GT(sample.size(), 900u);
	time("a thousand files looked up by name", 0.5, [&] {
		for (const TrackRow& t : sample) EXPECT_NE(lib.find_track(t.ref()), 0);
	});
	int64_t list = 0;
	time("a playlist of five thousand made", 2.0, [&] {
		list = lib.add_playlist("Large");
		std::vector<PlaylistAddition> what;
		for (int i = 0; i < 5000; ++i) {
			PlaylistAddition a;
			a.track = (int64_t)i * 19 % (albums * per_album) + 1;
			what.push_back(a);
		}
		lib.add_to_playlist(list, what);
	});
	time("that playlist read", 1.0, [&] { EXPECT_EQ((int)lib.playlist_entries(list).size(), 5000); });
	time("an entry moved in it", 0.2, [&] { lib.move_in_playlist(list, 4000, 10); });
	time("the playlists listed", 0.2, [&] { EXPECT_EQ((int)lib.playlists().size(), 1); });
	time("a play counted", 0.1, [&] { lib.count_play(sample[0].id); });
	// Rules, and playlists that keep themselves by them (query.h).
	const auto found_by = [&](const char* rule) {
		std::vector<TrackRow> found;
		EXPECT_TRUE(lib.find_by_rule(rule, found)) << rule;
		return found.size();
	};
	time("a rule on numbers: the first 200 of what it finds (dsd and year < 1980 order by year limit 200)", 0.5, [&] { EXPECT_EQ(found_by("dsd and year < 1980 order by year limit 200"), 200u); });
	time("a rule on a text, every track looked at (title has lantern limit 200)", 1.0, [&] { found_by("title has lantern limit 200"); });
	time("a rule on a genre (genre is night limit 200)", 0.5, [&] { found_by("genre is night limit 200"); });
	time("a rule that finds nearly nothing (played)", 0.5, [&] { EXPECT_LE(found_by("played"), 2u); });
	time("two hours at random out of everything", 1.0, [&] { EXPECT_GT(found_by("order by random limit 2 hours"), 10u); });
	for (const char* rule : {"dsd", "unplayed and year < 1990", "rating >= 4", "added in 30 days order by added down limit 100", "artist has ember or title has lantern"})
		lib.add_smart_playlist(rule, rule);
	time("the playlists listed, five of them keeping themselves", 1.0, [&] { EXPECT_EQ((int)lib.playlists().size(), 6); });
	time("a rule on a field of the files' own (tag grouping is \"session 7\" limit 200)", 0.5, [&] { EXPECT_EQ(found_by("tag grouping is \"session 7\" limit 200"), 200u); });
	time("a rule on a field of the files' own, the rest (tag mood and not tag grouping has session limit 200)", 1.0,
	     [&] { EXPECT_EQ(found_by("tag mood and not tag grouping has session limit 200"), 200u); });
	time("a rule about a playlist made by hand (in large and dsd)", 0.5, [&] { EXPECT_GT(found_by("in large and dsd"), 100u); });
	time("a rule about one that keeps itself (in \"rating >= 4\" or in dsd limit 200)", 1.0, [&] { EXPECT_EQ(found_by("in \"rating >= 4\" or in dsd limit 200"), 200u); });
	time("a rule about one that keeps itself by time (in \"two hours\" and dsd)", 1.0, [&] {
		lib.add_smart_playlist("two hours", "order by random limit 2 hours");
		found_by("in \"two hours\" and dsd");
	});
	// What was listened to (listening.cpp): ten years of three hours a day, a third of a million
	// listens, most of them of a tenth of the library (as listening goes).
	const int64_t today = (int64_t)std::time(nullptr);
	const int listens = 330000;
	time("a third of a million listens noted", 30.0, [&] {
		lib.begin();
		uint32_t state = 12345;
		const auto next = [&] {
			state = state * 1664525u + 1013904223u;
			return state >> 8;
		};
		for (int i = 0; i < listens; ++i) {
			Library::Listen l;
			l.at = today - (int64_t)((((uint64_t)next() << 12) | (next() & 0xFFFu)) % (3650ull * 86400ull));
			const uint32_t pick = next();
			l.track = (int64_t)((pick % 10 < 7 ? pick % (uint32_t)(albums * per_album / 10) : pick % (uint32_t)(albums * per_album)) + 1);
			l.seconds = 60 + next() % 300;
			l.counted = next() % 8 != 0;
			lib.add_listen(l);
		}
		lib.commit();
	});
	time("one listen noted", 0.1, [&] {
		Library::Listen l;
		l.track = sample[0].id;
		l.seconds = 200;
		l.counted = true;
		lib.add_listen(l);
	});
	time("what was listened to in thirty days, in numbers", 0.3, [&] { EXPECT_GT(lib.listening_totals(today - 30 * 86400, 0).plays, 1500); });
	time("what was listened to in ten years, in numbers", 3.0, [&] { EXPECT_GT(lib.listening_totals(0, 0).listens, listens - 1); });
	for (const auto& [what, name] : {std::pair{Library::Most::Artists, "artists"}, std::pair{Library::Most::Albums, "albums"}, std::pair{Library::Most::Tracks, "tracks"}, std::pair{Library::Most::Genres, "genres"}}) {
		static std::string words_30[4], words_all[4];
		const size_t at = (size_t)what;
		words_30[at] = std::string("the ") + name + " heard most in thirty days";
		words_all[at] = std::string("the ") + name + " heard most in ten years";
		time(words_30[at].c_str(), 0.3, [&, what = what] { EXPECT_FALSE(lib.most_listened(what, today - 30 * 86400, 0, 10).empty()); });
		time(words_all[at].c_str(), 3.0, [&, what = what] { EXPECT_FALSE(lib.most_listened(what, 0, 0, 10).empty()); });
	}
	time("thirty days, day by day", 0.3, [&] { EXPECT_EQ(lib.listening_spread(Library::Spread::Days, today - 29 * 86400, 0).size(), 30u); });
	time("ten years, month by month", 3.0, [&] { EXPECT_GE(lib.listening_spread(Library::Spread::Months, 0, 0).size(), 120u); });
	time("ten years, by the hour of the day", 3.0, [&] { EXPECT_EQ(lib.listening_spread(Library::Spread::Hours, 0, 0).size(), 24u); });
	time("the forty latest listens", 0.1, [&] { EXPECT_EQ(lib.listens(40).size(), 40u); });
	// One file changes: what a scan that found it does.
	time("one changed file taken in, albums and pictures brought up to date", 0.5, [&] {
		lib.begin();
		FileRecord f;
		f.size = 1;
		f.mtime = 99999;
		TrackRecord r;
		r.tags.title = "Changed";
		r.tags.artists = {artist0};
		r.tags.album_artists = {artist0};
		r.tags.album = all_albums[0].title;
		r.tags.track = 1;
		r.audio.seconds = 100;
		r.audio.format = "FLAC";
		f.tracks.push_back(r);
		lib.store(root, sample[0].path.substr(7), f);
		const std::vector<int64_t> touched = lib.finish_changes(-1);
		lib.refresh_covers(&touched);
		lib.commit();
	});
	time("the end of a scan (everything checked once more)", 5.0, [&] {
		lib.begin();
		lib.finish_changes();
		lib.refresh_covers();
		lib.commit();
	});
	time("known files of the folder, as a scan asks for them", 2.0, [&] { EXPECT_EQ((int64_t)lib.known_files(root).size(), summary.files); });
	for (const Timed& t : timed) {
		std::printf("  %7.1f ms  %s\n", t.seconds * 1000, t.what);
		EXPECT_LT(t.seconds, t.limit) << t.what;
	}
	if (keep && *keep) lib.tidy();
	else std::filesystem::remove(file);
}
