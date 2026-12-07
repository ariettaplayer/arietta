// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Cue sheets: the text file that says where the tracks are in an album kept as one audio file
// (or names the files of an album, one per track). The same text can also be kept inside the
// audio file, as a tag; a sheet beside the file counts before one inside it, since that is the
// one somebody can have corrected.
//
// A track runs from its own start ("INDEX 01") to the start of the next track in the same file;
// the last one to the end of the file. So the pause before a track ("INDEX 00") belongs to the
// track before it, and an album played in order is seamless: the same rule as for disc images.
#include <string>
#include <vector>

#include "engine/source.h"

namespace arietta {

struct CueTrack {
	int number = 0;                    // as written in the sheet
	std::string title, performer, isrc;
	std::string file;                  // the audio file, as a full path
	double from = 0, to = 0;           // seconds in that file; to = 0: to its end
	bool preemphasis = false;          // "FLAGS PRE": mastered with a treble boost to be undone (deemphasis.h)
};

struct CueSheet {
	std::string title, performer, date, genre;      // of the album
	std::vector<CueTrack> tracks;
};

// Reads a cue sheet. False if the file cannot be read or holds no tracks.
bool read_cue(const std::string& cue_path, CueSheet& sheet, std::string* error = nullptr);

// A cue sheet given as text. `folder`: where the files it names are. With `only_file`, every
// track is in that file whatever the sheet says (a sheet kept inside the audio file it describes
// names a file that existed when it was made). False if it holds no tracks.
bool parse_cue(std::string text, const std::string& folder, CueSheet& sheet, const std::string& only_file = "");

// Whether a file of this name may carry a cue sheet inside (FLAC, WavPack, Monkey's Audio, TAK,
// True Audio: the kinds albums are kept in as one file).
bool may_hold_cue(const std::string& audio_path);
// The cue sheet inside an audio file (its "CUESHEET" tag), with every track in that file.
// False if it carries none.
bool read_embedded_cue(const std::string& audio_path, CueSheet& sheet);
// What to play for an album in one file that carries its own sheet: empty if it carries none
// or the sheet names fewer than two tracks.
std::vector<TrackRef> embedded_cue_tracks(const std::string& audio_path);

// The cue sheet that describes an audio file, if one lies beside it: "album.cue" or "album.flac.cue"
// for "album.flac", or the only sheet in the folder that names the file. Empty if there is none.
std::string cue_beside(const std::string& audio_path);

// What to play for a cue sheet: one entry per track, with the part of the file it is.
std::vector<TrackRef> cue_tracks(const std::string& cue_path);

}  // namespace arietta
