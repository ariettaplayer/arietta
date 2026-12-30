// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reading one file for the library: what kind of audio it is and what it says about its music.
//
// Files come from anywhere and the code that reads them is large (TagLib, FFmpeg, the disc image
// reader), so the scanner does not do this itself: it runs helper processes (arietta-probe) that do,
// and takes their answers as bytes (pack, unpack). A file that brings its reader down then costs
// a helper, not the player.
#include <string>
#include <string_view>

#include "engine/loudness.h"
#include "library/convert.h"
#include "library/library.h"
#include "library/lyrics.h"
#include "library/tag_writer.h"

namespace arietta {

// Whether the library takes a file in, going by the ending of its name.
bool is_audio_file(std::string_view name);
// A film or a recording with pictures (Matroska, MP4, a Blu-ray's M2TS): its sound is played when
// such a file is handed over by name. Only Blu-ray album clips are found by scans.
bool is_video_file(std::string_view name);
// Whether a file may be an album's picture, going by the ending of its name.
bool is_image_file(std::string_view name);
// A cue sheet: it says which tracks an audio file beside it holds.
bool is_cue_file(std::string_view name);
// Whether a file of this name is one the scan looks at: music, pictures, sheets, playlists, and the
// clips and lists of a Blu-ray disc.
bool watched_name(std::string_view name);

// Reads a file. Does not throw: what went wrong is in the record's `problem`. Size and time of
// the file are not filled in; the scanner knows them.
FileRecord probe_file(const std::string& path);

// A record as bytes and back. unpack() returns false for bytes that are not a record.
std::string pack(const FileRecord& record);
bool unpack(std::string_view bytes, FileRecord& record);

// The helper is also asked to measure the loudness of a track, which means decoding all of it:
// whatever a file can do to its reader, it can do to its decoder. Such a question begins with a
// byte no file's name begins with.
std::string loudness_question(const TrackRef& ref);
std::string pack(const LoudnessResult& result);
bool unpack(std::string_view bytes, LoudnessResult& result);
// And for the words of a song (lyrics.h): tags are read on the way.
std::string lyrics_question(const std::string& path);
std::string pack(const Lyrics& lyrics);
bool unpack(std::string_view bytes, Lyrics& lyrics);
// And to write names into a copy of a file and check the copy (tag_writer.h: prepare_names):
// writing tags and decoding the whole file twice is the most a file can ask of its readers.
std::string names_question(const std::string& path, const std::vector<NameChange>& changes, const std::string& copy = {});
std::string pack(const NamesWrite& prepared);
bool unpack(std::string_view bytes, NamesWrite& prepared);
// And to convert a track into a file of another kind (convert.h): decoding all of it again.
std::string convert_question(const ConvertTrack& job, const ConvertOptions& options);
// The same with the listener's choice of dither (set_noise_shaping), which the helper has to be told: not part of
// the question above, whose sum the folders' records keep.
std::string convert_question_now(const ConvertTrack& job, const ConvertOptions& options);
std::string pack(const ConvertResult& result);
bool unpack(std::string_view bytes, ConvertResult& result);
// And for the picture inside an audio file (cover.h), as chosen there; no data: none.
std::string picture_question(const std::string& path);
std::string pack(const Picture& picture);
bool unpack(std::string_view bytes, Picture& picture);
// What the helper answers to a question, whichever kind it is (probe_main.cpp is a loop around this).
std::string answer_question(const std::string& question);

}  // namespace arietta
