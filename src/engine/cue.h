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
#include <cstddef>
#include <cstdint>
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
// What an audio file says of its own parts, as a sheet with every track in that file: the cue
// sheet in its tags ("CUESHEET"), else FLAC's cue sheet block, else its chapters. False if it
// says nothing of the kind.
bool read_embedded_cue(const std::string& audio_path, CueSheet& sheet);
// What to play for a file that names its own parts so: empty if it names none, or fewer than two.
std::vector<TrackRef> embedded_cue_tracks(const std::string& audio_path);
// Whether a file of this name may name its own parts in any of those ways.
bool may_hold_parts(const std::string& audio_path);

// FLAC's cue sheet block (METADATA_BLOCK_CUESHEET), which rippers write into an image of a whole
// disc: where each track begins (at its index 1, so the pause before a track stays with the one
// before, as in a sheet), its ISRC and pre-emphasis; no names. Data tracks are left out. False
// if the file has none, or one of fewer than two audio tracks. `rate`: the file's sample rate.
bool read_flac_cue_block(const std::string& path, CueSheet& sheet);
bool parse_flac_cue_block(const uint8_t* block, size_t size, uint32_t rate, const std::string& path, CueSheet& sheet);

// The chapters a file names of itself (an audiobook in MP4 or Matroska, a mix, a podcast with
// ID3 chapters, Ogg's CHAPTERxx comments) as tracks: each to where the next begins, the first
// from the file's beginning (nothing of the file is left out), titles and artists where a
// chapter has them. Only for a file of `kChaptersFrom` seconds or more and with two chapters at
// least: chapters in shorter files mark places in a piece more than pieces.
constexpr double kChaptersFrom = 600;
bool may_hold_chapters(const std::string& audio_path);   // by the ending of its name
bool read_chapters(const std::string& path, CueSheet& sheet);

// The cue sheet that describes an audio file, if one lies beside it: "album.cue" or "album.flac.cue"
// for "album.flac", or the only sheet in the folder that names the file. Empty if there is none.
std::string cue_beside(const std::string& audio_path);

// What to play for a cue sheet: one entry per track, with the part of the file it is.
std::vector<TrackRef> cue_tracks(const std::string& cue_path);

}  // namespace arietta
