// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Rules: a few words that say which tracks of the library are meant, in what order, and how
// many. A playlist that keeps itself is a name and a rule (see Library::add_playlist with a
// rule), and the same words work on the command line.
//
//   rating >= 4 and not played in 30 days
//   (genre is jazz or genre is blues) and year < 1970 order by year, album
//   added in 2 weeks order by added down
//   unplayed and lossless order by random limit 2 hours
//   composer has bach and (dsd or rate >= 88.2)
//
// Conditions are joined with "and", "or" and "not", and grouped with brackets as deep as one
// likes; "and" binds tighter than "or". A condition is one of:
//
// - a word: lossless, lossy, dsd, pcm, rated, unrated, played, unplayed, mono, stereo,
//   multichannel, compilation, guessed (its names come from the file's name, not from tags);
// - a text and what it should be: title, artist, albumartist, album, composer, conductor,
//   lyricist, performer, genre, label, work, comment, format, path; then "is" (or "="),
//   "is not" ("!="), "has" ("contains"), "starts" ("starts with"), "ends" ("ends with"); then
//   the text, in quotes if it is more than a word. Capitals and accents make no difference.
//   For people and genres "is" means one of them is exactly that: a track by two artists is
//   by each of them;
// - a number and how it compares: year, rating (0 to 5, halves allowed), plays, skips, track,
//   disc, length (seconds, or 4:30), rate (in kHz: 44.1, 96; DSD has its own rate, 2822.4 and
//   up), bits, channels, bitrate (kbit/s); then = != < <= > >= (or "is", "is not"); then the
//   number. A track whose year is not known is of no year: it is neither before nor after one;
// - a time: added, played; then "in 30 days" (or weeks, months, years: within that time before
//   now; "in the last 30 days" reads the same), "before 2025-06-01" or "after 2025" (a year, a
//   month or a day). "not played in 90 days" includes what was never played;
// - a field of the files' own that the library knows by no other name (MOOD, GROUPING, a field
//   of one's own): "tag mood" (the track has it), "tag mood is calm", "tag grouping has live",
//   with the words of a text above; the field's name in any capitals;
// - a playlist: "in Favourites", "in playlist "Road trip"", and with "not" what is not in it.
//   A playlist that keeps itself counts with what its own rule finds (with its order and limit),
//   where the rule is read by the library (RuleContext); one cannot ask, by way of others or
//   directly, for what is in itself.
//
// "order by" (or "sorted by") names what to sort by, several things with commas between, each
// with "down" for the highest or latest first: title, artist, album, year, added, played, plays,
// skips, rating, length, rate, bits, format, path, random. Without it the order is the library's:
// artist, year, album, track. "random" is another order every day (the listener's), not at every look.
// "limit 50" keeps the first fifty; "limit 90 minutes" (or hours) as many as fit into that time.
//
// What comes of a rule is SQL over the library's tables, with the values kept apart from it
// (nothing a listener types becomes part of a statement).
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace arietta {

// The place of the row `id` in the order at random that `seed` stands for: every bit of both mixed into
// every bit of it, so that another seed is another order. (Adding the seed to the id and
// multiplying, as it was, gave one circular order for ever, begun at another place.) The library's
// connections know it as an SQL function of that name.
int64_t at_random(int64_t id, int64_t seed);

struct TrackQuery {
	// Conditions over t (tracks), f (files), r (roots) and a (albums, which a track may lack),
	// with "?" where a value goes; empty: every track.
	std::string where;
	// What to sort by; empty: the library's own order.
	std::string order;
	std::vector<std::variant<int64_t, double, std::string>> values;   // for the "?" of `where`, in turn (`order` has none)
	int limit_tracks = 0;              // 0: no such limit
	double limit_seconds = 0;          // 0: no such limit
	// The rule asks about channels: then both forms of a disc that has a stereo and a
	// multichannel one count, each as what it is. Otherwise a track is its first form only.
	bool any_form = false;
};

struct QueryError {
	size_t at = 0;                     // where in the text, in bytes
	std::string what;
};

// What a rule may ask of the library while it is read: a playlist by its folded name (text.h):
// 0 if there is none, 1 if it is an ordinary one, 2 if it keeps itself by the rule it puts in
// `rule`. Without it, "in NAME" means an ordinary playlist of that name, or nothing.
struct RuleContext {
	std::function<int(const std::string& folded_name, std::string& rule)> playlist;
	std::string self;                  // the folded name of the playlist whose rule this is, if it is one
};

// Reads a rule. `now`: the time "in 30 days" counts back from, in seconds since 1970. An empty
// text is the rule for everything. False, with the place and a sentence in `error`, if the
// text is not a rule.
bool parse_query(std::string_view text, int64_t now, TrackQuery& out, QueryError* error = nullptr, const RuleContext* context = nullptr);

// A text as the rule language takes it: in quotes, with quotes and backslashes inside escaped.
std::string rule_text(std::string_view text);

// What the library's pages are narrowed to, from the choices above their lists. Each is a rule
// (browse_rule), so that what a page shows can be kept as a playlist that keeps itself.
struct Browse {
	// "" (everything), "dsd", "hires" (PCM without loss above 16 bits or 48 kHz), "cd" (PCM without
	// loss at 16 bits and 44.1 or 48 kHz at most), "lossless", "lossy", or "format:NAME" (FLAC, DSF).
	std::string kind;
	std::string channels;              // "", "stereo", "multichannel"
	std::string genre;                 // "" or a genre's name
	int decade = 0;                    // 0, or the first year of a decade (1970)
	std::string words;                 // each of them in a title, an artist, an album or a composer
};
// The conditions of the choices joined with "and"; empty where nothing is chosen. A choice of
// kind that is none of the above is left out rather than guessed at.
std::string browse_rule(const Browse& b);

}  // namespace arietta
