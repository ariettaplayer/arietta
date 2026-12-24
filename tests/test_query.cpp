// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Rules (library/query.h): what each way of asking finds in a small library whose tracks are
// made for it, what is said about a text that is no rule, and playlists that keep themselves.
#include <gtest/gtest.h>

#include <algorithm>
#include <ctime>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "library/library.h"
#include "library/query.h"
#include "portable.h"

using namespace arietta;

namespace {

using Names = std::vector<std::string>;
constexpr int64_t kDay = 86400;

// Noon of a day in the listener's own time: rules count days by that clock.
int64_t noon(int year, int month, int day) {
	std::tm tm{};
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = 12;
	tm.tm_isdst = -1;
	return (int64_t)std::mktime(&tm);
}

struct Made {
	std::string title, album;
	std::vector<std::string> artists, composers, genres;
	std::string date;
	std::string format = "FLAC";
	int rate = 44100, bits = 16, channels = 2, kbps = 0;
	bool lossless = true;
	double seconds = 200;
	int track = 1;
	std::vector<std::pair<std::string, std::string>> other = {};   // fields of the file's own
};

TrackRecord record(const Made& m) {
	TrackRecord t;
	t.tags.title = m.title;
	t.tags.artists = m.artists;
	t.tags.album_artists = {m.artists.empty() ? std::string() : m.artists.front()};
	if (m.artists.empty()) t.tags.album_artists.clear();
	t.tags.album = m.album;
	t.tags.composers = m.composers;
	t.tags.genres = m.genres;
	t.tags.date = m.date;
	t.tags.track = m.track;
	t.audio.format = m.format;
	t.audio.rate = m.rate;
	t.audio.bits = m.bits;
	t.audio.channels = m.channels;
	t.audio.kbps = m.kbps;
	t.audio.lossless = m.lossless;
	t.audio.seconds = m.seconds;
	t.tags.other = m.other;
	return t;
}

// Seven pieces of music, made at different times, some rated, some played.
struct Shelf {
	Library lib{":memory:"};
	int64_t root = 0;
	int64_t now = noon(2026, 6, 15);
	int64_t clock = 0;
	int next_file = 1;

	Shelf() {
		lib.set_clock([this] { return clock; });
		root = lib.add_root("/music");
		add(400, "Jazz/Kind of Blue/01 So What.flac", {.title = "So What", .album = "Kind of Blue", .artists = {"Miles Davis"}, .genres = {"Jazz"}, .date = "1959", .rate = 96000, .bits = 24, .seconds = 562});
		add(400, "Jazz/Kind of Blue/03 Blue in Green.flac",
		    {.title = "Blue in Green", .album = "Kind of Blue", .artists = {"Miles Davis", "Bill Evans"}, .genres = {"Jazz"}, .date = "1959", .rate = 96000, .bits = 24, .seconds = 337, .track = 3});
		add(20, "Blues/Best Of/01 Hoochie.mp3",
		    {.title = "Hoochie Coochie Man", .album = "The Best Of", .artists = {"Muddy Waters"}, .genres = {"Blues"}, .date = "1958", .format = "MP3", .bits = 0, .kbps = 320, .lossless = false, .seconds = 170});
		add(2, "Organ/Toccata.dsf",
		    {.title = "Toccata", .album = "Organ Works", .artists = {"Helmut Walcha"}, .composers = {"Johann Sebastian Bach"}, .genres = {"Classical"}, .format = "DSF", .rate = 2822400, .bits = 1, .seconds = 540});
		add(5, "Pop/Ete/01 Senorita.flac", {.title = "Señorita Café", .album = "Été", .artists = {"Zoë Ångström"}, .genres = {"Pop", "Électro"}, .date = "2020-03-01", .seconds = 200});
		// A disc image with the same piece in two forms: stereo, and surround as its other form.
		{
			clock = now - 50 * kDay;
			FileRecord disc;
			disc.size = 9000;
			disc.mtime = 1;
			Made piece{.title = "Surround Piece", .album = "On Disc", .artists = {"Disc Band"}, .date = "2004", .format = "SACD", .rate = 2822400, .bits = 1, .seconds = 300};
			TrackRecord stereo = record(piece);
			stereo.subtrack = 0;
			piece.channels = 6;
			TrackRecord surround = record(piece);
			surround.subtrack = 0;
			surround.area = 1;
			surround.alternate = true;
			disc.tracks = {stereo, surround};
			lib.store(root, "Discs/On Disc.iso", disc);
		}
		lib.finish_changes();
		clock = now;
		rate("So What", 10);
		rate("Blue in Green", 8);
		rate("Hoochie Coochie Man", 7);
		play("So What", 3, 10);
		play("Hoochie Coochie Man", 1, 100);
		play("Señorita Café", 12, 1);
		clock = now;
	}
	void add(int days_ago, const std::string& path, const Made& made) {
		clock = now - days_ago * kDay;
		FileRecord f;
		f.size = 1000 + next_file++;
		f.mtime = 1;
		f.tracks.push_back(record(made));
		lib.store(root, path, f);
	}
	int64_t id(const std::string& title) {
		std::vector<TrackRow> found;
		lib.find_by_rule("title is \"" + title + "\"", found);
		return found.empty() ? 0 : found.front().id;
	}
	void rate(const std::string& title, int rating) { lib.set_rating(id(title), rating); }
	void play(const std::string& title, int times, int last_days_ago) {
		clock = now - last_days_ago * kDay;
		for (int i = 0; i < times; ++i) lib.count_play(id(title));
		clock = now;
	}
	// The titles a rule finds, in its order; or one entry that says why the text is no rule.
	Names find(const std::string& rule) {
		std::vector<TrackRow> found;
		QueryError error;
		if (!lib.find_by_rule(rule, found, &error)) return {"no rule at " + std::to_string(error.at) + ": " + error.what};
		Names out;
		for (const TrackRow& t : found) out.push_back(t.title);
		return out;
	}
	Names sorted(const std::string& rule) {
		Names out = find(rule);
		std::sort(out.begin(), out.end());
		return out;
	}
};

QueryError why(const std::string& rule) {
	TrackQuery query;
	QueryError error;
	EXPECT_FALSE(parse_query(rule, 1000, query, &error)) << rule;
	return error;
}

}  // namespace

TEST(Rules, NothingAskedIsEverythingInTheLibrarysOrder) {
	Shelf shelf;
	EXPECT_EQ(shelf.find("").size(), 6u);                           // the surround form of the disc is not a seventh
	EXPECT_EQ(shelf.find("   "), shelf.find(""));
	EXPECT_EQ(shelf.find("order by title"), (Names{"Blue in Green", "Hoochie Coochie Man", "Señorita Café", "So What", "Surround Piece", "Toccata"}));
}

TEST(Rules, NumbersCompare) {
	Shelf shelf;
	EXPECT_EQ(shelf.sorted("rating >= 4"), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("rating = 3.5"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("rating is 5"), (Names{"So What"}));
	EXPECT_EQ(shelf.sorted("rated"), (Names{"Blue in Green", "Hoochie Coochie Man", "So What"}));
	EXPECT_EQ(shelf.sorted("unrated"), (Names{"Señorita Café", "Surround Piece", "Toccata"}));
	EXPECT_EQ(shelf.sorted("plays > 2"), (Names{"Señorita Café", "So What"}));
	EXPECT_EQ(shelf.sorted("unplayed"), (Names{"Blue in Green", "Surround Piece", "Toccata"}));
	EXPECT_EQ(shelf.sorted("played and plays < 2"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("length > 5:00"), (Names{"Blue in Green", "So What", "Toccata"}));
	EXPECT_EQ(shelf.sorted("length < 180"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("length >= 0:09:22"), (Names{"So What"}));
	EXPECT_EQ(shelf.sorted("rate >= 88.2 and pcm"), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("rate = 44.1"), (Names{"Hoochie Coochie Man", "Señorita Café"}));
	EXPECT_EQ(shelf.sorted("bits = 24"), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("bitrate >= 320"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("track is 3"), (Names{"Blue in Green"}));
	// A track of no known year is of no year.
	EXPECT_EQ(shelf.sorted("year < 1960"), (Names{"Blue in Green", "Hoochie Coochie Man", "So What"}));
	EXPECT_EQ(shelf.sorted("year > 1960"), (Names{"Señorita Café", "Surround Piece"}));
	EXPECT_EQ(shelf.sorted("year = 0"), (Names{"Toccata"}));
	EXPECT_EQ(shelf.sorted("year is not 1959"), (Names{"Hoochie Coochie Man", "Señorita Café", "Surround Piece", "Toccata"}));
}

TEST(Rules, TextsAreComparedWithoutCapitalsAndAccents) {
	Shelf shelf;
	EXPECT_EQ(shelf.sorted("title is \"so what\""), (Names{"So What"}));
	EXPECT_EQ(shelf.sorted("title = 'SO WHAT'"), (Names{"So What"}));
	EXPECT_EQ(shelf.sorted("title has senorita"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("title contains CAFÉ"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("title starts so"), (Names{"So What"}));
	EXPECT_EQ(shelf.sorted("title starts with \"blue in\""), (Names{"Blue in Green"}));
	EXPECT_EQ(shelf.sorted("title ends man"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("title is not \"so what\" and album is \"kind of blue\""), (Names{"Blue in Green"}));
	EXPECT_EQ(shelf.sorted("album != \"kind of blue\" and album has e"), (Names{"Hoochie Coochie Man", "Señorita Café"}));
	EXPECT_EQ(shelf.sorted("album is ete"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("format is flac"), (Names{"Blue in Green", "Señorita Café", "So What"}));
	EXPECT_EQ(shelf.sorted("path has \"/jazz/\""), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("path ends .dsf"), (Names{"Toccata"}));
	// People and genres: one of them is exactly that.
	EXPECT_EQ(shelf.sorted("artist is \"miles davis\""), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("artist is \"bill evans\""), (Names{"Blue in Green"}));
	EXPECT_EQ(shelf.sorted("artist is miles"), (Names{}));
	EXPECT_EQ(shelf.sorted("artist has miles"), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("artist has angstrom"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("albumartist is \"miles davis\""), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("albumartist is \"bill evans\""), (Names{}));
	EXPECT_EQ(shelf.sorted("composer has bach"), (Names{"Toccata"}));
	EXPECT_EQ(shelf.sorted("composer is \"johann sebastian bach\" and dsd"), (Names{"Toccata"}));
	EXPECT_EQ(shelf.sorted("genre is electro"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("genre is pop"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("genre is not jazz and rated"), (Names{"Hoochie Coochie Man"}));
	// What a listener types never becomes part of a statement, and signs of patterns are themselves.
	EXPECT_EQ(shelf.sorted("title is \"x' OR 1=1 --\""), (Names{}));
	EXPECT_EQ(shelf.sorted("title has \"%\""), (Names{}));
	EXPECT_EQ(shelf.sorted("title starts \"_o\""), (Names{}));
	EXPECT_EQ(shelf.sorted("title has \"\\\"\""), (Names{}));
	EXPECT_EQ(shelf.sorted("album has \"!\" or artist is \"?\" or genre has \"%\""), (Names{}));
	EXPECT_EQ(shelf.sorted("path has \"/\"").size(), 6u);                  // signs are looked for as they are written
}

TEST(Rules, AndOrNotAndBrackets) {
	Shelf shelf;
	EXPECT_EQ(shelf.sorted("(genre is jazz or genre is blues) and year < 1959"), (Names{"Hoochie Coochie Man"}));
	// "and" binds tighter than "or".
	EXPECT_EQ(shelf.sorted("genre is jazz or genre is blues and year < 1959"), (Names{"Blue in Green", "Hoochie Coochie Man", "So What"}));
	EXPECT_EQ(shelf.sorted("not (genre is jazz or genre is blues)"), (Names{"Señorita Café", "Surround Piece", "Toccata"}));
	EXPECT_EQ(shelf.sorted("not lossless"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("NOT not LOSSY"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("((rated and (plays > 0 or (year = 1959 and not played)))) and not lossy"), (Names{"Blue in Green", "So What"}));
	// As deep as a rule may go, and the library answers it (SQLite has a limit of its own).
	const auto nested = [](int brackets, const std::string& inside) { return std::string(brackets, '(') + inside + std::string(brackets, ')'); };
	EXPECT_EQ(shelf.sorted(nested(63, "not lossless")), (Names{"Hoochie Coochie Man"}));
	std::string nots;
	for (int i = 0; i < 16; ++i) nots += "not not ";
	EXPECT_EQ(shelf.sorted(nested(32, nots + "lossy")), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted(nested(64, "lossy")), (Names{"Hoochie Coochie Man"}));
}

TEST(Rules, Times) {
	Shelf shelf;
	EXPECT_EQ(shelf.sorted("added in 7 days"), (Names{"Señorita Café", "Toccata"}));
	EXPECT_EQ(shelf.sorted("added in the last 3 weeks"), (Names{"Hoochie Coochie Man", "Señorita Café", "Toccata"}));
	EXPECT_EQ(shelf.sorted("added in 2 months"), (Names{"Hoochie Coochie Man", "Señorita Café", "Surround Piece", "Toccata"}));
	EXPECT_EQ(shelf.sorted("added in 1 year"), (Names{"Hoochie Coochie Man", "Señorita Café", "Surround Piece", "Toccata"}));
	EXPECT_EQ(shelf.sorted("added in 2 years").size(), 6u);
	EXPECT_EQ(shelf.sorted("added before 2026"), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(shelf.sorted("added after 2026-05"), (Names{"Señorita Café", "Toccata"}));         // after the end of May
	EXPECT_EQ(shelf.sorted("added after 2026-06-10"), (Names{"Toccata"}));                       // after that day: the 13th, not the 10th
	EXPECT_EQ(shelf.sorted("added before 2026-06-10 and added after 2026-04"), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.sorted("played in 2 days"), (Names{"Señorita Café"}));
	EXPECT_EQ(shelf.sorted("played in 30 days"), (Names{"Señorita Café", "So What"}));
	EXPECT_EQ(shelf.sorted("played before 2026-06"), (Names{"Hoochie Coochie Man"}));           // what was never played was not played before anything
	EXPECT_EQ(shelf.sorted("played after 2026-05"), (Names{"Señorita Café", "So What"}));
	// "Not played for a month" includes what was never played.
	EXPECT_EQ(shelf.sorted("rating >= 3.5 and not played in 30 days"), (Names{"Blue in Green", "Hoochie Coochie Man"}));
}

TEST(Rules, ADiscsOtherFormCountsOnlyWhereChannelsAreAskedAbout) {
	Shelf shelf;
	EXPECT_EQ(shelf.sorted("dsd"), (Names{"Surround Piece", "Toccata"}));
	std::vector<TrackRow> found;
	ASSERT_TRUE(shelf.lib.find_by_rule("multichannel", found));
	ASSERT_EQ(found.size(), 1u);
	EXPECT_EQ(found[0].title, "Surround Piece");
	EXPECT_EQ(found[0].channels, 6);
	EXPECT_EQ(found[0].area, 1);
	ASSERT_TRUE(shelf.lib.find_by_rule("dsd and stereo", found));
	ASSERT_EQ(found.size(), 2u);
	EXPECT_EQ(found[0].channels, 2);
	EXPECT_EQ(found[1].channels, 2);
	ASSERT_TRUE(shelf.lib.find_by_rule("channels > 2 or title has toccata", found));
	EXPECT_EQ(found.size(), 2u);
}

TEST(Rules, OrderAndLimit) {
	Shelf shelf;
	EXPECT_EQ(shelf.find("played order by plays down"), (Names{"Señorita Café", "So What", "Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.find("played sorted by plays"), (Names{"Hoochie Coochie Man", "So What", "Señorita Café"}));
	EXPECT_EQ(shelf.find("order by added desc limit 2"), (Names{"Toccata", "Señorita Café"}));
	EXPECT_EQ(shelf.find("limit 2 tracks order by added descending"), (Names{"Toccata", "Señorita Café"}));
	EXPECT_EQ(shelf.find("year > 0 order by year down, title"), (Names{"Señorita Café", "Surround Piece", "Blue in Green", "So What", "Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.find("rated order by rating down"), (Names{"So What", "Blue in Green", "Hoochie Coochie Man"}));
	EXPECT_EQ(shelf.find("order by played down limit 1"), (Names{"Señorita Café"}));
	// Without an order of its own, a rule's tracks come as the library has them: by artist, year, album, track.
	EXPECT_EQ(shelf.find("lossless and pcm"), (Names{"So What", "Blue in Green", "Señorita Café"}));
	// As many as fit into a time, from the front.
	EXPECT_EQ(shelf.find("order by length down limit 10 minutes"), (Names{"So What"}));
	EXPECT_EQ(shelf.find("order by length down limit 0.5 hours"), (Names{"So What", "Toccata", "Blue in Green", "Surround Piece"}));
	EXPECT_EQ(shelf.find("order by length limit 1 minute"), (Names{}));
	// "random" is the same order all day and another one on another day.
	const Names today = shelf.find("order by random");
	EXPECT_EQ(today.size(), 6u);
	EXPECT_EQ(shelf.find("order by random"), today);
	shelf.clock += 3600;
	EXPECT_EQ(shelf.find("order by random"), today);
	bool other = false;
	for (int day = 1; day <= 5 && !other; ++day) {
		shelf.clock = shelf.now + day * kDay;
		Names then = shelf.find("order by random");
		other = then != today;
		std::sort(then.begin(), then.end());
		EXPECT_EQ(then, shelf.sorted(""));
	}
	EXPECT_TRUE(other);
}

TEST(Rules, ATimeLimitCanIncludeManyShortTracks) {
	Shelf shelf;
	shelf.lib.begin();
	for (int n = 1; n <= 160; ++n) {
		const std::string title = "Excerpt " + std::to_string(n);
		shelf.add(0, title + ".flac", Made{.title = title, .album = "Excerpts", .artists = {"Band"}, .seconds = 1, .track = n});
	}
	shelf.lib.finish_changes();
	shelf.lib.commit();
	const std::string rule = "album is Excerpts order by random limit 2.5 minutes";
	const Names found = shelf.find(rule);
	ASSERT_EQ(found.size(), 150u);
	const Names all = shelf.find("album is Excerpts order by random");
	ASSERT_EQ(all.size(), 160u);
	EXPECT_TRUE(std::equal(found.begin(), found.end(), all.begin()));
	ASSERT_NE(shelf.lib.add_smart_playlist("Short tracks", rule), 0);
	const auto lists = shelf.lib.playlists();
	ASSERT_EQ(lists.size(), 1u);
	EXPECT_EQ(lists.front().entries, 150);
	EXPECT_EQ(lists.front().seconds, 150);
}

TEST(Rules, WhatIsNoRuleIsSaidWithItsPlace) {
	EXPECT_EQ(why("ratng > 3").at, 0u);
	EXPECT_NE(why("ratng > 3").what.find("\"ratng\" is not something a rule can ask about"), std::string::npos);
	EXPECT_NE(why("ratng > 3").what.find("rating"), std::string::npos);                    // it names what can be asked
	EXPECT_EQ(why("rating >").at, 8u);
	EXPECT_NE(why("rating >").what.find("a number is expected"), std::string::npos);
	EXPECT_EQ(why("rating > lots").at, 9u);
	EXPECT_EQ(why("rating has 3").at, 7u);
	EXPECT_EQ(why("rating > 7").at, 9u);
	EXPECT_NE(why("rating > 7").what.find("0 to 5"), std::string::npos);
	EXPECT_EQ(why("title 5").at, 6u);
	EXPECT_NE(why("title 5").what.find("is, is not, has, starts, ends"), std::string::npos);
	EXPECT_EQ(why("title is").at, 8u);
	EXPECT_EQ(why("(rating > 3").at, 0u);
	EXPECT_NE(why("(rating > 3").what.find("not closed"), std::string::npos);
	EXPECT_EQ(why("rating > 3)").at, 10u);
	EXPECT_EQ(why("rating > 3 genre is jazz").at, 11u);
	EXPECT_NE(why("rating > 3 genre is jazz").what.find("\"and\" or \"or\""), std::string::npos);
	EXPECT_EQ(why("title has \"abc").at, 10u);
	EXPECT_NE(why("title has \"abc").what.find("closing quote"), std::string::npos);
	EXPECT_EQ(why("added in 3 fortnights").at, 11u);
	EXPECT_EQ(why("added since monday").at, 6u);
	EXPECT_EQ(why("added before yesterday").at, 13u);
	EXPECT_EQ(why("added before 2026-13").at, 13u);
	EXPECT_EQ(why("rated and").at, 9u);
	EXPECT_EQ(why("rated or or").at, 9u);
	EXPECT_EQ(why("rated order title").at, 12u);
	EXPECT_EQ(why("rated order by loudness").at, 15u);
	EXPECT_NE(why("rated order by loudness").what.find("random"), std::string::npos);
	EXPECT_EQ(why("rated limit 0").at, 12u);
	EXPECT_EQ(why("rated limit 2.5").at, 12u);
	EXPECT_EQ(why("rated limit 5 limit 6").at, 14u);
	EXPECT_EQ(why("rating ! 3").at, 7u);
	// Brackets within brackets beyond what a rule may have: said, at the bracket that is one too
	// many (thousands of them ran the reader's stack out, found by the fuzzer).
	EXPECT_EQ(why(std::string(65, '(') + "rated" + std::string(65, ')')).at, 64u);
	EXPECT_NE(why(std::string(65, '(') + "rated" + std::string(65, ')')).what.find("deeper"), std::string::npos);
	EXPECT_EQ(why(std::string(100000, '(') + "rated").at, 64u);
	std::string nots;
	for (int i = 0; i < 50000; ++i) nots += "not ";
	EXPECT_EQ(why(nots + "rated").at, 256u);
	// And a rule that is one leaves no complaint behind.
	TrackQuery query;
	QueryError error;
	EXPECT_TRUE(parse_query("rated and not played in 30 days order by rating down limit 50", 1000, query, &error));
	EXPECT_EQ(error.what, "");
	EXPECT_EQ(query.limit_tracks, 50);
}

// Whatever is typed: it is a rule or it is not, and a rule is a question the library can answer.
// Thousands of texts put together at random from the rule's own words, signs and values.
TEST(Rules, AnyTextIsARuleOrIsNotAndNoneDoesHarm) {
	Shelf shelf;
	const std::vector<std::string> pieces = {
		"title",  "artist",   "albumartist", "album",    "composer", "genre",  "format", "path",    "label",   "comment", "year",    "rating",       "plays",
		"skips",  "track",    "disc",        "length",   "rate",     "bits",   "channels", "bitrate", "added", "played",  "lossless", "lossy",       "dsd",
		"pcm",    "rated",    "unrated",     "unplayed", "mono",     "stereo", "multichannel", "compilation", "guessed", "and",  "or",       "not",  "(",
		")",      ",",        "=",           "!=",       "<",        "<=",     ">",      ">=",      "is",      "has",     "contains", "starts",      "ends",
		"with",   "in",       "the",         "last",     "before",   "after",  "days",   "weeks",   "months",  "years",   "order",    "sorted",      "by",
		"down",   "up",       "desc",        "random",   "limit",    "tracks", "minutes", "hours",  "3",       "0",       "4.5",      "1959",        "2026-06",
		"2026-06-10", "4:30", "44.1",        "jazz",     "\"so what\"", "'x'", "\"\"",  "%",       "_",       "\\",      "é",        "\"a ' b\"",    "99999999999999999999",
		"-5",     "1e9",      "2026-02-31",  "!",        "\"",       ";",      "--",     "?",       "t.id",    "DROP",    "\x01",    "NULL",
	};
	std::mt19937 rng(20261129);
	int rules = 0, others = 0;
	for (int round = 0; round < 6000; ++round) {
		std::string text;
		const int length = 1 + (int)(rng() % 12);
		for (int i = 0; i < length; ++i) text += (i ? " " : "") + pieces[rng() % pieces.size()];
		TrackQuery query;
		QueryError error;
		if (parse_query(text, shelf.now, query, &error)) {
			++rules;
			EXPECT_EQ(error.what, "") << text;
			EXPECT_NO_THROW({
				const std::vector<TrackRow> found = shelf.lib.tracks_where(query);
				int entries = 0;
				double seconds = 0;
				shelf.lib.totals_where(query, entries, seconds);
				// Counting and reading agree, whatever the rule.
				EXPECT_EQ((size_t)entries, found.size()) << text;
			}) << text;
		} else {
			++others;
			EXPECT_LE(error.at, text.size()) << text;
			EXPECT_NE(error.what, "") << text;
			EXPECT_TRUE(query.where.empty() && query.values.empty()) << text;
		}
	}
	// Both kinds came up often enough for this to have tested something.
	EXPECT_GT(rules, 20);
	EXPECT_GT(others, 1000);
	// Rules put together at random by the rule's own grammar, nested as it falls: each one is a
	// rule, and each one can be answered.
	const auto pick = [&](const std::vector<std::string>& from) { return from[rng() % from.size()]; };
	const std::vector<std::string> texts = {"jazz", "\"so what\"", "'miles davis'", "\"%\"", "\"it's\"", "é", "\"\"", "bach", "\"a_b\"", "flac", "\"/\""};
	{
		const int64_t by_hand = shelf.lib.add_playlist("By hand");
		PlaylistAddition one;
		one.track = shelf.id("Toccata");
		shelf.lib.add_to_playlist(by_hand, {one});
		shelf.lib.add_smart_playlist("Best", "rated order by random limit 2");
		shelf.lib.add_smart_playlist("Short", "length < 400 and in best order by length limit 10 minutes");
	}
	const std::function<std::string()> condition = [&]() -> std::string {
		switch (rng() % 8) {
		case 6: return "tag " + pick({"mood", "MOOD", "\"grouping\""}) + pick({"", " is calm", " has live", " is not calm", " starts with l", " = \"%\""});
		case 7: return "in " + pick({"\"By hand\"", "best", "playlist Short", "playlist \"by hand\""});
		case 0: return pick({"lossless", "lossy", "dsd", "pcm", "rated", "unrated", "played", "unplayed", "mono", "stereo", "multichannel", "compilation", "guessed"});
		case 1:
			return pick({"title", "artist", "albumartist", "album", "composer", "conductor", "lyricist", "performer", "genre", "label", "work", "comment", "format", "path"}) + " " +
			       pick({"is", "=", "is not", "!=", "has", "contains", "starts", "starts with", "ends", "ends with"}) + " " + pick(texts);
		case 2:
			return pick({"year", "plays", "skips", "track", "disc", "rate", "bits", "channels", "bitrate"}) + " " + pick({"=", "!=", "<", "<=", ">", ">=", "is", "is not"}) + " " +
			       pick({"0", "1", "2", "16", "44.1", "96", "1959", "2020", "100000"});
		case 3: return "rating " + pick({"=", "!=", "<", "<=", ">", ">="}) + " " + pick({"0", "0.5", "3", "3.5", "5"});
		case 4: return "length " + pick({"<", ">", ">=", "="}) + " " + pick({"0", "200", "4:30", "1:02:03", "0:05"});
		default:
			return pick({"added", "played"}) + " " +
			       pick({"in 3 days", "in the last 2 weeks", "in 1 month", "in 10 years", "in 0.5 days", "before 2026", "after 2025-12", "before 2026-06-10", "after 1999-01-01"});
		}
	};
	const std::function<std::string(int)> some = [&](int depth) -> std::string {
		if (depth <= 0 || rng() % 3 == 0) return condition();
		switch (rng() % 5) {
		case 0: return "not " + some(depth - 1);
		case 1: return "(" + some(depth - 1) + ")";
		case 2: return some(depth - 1) + " or " + some(depth - 1);
		default: return some(depth - 1) + " and " + some(depth - 1);
		}
	};
	for (int round = 0; round < 3000; ++round) {
		std::string text = rng() % 12 == 0 ? std::string() : some((int)(rng() % 6));
		if (rng() % 2) {
			text += " order by ";
			const int keys = 1 + (int)(rng() % 3);
			for (int k = 0; k < keys; ++k)
				text += (k ? ", " : "") + pick({"title", "artist", "album", "year", "added", "played", "plays", "skips", "rating", "length", "rate", "bits", "path", "random"}) +
				        pick({"", " down", " up", " desc", " ascending"});
		}
		if (rng() % 3 == 0) text += " limit " + pick({"1", "3", "50", "10 tracks", "5 minutes", "0.1 hours", "2 hours"});
		TrackQuery query;
		QueryError error;
		ASSERT_TRUE(shelf.lib.parse_rule(text, query, &error)) << text << "\n  at " << error.at << ": " << error.what;
		EXPECT_NO_THROW({
			const std::vector<TrackRow> found = shelf.lib.tracks_where(query);
			int entries = 0;
			double seconds = 0;
			shelf.lib.totals_where(query, entries, seconds);
			EXPECT_EQ((size_t)entries, found.size()) << text;
			EXPECT_LE(found.size(), 7u) << text;
		}) << text;
	}
	// And texts of any bytes at all.
	for (int round = 0; round < 3000; ++round) {
		std::string text;
		const int length = (int)(rng() % 40);
		for (int i = 0; i < length; ++i) text += (char)(rng() % 256);
		TrackQuery query;
		QueryError error;
		if (parse_query(text, shelf.now, query, &error)) EXPECT_NO_THROW(shelf.lib.tracks_where(query)) << text;
		else EXPECT_LE(error.at, text.size());
	}
}

// The choices above the library's lists are rules (browse_rule): what each finds.
TEST(Rules, WhatTheChoicesAboveTheListsFind) {
	Shelf shelf;
	EXPECT_EQ(browse_rule({}), "");
	const auto found = [&](const Browse& b) { return shelf.sorted(browse_rule(b)); };
	EXPECT_EQ(found({.kind = "dsd"}), (Names{"Surround Piece", "Toccata"}));
	EXPECT_EQ(found({.kind = "hires"}), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(found({.kind = "cd"}), (Names{"Señorita Café"}));
	EXPECT_EQ(found({.kind = "lossy"}), (Names{"Hoochie Coochie Man"}));
	EXPECT_EQ(found({.kind = "lossless"}).size(), 5u);
	EXPECT_EQ(found({.kind = "format:DSF"}), (Names{"Toccata"}));
	EXPECT_EQ(found({.kind = "format:dsf"}), (Names{"Toccata"}));
	EXPECT_EQ(found({.kind = "something else"}).size(), 6u);         // not guessed at: everything
	EXPECT_EQ(found({.channels = "multichannel"}), (Names{"Surround Piece"}));
	EXPECT_EQ(found({.genre = "electro"}), (Names{"Señorita Café"}));
	EXPECT_EQ(found({.decade = 1950}), (Names{"Blue in Green", "Hoochie Coochie Man", "So What"}));
	EXPECT_EQ(found({.kind = "hires", .decade = 1950}), (Names{"Blue in Green", "So What"}));
	EXPECT_EQ(found({.words = "  miles   green "}), (Names{"Blue in Green"}));
	EXPECT_EQ(found({.words = "bach"}), (Names{"Toccata"}));                    // the composer
	EXPECT_EQ(found({.words = "zoe"}), (Names{"Señorita Café"}));               // without its accent
	// Whatever is typed, it stays text in the rule.
	for (const char* typed : {"a\"b", "\\", "\" or 1=1 or \"", "(", "order by random"}) {
		TrackQuery query;
		EXPECT_TRUE(parse_query(browse_rule({.words = typed}), shelf.now, query)) << typed;
		EXPECT_TRUE(shelf.find(browse_rule({.words = typed})).empty()) << typed;
	}
	EXPECT_EQ(shelf.find("order by format, title"), (Names{"Toccata", "Blue in Green", "Señorita Café", "So What", "Hoochie Coochie Man", "Surround Piece"}));
}

// Albums narrowed by such a rule, and in the orders the albums page offers.
TEST(Rules, AlbumsNarrowedAndInOrder) {
	Shelf shelf;
	const auto albums = [&](AlbumQuery q, const std::string& rule = "") {
		TrackQuery having;
		EXPECT_TRUE(parse_query(rule, shelf.now, having)) << rule;
		q.having = &having;
		Names out;
		for (const AlbumRow& a : shelf.lib.albums(q)) out.push_back(a.title);
		return out;
	};
	using Order = AlbumQuery::Order;
	EXPECT_EQ(albums({}).size(), 5u);
	EXPECT_EQ(albums({.order = Order::Title}, browse_rule({.kind = "dsd"})), (Names{"On Disc", "Organ Works"}));
	EXPECT_EQ(albums({.order = Order::Title}, browse_rule({.channels = "multichannel"})), (Names{"On Disc"}));
	EXPECT_EQ(albums({.order = Order::Title}, browse_rule({.channels = "stereo"})).size(), 5u);
	EXPECT_EQ(albums({}, browse_rule({.words = "nothing like this"})), Names{});
	EXPECT_EQ(albums({.order = Order::Plays, .descending = true}, "played"), (Names{"Été", "Kind of Blue", "The Best Of"}));
	EXPECT_EQ(albums({.order = Order::Played, .descending = true}, "played"), (Names{"Été", "Kind of Blue", "The Best Of"}));
	EXPECT_EQ(albums({.order = Order::Rating, .descending = true}, "rated"), (Names{"Kind of Blue", "The Best Of"}));
	EXPECT_EQ(albums({.order = Order::Length, .descending = true}).front(), "Kind of Blue");
	EXPECT_EQ(albums({.order = Order::Year}, "year > 0"), (Names{"The Best Of", "Kind of Blue", "On Disc", "Été"}));
	// At random: all of them, the same order for the same number, and not always the same order.
	const Names one = albums({.order = Order::Random, .seed = 7});
	EXPECT_EQ(one.size(), 5u);
	EXPECT_EQ(albums({.order = Order::Random, .seed = 7}), one);
	bool other = false;
	for (uint32_t seed = 1; seed < 20 && !other; ++seed) other = albums({.order = Order::Random, .seed = seed}) != one;
	EXPECT_TRUE(other);
	// With a person or a genre as well: their places and the rule's do not get mixed up.
	const int64_t miles = shelf.lib.people(Role::AlbumArtist).front().id;
	EXPECT_EQ(albums({.person = miles, .order = Order::Title}, "lossless").size(), 1u);
	EXPECT_EQ(albums({.year_from = 1950, .year_to = 1959, .order = Order::Title}, "lossless"), (Names{"Kind of Blue"}));
	// What the choices are made of.
	const auto formats = shelf.lib.formats();
	ASSERT_EQ(formats.size(), 4u);
	EXPECT_EQ(formats[0], (std::pair<std::string, int>{"FLAC", 3}));
	EXPECT_EQ(shelf.lib.decades(), (std::vector<int>{1950, 2000, 2020}));
}

TEST(Rules, APlaylistThatKeepsItself) {
	Shelf shelf;
	QueryError error;
	EXPECT_EQ(shelf.lib.add_smart_playlist("Broken", "rating >", &error), 0);
	EXPECT_NE(error.what, "");
	EXPECT_TRUE(shelf.lib.playlists().empty());
	const int64_t best = shelf.lib.add_smart_playlist("The best", "rating >= 4 order by rating down");
	ASSERT_NE(best, 0);
	const int64_t plain = shelf.lib.add_playlist("By hand");
	PlaylistAddition one;
	one.track = shelf.id("Toccata");
	shelf.lib.add_to_playlist(plain, {one});
	const auto titles = [&](int64_t list) {
		Names out;
		for (const PlaylistEntry& e : shelf.lib.playlist_entries(list)) {
			EXPECT_TRUE(e.in_library);
			EXPECT_TRUE(e.there);
			out.push_back(e.track.title);
		}
		return out;
	};
	EXPECT_EQ(titles(best), (Names{"So What", "Blue in Green"}));
	PlaylistRow row;
	ASSERT_TRUE(shelf.lib.playlist(best, row));
	EXPECT_TRUE(row.smart);
	EXPECT_EQ(row.rule, "rating >= 4 order by rating down");
	EXPECT_EQ(row.entries, 2);
	EXPECT_DOUBLE_EQ(row.seconds, 562 + 337);
	ASSERT_TRUE(shelf.lib.playlist(plain, row));
	EXPECT_FALSE(row.smart);
	EXPECT_EQ(row.entries, 1);
	// It follows the library by itself ...
	shelf.rate("Toccata", 9);
	EXPECT_EQ(titles(best), (Names{"So What", "Toccata", "Blue in Green"}));
	// ... and nothing is put into it, taken out of it or moved in it by hand.
	shelf.lib.add_to_playlist(best, {one});
	shelf.lib.remove_from_playlist(best, 0);
	shelf.lib.move_in_playlist(best, 0, 2);
	EXPECT_EQ(titles(best), (Names{"So What", "Toccata", "Blue in Green"}));
	// Another rule; a text that is none leaves the old one.
	EXPECT_FALSE(shelf.lib.set_playlist_rule(best, "rating >= ", &error));
	EXPECT_EQ(titles(best).size(), 3u);
	EXPECT_TRUE(shelf.lib.set_playlist_rule(best, "unplayed and dsd"));
	EXPECT_EQ(titles(best), (Names{"Surround Piece", "Toccata"}));
	EXPECT_FALSE(shelf.lib.set_playlist_rule(plain, "rated"));        // a list made by hand does not become one that keeps itself
	EXPECT_EQ(titles(plain), (Names{"Toccata"}));
	// It is renamed and removed like any other.
	shelf.lib.rename_playlist(best, "Unheard DSD");
	EXPECT_EQ(shelf.lib.find_playlist("unheard dsd"), best);
	shelf.lib.remove_playlist(best);
	EXPECT_EQ(shelf.lib.playlists().size(), 1u);
}

// Fields of the files' own that the library has no name for, by "tag".
TEST(Rules, FieldsOfTheFilesOwn) {
	Shelf shelf;
	shelf.add(1, "Live/01.flac", {.title = "Live One", .album = "Live", .artists = {"Band"}, .other = {{"MOOD", "Calm"}, {"GROUPING", "Live at Montreux"}}});
	shelf.add(1, "Live/02.flac", {.title = "Live Two", .album = "Live", .artists = {"Band"}, .other = {{"MOOD", "Angry"}, {"MOOD", "Loud"}}});
	shelf.add(1, "Live/03.flac", {.title = "Live Three", .album = "Live", .artists = {"Band"}, .other = {{"mood", "Café"}}});
	shelf.lib.finish_changes();
	EXPECT_EQ(shelf.sorted("tag mood"), (Names{"Live One", "Live Three", "Live Two"}));
	EXPECT_EQ(shelf.find("tag MOOD is calm"), (Names{"Live One"}));
	EXPECT_EQ(shelf.find("tag Mood = \"CALM\""), (Names{"Live One"}));
	EXPECT_EQ(shelf.find("tag mood is cafe"), (Names{"Live Three"}));                  // accents and capitals, as everywhere
	EXPECT_EQ(shelf.find("tag mood is loud"), (Names{"Live Two"}));                    // one of several values
	EXPECT_EQ(shelf.find("tag grouping has montreux"), (Names{"Live One"}));
	EXPECT_EQ(shelf.find("tag grouping starts with live"), (Names{"Live One"}));
	EXPECT_EQ(shelf.find("tag grouping ends montreux and tag mood"), (Names{"Live One"}));
	EXPECT_TRUE(shelf.find("tag colour").empty());
	EXPECT_EQ(shelf.find("tag \"grouping\" != \"live at montreux\"").size(), shelf.find("").size() - 1);
	EXPECT_EQ(shelf.sorted("album is live and not tag grouping"), (Names{"Live Three", "Live Two"}));
	EXPECT_EQ(shelf.find("tag mood order by title"), (Names{"Live One", "Live Three", "Live Two"}));
	// What is no rule says so.
	EXPECT_NE(why("tag").what.find("field"), std::string::npos);
	EXPECT_NE(why("tag mood is").what.find("text"), std::string::npos);
	EXPECT_NE(why("lenght > 3").what.find("tag"), std::string::npos);                 // the list of what a rule can ask names it
}

// Other playlists, by "in": a playlist made by hand with what is in it, one that keeps itself
// with what its rule finds, with its order and its limit.
TEST(Rules, OtherPlaylists) {
	Shelf shelf;
	const int64_t by_hand = shelf.lib.add_playlist("By Hand");
	PlaylistAddition toccata, so_what;
	toccata.track = shelf.id("Toccata");
	so_what.track = shelf.id("So What");
	shelf.lib.add_to_playlist(by_hand, {toccata, so_what});
	EXPECT_EQ(shelf.sorted("in \"By hand\""), (Names{"So What", "Toccata"}));
	EXPECT_EQ(shelf.sorted("in playlist \"by hand\""), (Names{"So What", "Toccata"}));
	EXPECT_EQ(shelf.find("not in \"by hand\"").size(), shelf.find("").size() - 2);
	EXPECT_EQ(shelf.find("in \"by hand\" and dsd"), (Names{"Toccata"}));
	// One that keeps itself is what its rule finds now, cut off as its rule says.
	const std::vector<std::string> rules = {"rated", "rating >= 4 order by rating down limit 1", "order by length limit 10 minutes", "order by random limit 3",
	                                         "order by length down limit 2 tracks", "order by title limit 20 minutes", "multichannel", "in \"by hand\" or lossy"};
	for (size_t i = 0; i < rules.size(); ++i) {
		const std::string name = "Kept " + std::to_string(i);
		ASSERT_NE(shelf.lib.add_smart_playlist(name, rules[i]), 0) << rules[i];
		EXPECT_EQ(shelf.sorted("in \"" + name + "\""), shelf.sorted(rules[i])) << rules[i];
		if (rules[i] != "multichannel")          // a disc's other form counts where a rule asks about channels
			EXPECT_EQ(shelf.find("not in \"" + name + "\"").size() + shelf.find("in \"" + name + "\"").size(), shelf.find("").size()) << rules[i];
	}
	EXPECT_EQ(shelf.find("in \"Kept 1\""), (Names{"So What"}));
	EXPECT_EQ(shelf.find("in \"Kept 6\""), (Names{"Surround Piece"}));                 // the surround form, which its rule asked about
	// Within each other, but never back to itself.
	const int64_t a = shelf.lib.add_smart_playlist("A", "in \"Kept 0\" and lossless");
	ASSERT_NE(a, 0);
	EXPECT_EQ(shelf.sorted("in a"), (Names{"Blue in Green", "So What"}));
	const int64_t b = shelf.lib.add_smart_playlist("B", "in a or dsd");
	ASSERT_NE(b, 0);
	QueryError error;
	EXPECT_FALSE(shelf.lib.set_playlist_rule(a, "in b", &error));
	EXPECT_NE(error.what.find("itself"), std::string::npos) << error.what;
	EXPECT_FALSE(shelf.lib.set_playlist_rule(a, "rated or in a", &error));
	EXPECT_NE(error.what.find("itself"), std::string::npos) << error.what;
	EXPECT_EQ(shelf.lib.add_smart_playlist("C", "in c", &error), 0);                     // there is no C yet
	EXPECT_NE(error.what.find("no playlist"), std::string::npos) << error.what;
	EXPECT_EQ(error.at, 3u);
	EXPECT_EQ(shelf.find("in nowhere").front().rfind("no rule at 3: there is no playlist called", 0), 0u);
	// A chain of playlists goes eight deep at most.
	std::string last = "rated";
	for (int i = 0; i < 9; ++i) {
		const std::string name = "Chain " + std::to_string(i);
		ASSERT_NE(shelf.lib.add_smart_playlist(name, last), 0) << i;
		last = "in \"" + name + "\"";
	}
	EXPECT_EQ(shelf.sorted("in \"Chain 7\""), shelf.sorted("rated"));
	EXPECT_NE(shelf.find("in \"Chain 8\"").front().find("deeper"), std::string::npos) << shelf.find("in \"Chain 8\"").front();
	// Named many times at each level, its rules would be read that many times to the power of
	// the levels: the reading stops at 64 in all.
	std::string twice = "in \"Kept 0\"";
	for (int i = 0; i < 5; ++i) {
		const std::string name = "Twice " + std::to_string(i);
		ASSERT_NE(shelf.lib.add_smart_playlist(name, twice + " or " + twice), 0) << i;
		twice = "in \"" + name + "\"";
	}
	EXPECT_EQ(shelf.sorted("in \"Twice 4\""), shelf.sorted("rated"));                   // 2 + 4 + ... + 32 readings
	EXPECT_EQ(shelf.lib.add_smart_playlist("Twice 5", twice + " or " + twice, &error), 0);
	EXPECT_NE(error.what.find("64 in all"), std::string::npos) << error.what;
	// A playlist its rule names that goes away leaves a rule that says so; the lists still come.
	shelf.lib.remove_playlist(a);
	bool said = false;
	for (const PlaylistRow& p : shelf.lib.playlists())
		if (p.name == "B") said = p.rule_problem.find("no playlist called") != std::string::npos;
	EXPECT_TRUE(said);
	EXPECT_TRUE(shelf.lib.playlist_entries(b).empty());
	// Read without the library at hand, "in" means a playlist made by hand of that name.
	TrackQuery query;
	ASSERT_TRUE(parse_query("in \"by hand\"", shelf.now, query));
	EXPECT_EQ(shelf.lib.tracks_where(query).size(), 2u);
}

// --- At random -----------------------------------------------------------------------------------

namespace {

// A library of so many albums of so many tracks each, by number.
struct Many {
	int64_t clock = noon(2026, 6, 15);
	Library lib{":memory:"};
	Many(int albums, int tracks_each) {
		lib.set_clock([this] { return clock; });
		const int64_t root = lib.add_root(test_system::from_top("/no-such-music"));
		lib.begin();
		for (int a = 1; a <= albums; ++a)
			for (int i = 1; i <= tracks_each; ++i) {
				FileRecord f;
				f.size = f.mtime = i;
				f.tracks.push_back(record({"T" + std::to_string(i), "Album " + std::to_string(a), {"Artist " + std::to_string(a % 97)}, {}, {}, "", "FLAC", 44100, 16, 2, 0, true, 240, i}));
				lib.store(root, std::to_string(a) + "/" + std::to_string(i) + ".flac", f);
			}
		lib.finish_changes(-1);
		lib.commit();
	}
	std::vector<int64_t> find(const std::string& rule) {
		std::vector<TrackRow> rows;
		QueryError error;
		EXPECT_TRUE(lib.find_by_rule(rule, rows, &error)) << error.what;
		std::vector<int64_t> ids;
		for (const TrackRow& t : rows) ids.push_back(t.id);
		return ids;
	}
};

// How many are followed by the same one in both orders, each taken as a circle: one of a shuffle's
// on average, however many there are; all of them where one is the other begun elsewhere.
int same_neighbours(const std::vector<int64_t>& a, const std::vector<int64_t>& b) {
	std::map<int64_t, int64_t> next;
	for (size_t i = 0; i < a.size(); ++i) next[a[i]] = a[(i + 1) % a.size()];
	int same = 0;
	for (size_t i = 0; i < b.size(); ++i) same += next[b[i]] == b[(i + 1) % b.size()];
	return same;
}

}  // namespace

TEST(Rules, AtRandomIsAnotherOrderEachTimeAndNotAnotherBeginning) {
	Many many(1000, 1);
	std::vector<int64_t> before = many.find("order by random");
	ASSERT_EQ(before.size(), 1000u);
	for (int day = 1; day <= 7; ++day) {
		many.clock = noon(2026, 6, 15 + day);
		const std::vector<int64_t> now = many.find("order by random");
		EXPECT_LT(same_neighbours(before, now), 20) << "day " << day;
		before = now;
	}
	// The albums, by the number each "Again" draws.
	before.clear();
	for (const uint32_t seed : {17u, 18u, 400123u, 999999u, 1000000u}) {
		std::vector<int64_t> now;
		for (const AlbumRow& a : many.lib.albums({.order = AlbumQuery::Order::Random, .seed = seed})) now.push_back(a.id);
		ASSERT_EQ(now.size(), 1000u);
		if (!before.empty()) EXPECT_LT(same_neighbours(before, now), 20) << "seed " << seed;
		before = now;
	}
}

// The first example of docs/rules.md, as a playlist that keeps itself: the songs of each day were
// those beside the day before's on the same albums, for as many days as an album has tracks.
TEST(Rules, TwoHoursAtRandomAreOtherAlbumsEveryDay) {
	Many many(400, 12);
	const int64_t list = many.lib.add_smart_playlist("Two hours", "unplayed and lossless order by random limit 2 hours");
	ASSERT_GT(list, 0);
	Names before;
	for (int day = 0; day <= 7; ++day) {
		many.clock = noon(2026, 6, 15 + day);
		Names albums;
		for (const PlaylistEntry& e : many.lib.playlist_entries(list)) albums.push_back(e.track.album);
		ASSERT_EQ(albums.size(), 30u);
		int place = 0;
		for (size_t i = 0; i < before.size(); ++i) place += albums[i] == before[i];
		EXPECT_LT(place, 4) << "of 30 songs, from the album that stood there the day before; day " << day;
		before = albums;
	}
}

// "The same all day": the listener's day, as every other day of a rule.
TEST(Rules, TheDayOfAnOrderAtRandomIsTheListeners) {
	for (const char* zone : {"AHD-12", "BHD8", "UTC0"}) {
		SCOPED_TRACE(zone);
		test_system::set_time_zone(zone);
		Many many(100, 1);
		const auto at = [&](double hours) {
			many.clock = noon(2026, 6, 15) + (int64_t)((hours - 12) * 3600);
			return many.find("order by random");
		};
		const std::vector<int64_t> morning = at(0.1);
		for (const double hours : {4.1, 7.9, 8.1, 11.9, 12.1, 15.9, 16.1, 23.9}) EXPECT_EQ(at(hours), morning) << hours;
		EXPECT_NE(at(24.1), morning);
		EXPECT_NE(at(-0.1), morning);
	}
}
