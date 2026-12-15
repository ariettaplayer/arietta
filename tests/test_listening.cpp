// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The record of what was listened to, and what the library says from it.
#include <gtest/gtest.h>

#include <cstdlib>
#include <ctime>
#include <map>
#include <string>
#include <vector>

#include "library/library.h"
#include "portable.h"

using namespace arietta;

namespace {

using Names = std::vector<std::string>;

FileRecord song(const std::string& title, const Names& artists, const std::string& album, int track, double seconds, const Names& genres, const std::string& format = "FLAC") {
	FileRecord f;
	f.size = 1000 + track;
	f.mtime = 5000;
	TrackRecord t;
	t.tags.title = title;
	t.tags.artists = artists;
	t.tags.album_artists = {artists[0]};
	t.tags.album = album;
	t.tags.track = track;
	t.tags.genres = genres;
	t.audio.seconds = seconds;
	t.audio.format = format;
	t.audio.rate = format == "DSF" ? 2822400 : 44100;
	t.audio.bits = format == "DSF" ? 1 : 16;
	t.audio.channels = 2;
	t.audio.lossless = format != "MP3";
	f.tracks.push_back(t);
	return f;
}

// Noon of a day, counted from Monday the 13th of November 2023, in a place where the clocks show
// the time the numbers say (the tests set that), so that days are the same days everywhere.
constexpr int64_t kMonday = 1699876800;     // 2023-11-13 12:00:00 UTC
int64_t noon(int day) { return kMonday + (int64_t)day * 86400; }

struct Shelf {
	Library lib{":memory:"};
	int64_t root = 0;
	int64_t clock = noon(30);
	Shelf() {
		test_system::set_time_zone("UTC0");
		lib.set_clock([this] { return clock; });
		root = lib.add_root("/music");
		lib.begin();
		lib.store(root, "Ann/First/01 One.flac", song("One", {"Ann"}, "First", 1, 100, {"Jazz"}));
		lib.store(root, "Ann/First/02 Two.flac", song("Two", {"Ann", "Bob"}, "First", 2, 200, {"Jazz", "Blues"}));
		lib.store(root, "Bob/Second/01 Three.dsf", song("Three", {"Bob"}, "Second", 1, 300, {"Blues"}, "DSF"));
		lib.store(root, "Bob/Second/02 Four.mp3", song("Four", {"Bob"}, "Second", 2, 400, {}, "MP3"));
		lib.finish_changes();
		lib.commit();
	}
	int64_t track(const std::string& title) {
		for (const TrackRow& t : lib.search(title).tracks)
			if (t.title == title) return t.id;
		return 0;
	}
	bool heard(const std::string& title, int64_t at, double seconds, bool counted = true) {
		Library::Listen l;
		l.at = at;
		l.track = track(title);
		EXPECT_NE(l.track, 0) << title;
		l.seconds = seconds;
		l.counted = counted;
		return lib.add_listen(l);
	}
	Names names(Library::Most what, int64_t from = 0, int64_t to = 0, int limit = 10) {
		Names out;
		for (const Library::Listened& l : lib.most_listened(what, from, to, limit)) out.push_back(l.name);
		return out;
	}
};

}  // namespace

TEST(Listening, WhatWasHeardAddsUp) {
	Shelf shelf;
	// Nothing yet.
	Library::ListeningTotals t = shelf.lib.listening_totals();
	EXPECT_EQ(t.listens, 0);
	EXPECT_EQ(t.first, 0);
	EXPECT_TRUE(shelf.lib.most_listened(Library::Most::Artists, 0, 0, 10).empty());
	EXPECT_TRUE(shelf.lib.listens(10).empty());
	EXPECT_TRUE(shelf.lib.listening_spread(Library::Spread::Days, 0, 0).empty());
	EXPECT_EQ(shelf.lib.played_of_all(), std::make_pair(0, 4));
	EXPECT_EQ(shelf.lib.listening_since(), 0);

	// A few seconds of something are not listening; but what counts as a play is kept however short it was.
	EXPECT_FALSE(shelf.heard("One", noon(0), 3, false));
	EXPECT_TRUE(shelf.heard("One", noon(0), 3, true));
	EXPECT_TRUE(shelf.heard("One", noon(0) + 600, 100));
	EXPECT_TRUE(shelf.heard("Two", noon(0) + 1200, 200));
	EXPECT_TRUE(shelf.heard("Two", noon(1), 60, false));              // left after a minute: heard, not a play
	EXPECT_TRUE(shelf.heard("Three", noon(1) + 3600, 300));
	EXPECT_TRUE(shelf.heard("Three", noon(8), 300));
	EXPECT_TRUE(shelf.heard("Four", noon(9), 400));

	t = shelf.lib.listening_totals();
	EXPECT_DOUBLE_EQ(t.seconds, 3 + 100 + 200 + 60 + 300 + 300 + 400);
	EXPECT_EQ(t.listens, 7);
	EXPECT_EQ(t.plays, 6);
	EXPECT_EQ(t.tracks, 4);
	EXPECT_EQ(t.albums, 2);
	EXPECT_EQ(t.artists, 2);
	EXPECT_EQ(t.days, 4);
	EXPECT_DOUBLE_EQ(t.dsd_seconds, 600);
	EXPECT_DOUBLE_EQ(t.lossless_seconds, 363);
	EXPECT_DOUBLE_EQ(t.lossy_seconds, 400);
	EXPECT_EQ(t.first, noon(0));
	EXPECT_EQ(t.last, noon(9));
	// A stretch of time: from its beginning up to, not at, its end.
	t = shelf.lib.listening_totals(noon(1), noon(8));
	EXPECT_DOUBLE_EQ(t.seconds, 360);
	EXPECT_EQ(t.listens, 2);
	EXPECT_EQ(t.plays, 1);
	EXPECT_EQ(t.artists, 2);                                          // "Two" is by both
	t = shelf.lib.listening_totals(noon(1), noon(8) + 1);
	EXPECT_DOUBLE_EQ(t.seconds, 660);
	EXPECT_EQ(shelf.lib.listening_totals(noon(10)).listens, 0);

	// Most of all. A track by two artists counts for each of them; artists, albums and genres go by time, tracks by how often.
	const std::vector<Library::Listened> artists = shelf.lib.most_listened(Library::Most::Artists, 0, 0, 10);
	ASSERT_EQ(artists.size(), 2u);
	EXPECT_EQ(artists[0].name, "Bob");
	EXPECT_DOUBLE_EQ(artists[0].seconds, 200 + 60 + 300 + 300 + 400);
	EXPECT_EQ(artists[0].plays, 4);
	EXPECT_NE(artists[0].id, 0);
	EXPECT_EQ(artists[1].name, "Ann");
	EXPECT_DOUBLE_EQ(artists[1].seconds, 363);
	const std::vector<Library::Listened> albums = shelf.lib.most_listened(Library::Most::Albums, 0, 0, 10);
	ASSERT_EQ(albums.size(), 2u);
	EXPECT_EQ(albums[0].name, "Second");
	EXPECT_EQ(albums[0].by, "Bob");
	EXPECT_DOUBLE_EQ(albums[0].seconds, 1000);
	EXPECT_NE(albums[0].id, 0);
	EXPECT_EQ(albums[1].name, "First");
	const std::vector<Library::Listened> tracks = shelf.lib.most_listened(Library::Most::Tracks, 0, 0, 10);
	ASSERT_EQ(tracks.size(), 4u);
	EXPECT_EQ(tracks[0].name, "Three");                               // twice, and longer than "One" twice
	EXPECT_EQ(tracks[0].plays, 2);
	EXPECT_EQ(tracks[0].by, "Bob");
	EXPECT_EQ(tracks[0].id, shelf.track("Three"));
	EXPECT_EQ(tracks[1].name, "One");
	EXPECT_EQ(tracks[1].plays, 2);
	EXPECT_EQ(tracks[2].name, "Four");
	EXPECT_EQ(tracks[3].name, "Two");
	EXPECT_EQ(tracks[3].plays, 1);
	EXPECT_DOUBLE_EQ(tracks[3].seconds, 260);
	EXPECT_EQ(shelf.names(Library::Most::Genres), (Names{"Blues", "Jazz"}));       // 860 and 363 seconds
	EXPECT_EQ(shelf.names(Library::Most::Tracks, 0, 0, 2), (Names{"Three", "One"}));
	EXPECT_EQ(shelf.names(Library::Most::Artists, noon(9)), (Names{"Bob"}));
	EXPECT_EQ(shelf.lib.played_of_all(), std::make_pair(0, 4));       // the counts of plays are another matter (count_play)
	shelf.lib.count_play(shelf.track("One"));
	EXPECT_EQ(shelf.lib.played_of_all(), std::make_pair(1, 4));

	// The latest first, each with what it is called.
	const std::vector<Library::ListenRow> rows = shelf.lib.listens(3);
	ASSERT_EQ(rows.size(), 3u);
	EXPECT_EQ(rows[0].title, "Four");
	EXPECT_EQ(rows[0].at, noon(9));
	EXPECT_EQ(rows[0].artist, "Bob");
	EXPECT_EQ(rows[0].album, "Second");
	EXPECT_TRUE(rows[0].there);
	EXPECT_NE(rows[0].album_id, 0);
	EXPECT_EQ(rows[1].title, "Three");
	EXPECT_EQ(rows[2].at, noon(1) + 3600);
	EXPECT_EQ(shelf.lib.listens(100).size(), 7u);
	EXPECT_EQ(shelf.lib.listening_since(), noon(0));
}

TEST(Listening, HowItIsSpreadOverDaysAndHours) {
	Shelf shelf;
	shelf.heard("One", noon(0), 100);                                 // a Monday, at noon
	shelf.heard("Two", noon(0) + 6 * 3600 + 60, 200);                 // the same day, just past six in the evening
	shelf.heard("Three", noon(2), 300);                               // Wednesday
	shelf.heard("Four", noon(6) - 12 * 3600 + 30, 400);               // Sunday, half a minute past midnight
	shelf.heard("One", noon(23), 50);                                 // a Wednesday in December

	// Every day from the first to the last of the time asked about, with music or without.
	std::vector<Library::Slice> days = shelf.lib.listening_spread(Library::Spread::Days, noon(0) - 43200, noon(6) + 43200);
	ASSERT_EQ(days.size(), 7u);
	EXPECT_EQ(days[0].label, "2023-11-13");
	EXPECT_DOUBLE_EQ(days[0].seconds, 300);
	EXPECT_DOUBLE_EQ(days[1].seconds, 0);
	EXPECT_EQ(days[2].label, "2023-11-15");
	EXPECT_DOUBLE_EQ(days[2].seconds, 300);
	EXPECT_EQ(days[6].label, "2023-11-19");
	EXPECT_DOUBLE_EQ(days[6].seconds, 400);
	// Without a beginning it begins with the first thing heard, and without an end it ends today.
	days = shelf.lib.listening_spread(Library::Spread::Days, 0, 0);
	ASSERT_EQ(days.size(), 31u);
	EXPECT_EQ(days.front().label, "2023-11-13");
	EXPECT_EQ(days.back().label, "2023-12-13");
	EXPECT_DOUBLE_EQ(days[23].seconds, 50);
	const std::vector<Library::Slice> months = shelf.lib.listening_spread(Library::Spread::Months, 0, 0);
	ASSERT_EQ(months.size(), 2u);
	EXPECT_EQ(months[0].label, "2023-11");
	EXPECT_DOUBLE_EQ(months[0].seconds, 1000);
	EXPECT_EQ(months[1].label, "2023-12");
	EXPECT_DOUBLE_EQ(months[1].seconds, 50);
	const std::vector<Library::Slice> hours = shelf.lib.listening_spread(Library::Spread::Hours, 0, 0);
	ASSERT_EQ(hours.size(), 24u);
	EXPECT_EQ(hours[0].label, "00");
	EXPECT_DOUBLE_EQ(hours[0].seconds, 400);
	EXPECT_DOUBLE_EQ(hours[12].seconds, 450);
	EXPECT_DOUBLE_EQ(hours[18].seconds, 200);
	EXPECT_DOUBLE_EQ(hours[19].seconds, 0);
	const std::vector<Library::Slice> week = shelf.lib.listening_spread(Library::Spread::Weekdays, 0, 0);
	ASSERT_EQ(week.size(), 7u);
	EXPECT_EQ(week[0].label, "1");                                    // Monday first
	EXPECT_DOUBLE_EQ(week[0].seconds, 300);
	EXPECT_DOUBLE_EQ(week[2].seconds, 350);                           // two Wednesdays
	EXPECT_DOUBLE_EQ(week[6].seconds, 400);                           // Sunday last
	EXPECT_DOUBLE_EQ(week[1].seconds, 0);
	// Of a time with nothing in it: the days, empty.
	days = shelf.lib.listening_spread(Library::Spread::Days, noon(40) - 43200, noon(42) - 43200);
	ASSERT_EQ(days.size(), 2u);
	EXPECT_DOUBLE_EQ(days[0].seconds + days[1].seconds, 0);
}

// The day and the hour are those of the listener's clock when the music was heard, and stay so.
TEST(Listening, ByTheListenersOwnClock) {
	Shelf shelf;
	// A place whose clocks are an hour ahead of the time the numbers say.
	test_system::set_time_zone("AHD-1");
	shelf.heard("One", noon(0), 100);                                 // one in the afternoon there
	shelf.heard("Two", noon(0) + 11 * 3600 + 1800, 200);              // half past eleven at night by the numbers: half past midnight on Tuesday there
	std::vector<Library::Slice> hours = shelf.lib.listening_spread(Library::Spread::Hours, 0, 0);
	EXPECT_DOUBLE_EQ(hours[13].seconds, 100);
	EXPECT_DOUBLE_EQ(hours[0].seconds, 200);
	EXPECT_DOUBLE_EQ(hours[12].seconds, 0);
	std::vector<Library::Slice> week = shelf.lib.listening_spread(Library::Spread::Weekdays, 0, 0);
	EXPECT_DOUBLE_EQ(week[0].seconds, 100);
	EXPECT_DOUBLE_EQ(week[1].seconds, 200);
	std::vector<Library::Slice> days = shelf.lib.listening_spread(Library::Spread::Days, noon(0) - 43200, noon(1));
	ASSERT_EQ(days.size(), 2u);
	EXPECT_EQ(days[0].label, "2023-11-13");
	EXPECT_DOUBLE_EQ(days[0].seconds, 100);
	EXPECT_EQ(days[1].label, "2023-11-14");
	EXPECT_DOUBLE_EQ(days[1].seconds, 200);
	EXPECT_EQ(shelf.lib.listening_totals().days, 2);
	// The listener goes elsewhere (clocks five hours behind): what was heard at one in the afternoon was heard at one in the afternoon.
	test_system::set_time_zone("BHD5");
	hours = shelf.lib.listening_spread(Library::Spread::Hours, 0, 0);
	EXPECT_DOUBLE_EQ(hours[13].seconds, 100);
	EXPECT_DOUBLE_EQ(hours[0].seconds, 200);
	shelf.heard("Three", noon(2), 300);                               // seven in the morning here
	hours = shelf.lib.listening_spread(Library::Spread::Hours, 0, 0);
	EXPECT_DOUBLE_EQ(hours[7].seconds, 300);
	week = shelf.lib.listening_spread(Library::Spread::Weekdays, 0, 0);
	EXPECT_DOUBLE_EQ(week[2].seconds, 300);
	test_system::set_time_zone("UTC0");
}

// Music that is not the library's, and music that is no longer: the record says what it was.
TEST(Listening, MusicFromElsewhereAndMusicThatIsGone) {
	Shelf shelf;
	shelf.heard("One", noon(0), 100);
	shelf.heard("Three", noon(0) + 600, 300);
	Library::Listen outside;
	outside.at = noon(1);
	outside.seconds = 250;
	outside.counted = true;
	outside.title = "A Stray Song";
	outside.artist = "ANN";                                           // the Ann of the library, by any other capitals
	outside.album = "Elsewhere";
	outside.length = 250;
	outside.format = "FLAC";
	outside.lossless = true;
	EXPECT_TRUE(shelf.lib.add_listen(outside));
	outside.at = noon(2);
	outside.title = "Unheard Of";
	outside.artist = "Carol";
	outside.album.clear();
	outside.format = "MP3";
	outside.lossless = false;
	EXPECT_TRUE(shelf.lib.add_listen(outside));
	// A track the library does not have: taken for what it is said to be.
	Library::Listen unknown;
	unknown.at = noon(3);
	unknown.track = 987654;
	unknown.seconds = 30;
	unknown.title = "No Such Track";
	EXPECT_TRUE(shelf.lib.add_listen(unknown));

	Library::ListeningTotals t = shelf.lib.listening_totals();
	EXPECT_DOUBLE_EQ(t.seconds, 100 + 300 + 250 + 250 + 30);
	EXPECT_EQ(t.tracks, 5);
	EXPECT_EQ(t.albums, 3);
	EXPECT_EQ(t.artists, 3);                                          // Ann, Bob, Carol
	EXPECT_DOUBLE_EQ(t.lossless_seconds, 350);
	EXPECT_DOUBLE_EQ(t.lossy_seconds, 280);
	std::vector<Library::Listened> artists = shelf.lib.most_listened(Library::Most::Artists, 0, 0, 10);
	ASSERT_EQ(artists.size(), 3u);
	EXPECT_EQ(artists[0].name, "Ann");                                // as the library writes her, with what was heard of her elsewhere
	EXPECT_DOUBLE_EQ(artists[0].seconds, 350);
	EXPECT_NE(artists[0].id, 0);
	EXPECT_EQ(artists[2].name, "Carol");
	EXPECT_EQ(artists[2].id, 0);
	EXPECT_EQ(shelf.names(Library::Most::Albums), (Names{"Second", "Elsewhere", "First"}));
	std::vector<Library::ListenRow> rows = shelf.lib.listens(10);
	ASSERT_EQ(rows.size(), 5u);
	EXPECT_EQ(rows[0].title, "No Such Track");
	EXPECT_EQ(rows[0].track, 0);
	EXPECT_FALSE(rows[0].there);
	EXPECT_EQ(rows[2].title, "A Stray Song");
	EXPECT_EQ(rows[2].album, "Elsewhere");

	// A track under another name: what was heard of it is heard of what it is called now.
	const int64_t one = shelf.track("One");
	shelf.lib.begin();
	shelf.lib.store(shelf.root, "Ann/First/01 One.flac", song("One, Renamed", {"Ann"}, "First", 1, 100, {"Jazz"}));
	shelf.lib.finish_changes();
	shelf.lib.commit();
	EXPECT_EQ(shelf.track("One, Renamed"), one);
	rows = shelf.lib.listens(10);
	EXPECT_EQ(rows[4].title, "One, Renamed");
	EXPECT_EQ(shelf.names(Library::Most::Tracks, 0, noon(0) + 1), (Names{"One, Renamed"}));

	// The folder is taken out of the library: its tracks are gone, what was heard of them is not.
	shelf.lib.remove_root(shelf.root);
	EXPECT_EQ(shelf.lib.summary().tracks, 0);
	t = shelf.lib.listening_totals();
	EXPECT_DOUBLE_EQ(t.seconds, 930);
	EXPECT_EQ(t.tracks, 5);
	EXPECT_EQ(t.artists, 3);
	EXPECT_EQ(t.albums, 3);
	rows = shelf.lib.listens(10);
	ASSERT_EQ(rows.size(), 5u);
	EXPECT_EQ(rows[3].title, "Three");
	EXPECT_EQ(rows[3].artist, "Bob");
	EXPECT_EQ(rows[3].album, "Second");
	EXPECT_EQ(rows[3].track, 0);
	EXPECT_FALSE(rows[3].there);
	EXPECT_EQ(rows[4].title, "One");                                  // as it was called when it was heard
	artists = shelf.lib.most_listened(Library::Most::Artists, 0, 0, 10);
	ASSERT_EQ(artists.size(), 3u);
	EXPECT_DOUBLE_EQ(artists[0].seconds, 350);
	EXPECT_EQ(artists[0].id, 0);
	EXPECT_TRUE(shelf.lib.most_listened(Library::Most::Genres, 0, 0, 10).empty());

	// Forgotten: what is older than a day, then all of it.
	shelf.lib.forget_listens(noon(2));
	EXPECT_EQ(shelf.lib.listens(10).size(), 2u);
	shelf.lib.forget_listens();
	EXPECT_EQ(shelf.lib.listening_totals().listens, 0);
}

// What waits to be sent to a service: in the order it was put there, each service its own, gone
// once taken, and forgotten as a whole. And a track's catalogue ids for what is said of it.
TEST(Outbox, WaitsInOrderUntilTaken) {
	Shelf shelf;
	Library& lib = shelf.lib;
	EXPECT_EQ(lib.waiting("listenbrainz"), 0);
	EXPECT_TRUE(lib.outgoing("listenbrainz", 10).empty());
	lib.post_later("listenbrainz", 300, "first");
	lib.post_later("elsewhere", 100, "other");
	lib.post_later("listenbrainz", 200, "second");      // put there later, though it happened earlier: it goes later
	lib.post_later("listenbrainz", 400, "third");
	EXPECT_EQ(lib.waiting("listenbrainz"), 3);
	std::vector<Library::Outgoing> next = lib.outgoing("listenbrainz", 2);
	ASSERT_EQ(next.size(), 2u);
	EXPECT_EQ(next[0].body, "first");
	EXPECT_EQ(next[0].at, 300);
	EXPECT_EQ(next[1].body, "second");
	lib.sent({next[0].id, next[1].id});
	next = lib.outgoing("listenbrainz", 10);
	ASSERT_EQ(next.size(), 1u);
	EXPECT_EQ(next[0].body, "third");
	lib.forget_outgoing("listenbrainz");
	EXPECT_EQ(lib.waiting("listenbrainz"), 0);
	EXPECT_EQ(lib.waiting("elsewhere"), 1);

	Library::TrackIds ids;
	EXPECT_FALSE(lib.track_ids(999999, ids));
	ASSERT_TRUE(lib.track_ids(shelf.track("Two"), ids));
	EXPECT_EQ(ids.track, 2);
	EXPECT_EQ(ids.album_artist, "Ann");
	EXPECT_EQ(ids.recording, "");
}

// Where a long track was left: noted when it stops being heard, if it is long (twenty minutes, or
// five for talk: an audiobook's file or a genre that says so) and was left more than half a
// minute from either end; heard to its end, or left near an end, it begins at its beginning again.
TEST(Listening, WhereALongTrackWasLeft) {
	EXPECT_DOUBLE_EQ(going_on_from(600, 1500, false, false), 600);
	EXPECT_DOUBLE_EQ(going_on_from(600, 1100, false, false), 0);     // shorter than twenty minutes
	EXPECT_DOUBLE_EQ(going_on_from(200, 400, false, true), 200);     // talk: five minutes are enough
	EXPECT_DOUBLE_EQ(going_on_from(200, 290, false, true), 0);
	EXPECT_DOUBLE_EQ(going_on_from(20, 1500, false, false), 0);      // hardly begun
	EXPECT_DOUBLE_EQ(going_on_from(1480, 1500, false, false), 0);    // as good as over
	EXPECT_DOUBLE_EQ(going_on_from(600, 1500, true, false), 0);
	EXPECT_DOUBLE_EQ(going_on_from(600, 0, false, false), 0);        // a length nobody knows

	Shelf shelf;
	shelf.lib.begin();
	shelf.lib.store(shelf.root, "Long/Live/01 Jam.flac", song("Jam", {"Band"}, "Live", 1, 1500, {"Rock"}));
	shelf.lib.store(shelf.root, "Books/Book/01 Chapter.m4b", song("Chapter", {"Reader"}, "Book", 1, 400, {}, "AAC"));
	shelf.lib.store(shelf.root, "Talk/Show/01 Episode.mp3", song("Episode", {"Host"}, "Show", 1, 400, {"Hörbuch"}, "MP3"));
	shelf.lib.store(shelf.root, "Talk/Show/02 Song.mp3", song("Song", {"Host"}, "Show", 2, 400, {"Pop"}, "MP3"));
	shelf.lib.finish_changes();
	shelf.lib.commit();
	const int64_t jam = shelf.track("Jam"), chapter = shelf.track("Chapter"), episode = shelf.track("Episode"), song_ = shelf.track("Song");
	shelf.lib.note_left(jam, 610.5, 1500, false);
	shelf.lib.note_left(chapter, 100, 400, false);
	shelf.lib.note_left(episode, 120, 400, false);
	shelf.lib.note_left(song_, 120, 400, false);
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(jam), 610.5);
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(chapter), 100);
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(episode), 120);
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(song_), 0);
	// The home page's "Go on": every track left in the middle, with its place, as many as asked for.
	{
		const auto going = shelf.lib.left_off_tracks(10);
		ASSERT_EQ(going.size(), 3u);
		std::map<int64_t, double> places;
		for (const auto& [t, at] : going) places[t.id] = at;
		EXPECT_DOUBLE_EQ(places[jam], 610.5);
		EXPECT_DOUBLE_EQ(places[chapter], 100);
		EXPECT_DOUBLE_EQ(places[episode], 120);
		EXPECT_EQ(shelf.lib.left_off_tracks(2).size(), 2u);
	}
	shelf.lib.note_left(jam, 900, 1500, false);                         // left again, further on
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(jam), 900);
	shelf.lib.note_left(jam, 1500, 1500, true);                         // heard to its end
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(jam), 0);
	shelf.lib.note_left(chapter, 10, 400, false);                       // begun again and left at once
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(chapter), 0);
	EXPECT_DOUBLE_EQ(shelf.lib.left_off(0), 0);
}
