// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The words of a song, with the times at which they are sung where somebody wrote those down.
//
// Where they come from, for a file that is one track:
// - a file beside it with the same name and the ending .lrc (the usual home of words with
//   times), or .txt;
// - the file's own tags: the lyrics fields of every kind of tag (see tags.h), which hold plain
//   text or text with times in it, and ID3's frame for words with times.
// Of these, the first that has times is taken; if none has, the first that has words. A file
// of many tracks (a disc image, an album with a cue sheet) has none: neither its tags nor a
// file beside it are the words of one of its tracks.
//
// Text with times is what .lrc files hold:
//   [00:12.30]A line that is sung twelve seconds in
//   [00:17.00][01:42.50]A line that comes twice
//   [00:21.00]<00:21.00>Word <00:21.40>by <00:21.90>word      (the times of words are left out)
//   [offset:+250]                                             (everything a quarter second sooner)
// A line without a time behind one with a time belongs to it (a translation under the line).
// Lines that name artist, title and the like ([ar:...], [ti:...]) are left out.
//
// Nothing here looks anything up on a network.
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/source.h"

namespace arietta {

struct LyricLine {
	double at = -1;                    // seconds into the track at which it is sung; below 0: nobody says
	std::string text;                  // may be empty where a time marks that nothing is sung, and may have a line break in it
};

struct Lyrics {
	std::vector<LyricLine> lines;      // in the order they are sung
	bool timed = false;                // some line has a time
	std::string from;                  // where they are from, for the listener: "the file's tags", or the name of the file beside it
	bool empty() const { return lines.empty(); }
	// The words alone, a line each.
	std::string plain() const;
	// The line being sung `seconds` into the track: the last whose time has come; -1 before the first, and without times.
	int line_at(double seconds) const;
};

// Reads words from text (UTF-8), with or without times. `from` stays empty.
Lyrics parse_lyrics(std::string_view text);

// Words with times as text again, as .lrc files have them (times to the millisecond).
std::string timed_text(const std::vector<LyricLine>& lines);

// The words of a track, read in this process. Nothing that goes wrong is an error: there are
// no words then.
Lyrics lyrics_of(const TrackRef& ref);

// The same, read by a helper process (see probe.h), since tags are read on the way and files
// come from anywhere. `helper`: the arietta-probe program; empty: the usual one. Where no
// helper can be started, in this process. `cancelled` is asked while the helper is waited for
// (five seconds at most): a yes ends the wait, without words.
Lyrics find_lyrics(const TrackRef& ref, const std::string& helper = {}, const std::function<bool()>& cancelled = {});

}  // namespace arietta
