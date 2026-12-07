// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What was listened to: the record and what can be asked of it (see library.h).
//
// Every question is one about a stretch of time, and it is answered so that years of listening
// do not make it slow (the test of a large library has the numbers):
// - the rows of the stretch are found, and all that the sums need of them is read, from one
//   index (listens_when): the rows themselves are opened only for music that is not in the
//   library, which has its names nowhere else;
// - what was heard is first added up track by track, and only then are the tracks looked up for
//   their albums, artists and genres: a track heard a hundred times is looked up once;
// - nothing is asked of the clock row by row: a row carries how far the listener's clock was
//   ahead when it was written (`zone`), so its day and hour are sums and divisions.
// Names are the library's of today for a track that is there (its row says how it is called
// now, whatever it was called when it was heard), and the row's own note for one that is not.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>

#include "library/library.h"
#include "library/text.h"

namespace arietta {

namespace {

// The rows of a stretch of time: ?1 is its beginning, ?2 its end (0: none). Every question
// names the index by time ("INDEXED BY listens_when"): left to itself, the database goes
// through all rows in the order of their tracks wherever tracks are added up, which made a
// question about thirty days take as long as one about ten years (0.4 s there).
#define ARIETTA_WHEN " at >= ?1 AND (?2 = 0 OR at < ?2) "
// What was heard of each track of the library in that time.
#define ARIETTA_PER_TRACK "per AS (SELECT track, sum(seconds) AS s, sum(counted) AS c FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NOT NULL GROUP BY track)"

// The day a count of days since 1970 stands for, as "2026-11-29", or its month as "2026-11".
std::string day_label(int64_t day, bool month_only) {
	const std::chrono::year_month_day date{std::chrono::sys_days{std::chrono::days{day}}};
	char text[32];
	if (month_only) std::snprintf(text, sizeof text, "%04d-%02u", (int)date.year(), (unsigned)date.month());
	else std::snprintf(text, sizeof text, "%04d-%02u-%02u", (int)date.year(), (unsigned)date.month(), (unsigned)date.day());
	return text;
}

// Whole days, also before 1970 (where plain division would round the wrong way).
int64_t day_of(int64_t seconds) { return seconds >= 0 ? seconds / 86400 : -((86399 - seconds) / 86400); }

}  // namespace

int64_t Library::zone_at(int64_t when) {
	// The database knows the listener's clock as the system does, summer time included.
	Statement ahead = db_.prepare("SELECT CAST(strftime('%s', ?1, 'unixepoch', 'localtime') AS INTEGER) - ?1");
	ahead.bind(1, when);
	return ahead.step() ? ahead.integer(0) : 0;
}

bool Library::add_listen(const Listen& said) {
	if (!said.counted && said.seconds < kShortestListen) return false;
	Listen l = said;
	std::string album_artist;
	if (l.track != 0) {
		Statement is = db_.prepare("SELECT title, COALESCE(artist, ''), COALESCE(album_title, ''), COALESCE(album_artist, ''), seconds, COALESCE(format, ''), bits = 1, lossless FROM tracks WHERE id = ?");
		is.bind(1, l.track);
		if (is.step()) {
			l.title = is.text(0);
			l.artist = is.text(1);
			l.album = is.text(2);
			album_artist = is.text(3);
			l.length = is.real(4);
			l.format = is.text(5);
			l.dsd = is.integer(6) != 0;
			l.lossless = is.integer(7) != 0;
		} else {
			l.track = 0;               // not the library's (any more): kept as what it was said to be
		}
	}
	const int64_t at = l.at != 0 ? l.at : now();
	Statement add = db_.prepare("INSERT INTO listens (at, track, seconds, counted, title, artist, album, album_artist, length, format, dsd, lossless, zone) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
	add.bind(1, at).bind_or_null(2, l.track).bind(3, std::max(0.0, l.seconds)).bind(4, l.counted ? 1 : 0);
	add.bind_or_null(5, l.title).bind_or_null(6, l.artist).bind_or_null(7, l.album).bind_or_null(8, album_artist);
	add.bind(9, l.length).bind_or_null(10, l.format).bind(11, l.dsd ? 1 : 0).bind(12, l.lossless ? 1 : 0).bind(13, zone_at(at)).run();
	return true;
}

Library::ListeningTotals Library::listening_totals(int64_t from, int64_t to) {
	ListeningTotals t;
	{
		Statement sum = db_.prepare("SELECT COALESCE(sum(seconds), 0), count(*), COALESCE(sum(counted), 0), count(DISTINCT (at + zone) / 86400),"
		                            " COALESCE(sum(CASE WHEN dsd THEN seconds END), 0), COALESCE(sum(CASE WHEN NOT dsd AND lossless THEN seconds END), 0),"
		                            " COALESCE(sum(CASE WHEN NOT dsd AND NOT lossless THEN seconds END), 0), COALESCE(min(at), 0), COALESCE(max(at), 0)"
		                            " FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN);
		sum.bind(1, from).bind(2, to);
		if (sum.step()) {
			t.seconds = sum.real(0);
			t.listens = (int)sum.integer(1);
			t.plays = (int)sum.integer(2);
			t.days = (int)sum.integer(3);
			t.dsd_seconds = sum.real(4);
			t.lossless_seconds = sum.real(5);
			t.lossy_seconds = sum.real(6);
			t.first = sum.integer(7);
			t.last = sum.integer(8);
		}
	}
	if (t.listens == 0) return t;
	{
		// Different tracks and albums: of the library by their rows, of elsewhere by their names.
		Statement known = db_.prepare("SELECT count(*), count(DISTINCT t.album) FROM (SELECT DISTINCT track FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NOT NULL) h JOIN tracks t ON t.id = h.track");
		known.bind(1, from).bind(2, to);
		if (known.step()) {
			t.tracks = (int)known.integer(0);
			t.albums = (int)known.integer(1);
		}
		Statement other = db_.prepare("SELECT count(DISTINCT CASE WHEN COALESCE(title, '') <> '' THEN fold(title) || char(31) || fold(COALESCE(artist, '')) END),"
		                              " count(DISTINCT CASE WHEN COALESCE(album, '') <> '' THEN fold(album) || char(31) || fold(COALESCE(album_artist, '')) END)"
		                              " FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NULL");
		other.bind(1, from).bind(2, to);
		if (other.step()) {
			t.tracks += (int)other.integer(0);
			t.albums += (int)other.integer(1);
		}
	}
	// Artists are people by their names without capitals and accents, whether the library still
	// has the track or the row only says who it was by.
	Statement artists = db_.prepare("SELECT count(*) FROM (SELECT p.key FROM (SELECT DISTINCT track FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NOT NULL) h"
	                                " JOIN credits x ON x.track = h.track AND x.role = ?3 JOIN people p ON p.id = x.person"
	                                " UNION SELECT fold(artist) FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NULL AND COALESCE(artist, '') <> '')");
	artists.bind(1, from).bind(2, to).bind(3, (int)Role::Artist);
	if (artists.step()) t.artists = (int)artists.integer(0);
	return t;
}

std::vector<Library::Listened> Library::most_listened(Most what, int64_t from, int64_t to, int limit) {
	const char* sql = nullptr;
	if (what == Most::Artists) {
		sql = "WITH " ARIETTA_PER_TRACK ", heard AS ("
		      "SELECT p.key AS k, p.name AS name, p.id AS id, per.s AS s, per.c AS c FROM per JOIN credits x ON x.track = per.track AND x.role = ?4 JOIN people p ON p.id = x.person"
		      " UNION ALL SELECT fold(artist), artist, 0, seconds, counted FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "AND track IS NULL AND COALESCE(artist, '') <> '')"
		      " SELECT name, '', max(id), sum(c), sum(s) FROM heard GROUP BY k ORDER BY sum(s) DESC, name LIMIT ?3";
	} else if (what == Most::Albums) {
		sql = "WITH " ARIETTA_PER_TRACK ", heard AS ("
		      "SELECT 'a' || a.id AS k, a.title AS name, COALESCE(a.artist, '') AS by, a.id AS id, per.s AS s, per.c AS c FROM per JOIN tracks t ON t.id = per.track JOIN albums a ON a.id = t.album"
		      " UNION ALL SELECT 'n' || fold(album) || char(31) || fold(COALESCE(album_artist, '')), album, COALESCE(album_artist, artist, ''), 0, seconds, counted FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN
		      "AND track IS NULL AND COALESCE(album, '') <> '')"
		      " SELECT name, by, max(id), sum(c), sum(s) FROM heard GROUP BY k ORDER BY sum(s) DESC, name LIMIT ?3";
	} else if (what == Most::Tracks) {
		sql = "WITH " ARIETTA_PER_TRACK ", heard AS ("
		      "SELECT 't' || t.id AS k, t.title AS name, COALESCE(t.artist, '') AS by, t.id AS id, per.s AS s, per.c AS c FROM per JOIN tracks t ON t.id = per.track"
		      " UNION ALL SELECT 'n' || fold(title) || char(31) || fold(COALESCE(artist, '')), title, COALESCE(artist, ''), 0, seconds, counted FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN
		      "AND track IS NULL AND COALESCE(title, '') <> '')"
		      " SELECT name, by, max(id), sum(c), sum(s) FROM heard GROUP BY k ORDER BY sum(c) DESC, sum(s) DESC, name LIMIT ?3";
	} else {
		sql = "WITH " ARIETTA_PER_TRACK " SELECT g.name, '', g.id, sum(per.c), sum(per.s) FROM per JOIN track_genres x ON x.track = per.track JOIN genres g ON g.id = x.genre"
		      " GROUP BY g.id ORDER BY sum(per.s) DESC, g.name LIMIT ?3";
	}
	Statement rows = db_.prepare(sql);
	rows.bind(1, from).bind(2, to).bind(3, std::max(0, limit));
	if (what == Most::Artists) rows.bind(4, (int)Role::Artist);
	std::vector<Listened> out;
	while (rows.step()) {
		Listened one;
		one.name = rows.text(0);
		one.by = rows.text(1);
		one.id = rows.integer(2);
		one.plays = (int)rows.integer(3);
		one.seconds = rows.real(4);
		out.push_back(std::move(one));
	}
	return out;
}

std::vector<Library::Slice> Library::listening_spread(Spread by, int64_t from, int64_t to) {
	std::vector<Slice> out;
	if (by == Spread::Hours || by == Spread::Weekdays) {
		// The hour of the listener's day; or the day of the week, Monday 0 (the first day of 1970 was a Thursday).
		Statement sums = db_.prepare(by == Spread::Hours ? "SELECT (((at + zone) % 86400 + 86400) % 86400) / 3600, sum(seconds) FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "GROUP BY 1"
		                                                 : "SELECT (((at + zone) / 86400 + 3) % 7 + 7) % 7, sum(seconds) FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "GROUP BY 1");
		sums.bind(1, from).bind(2, to);
		const int slices = by == Spread::Hours ? 24 : 7;
		std::vector<double> heard((size_t)slices, 0.0);
		while (sums.step()) {
			const int64_t which = sums.integer(0);
			if (which >= 0 && which < slices) heard[(size_t)which] += sums.real(1);
		}
		for (int i = 0; i < slices; ++i) {
			const int shown = by == Spread::Hours ? i : i + 1;
			out.push_back({by == Spread::Hours ? std::string(shown < 10 ? "0" : "") + std::to_string(shown) : std::to_string(shown), heard[(size_t)i]});
		}
		return out;
	}
	std::map<int64_t, double> heard;                   // by the listener's days, counted from 1970
	{
		Statement sums = db_.prepare("SELECT (at + zone) / 86400, sum(seconds) FROM listens INDEXED BY listens_when WHERE" ARIETTA_WHEN "GROUP BY 1");
		sums.bind(1, from).bind(2, to);
		while (sums.step()) heard[sums.integer(0)] = sums.real(1);
	}
	// Every day (or month) of the time asked about, with or without music. A time without a
	// beginning begins with the first thing heard, one without an end ends now.
	int64_t first_day = 0, last_day = 0;
	if (from != 0) first_day = day_of(from + zone_at(from));
	else if (!heard.empty()) first_day = heard.begin()->first;
	else return out;
	const int64_t end = to != 0 ? to - 1 : now();
	last_day = std::max(first_day, day_of(end + zone_at(end)));
	if (!heard.empty()) last_day = std::max(last_day, heard.rbegin()->first);
	if (last_day - first_day > 36600) return out;      // a hundred years: somebody's clock was wrong
	for (int64_t day = first_day; day <= last_day; ++day) {
		const std::string label = day_label(day, by == Spread::Months);
		const auto it = heard.find(day);
		const double seconds = it == heard.end() ? 0.0 : it->second;
		if (by == Spread::Months && !out.empty() && out.back().label == label) out.back().seconds += seconds;
		else out.push_back({label, seconds});
	}
	return out;
}

std::vector<Library::ListenRow> Library::listens(int limit) {
	Statement rows = db_.prepare("SELECT l.id, l.at, COALESCE(t.id, 0), COALESCE(t.album, 0), l.seconds, l.counted, t.id IS NOT NULL AND t.present, COALESCE(t.title, l.title, ''),"
	                             " COALESCE(t.artist, l.artist, ''), COALESCE(t.album_title, l.album, '') FROM listens l LEFT JOIN tracks t ON t.id = l.track ORDER BY l.at DESC, l.id DESC LIMIT ?");
	rows.bind(1, std::max(0, limit));
	std::vector<ListenRow> out;
	while (rows.step()) {
		ListenRow r;
		r.id = rows.integer(0);
		r.at = rows.integer(1);
		r.track = rows.integer(2);
		r.album_id = rows.integer(3);
		r.seconds = rows.real(4);
		r.counted = rows.integer(5) != 0;
		r.there = rows.integer(6) != 0;
		r.title = rows.text(7);
		r.artist = rows.text(8);
		r.album = rows.text(9);
		out.push_back(std::move(r));
	}
	return out;
}

void Library::forget_listens(int64_t before) {
	if (before == 0) db_.exec("DELETE FROM listens");
	else db_.prepare("DELETE FROM listens WHERE at < ?").bind(1, before).run();
}

int64_t Library::listening_since() {
	Statement first = db_.prepare("SELECT COALESCE(min(at), 0) FROM listens INDEXED BY listens_when");
	return first.step() ? first.integer(0) : 0;
}

std::pair<int, int> Library::played_of_all() {
	Statement count = db_.prepare("SELECT COALESCE(sum(play_count > 0), 0), count(*) FROM tracks WHERE present = 1 AND alternate = 0");
	return count.step() ? std::make_pair((int)count.integer(0), (int)count.integer(1)) : std::make_pair(0, 0);
}

}  // namespace arietta
