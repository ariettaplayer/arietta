// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Music written in another kind of file: an album as Opus for a phone, a playlist as MP3 for a car,
// DSD as FLAC for a player that has no DSD. Through the same stages that play it (DSD made into PCM,
// mixing down, resampling, dither: processor.h), into FFmpeg's encoders (encoder.h), with the names
// and the picture the library has for the track.
//
// convert_track() makes one file and is what a helper process is asked (probe.h: convert_question),
// since it decodes all of a file; convert_tracks() is the job: where each file goes, a helper for
// each, a playlist beside them, what was done.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/encoder.h"
#include "engine/source.h"
#include "library/tag_writer.h"

namespace arietta {

struct ConvertOptions {
	EncodeAs as = EncodeAs::Flac;
	unsigned kbps = 0;                 // lossy: 0 for the kind's usual (EncodeKind::usual_kbps)
	// Not above this rate, where possible by halving (96 kHz to 48, 88.2 to 44.1); 0: as the music
	// has it for a lossless kind, 48 kHz at most for a lossy one. Rates the encoder does not take are
	// avoided either way (Opus: 48 kHz).
	uint32_t highest_rate = 0;
	unsigned bits = 0;                 // lossless: 16 or 24; 0: as many as the music has (up to what the kind keeps)
	bool stereo = false;               // more channels mixed down to two, also for a lossless kind
};

// What becomes of music of this format: the PCM the encoder is given. DSD is made into PCM at a
// 32nd of its rate (88.2 kHz from DSD64), 176.4 kHz at most.
AudioFormat converted_format(const AudioFormat& music, const ConvertOptions& options);
// "FLAC 24/88.2", "Opus 160k", "MP3 VBR": a converted file in words.
std::string converted_label(const AudioFormat& made, const ConvertOptions& options);
// Where a file Arietta writes says that Arietta wrote it, and what it says ("Arietta 0.1.0"):
// ENCODER in Vorbis comments (FLAC, Opus), the encoding tool elsewhere (ID3's TSSE, MP4's ©too,
// WAV's ISFT), as TagLib names them. Media players show it as the program that wrote the file.
std::string signature_key(EncodeAs as);
std::string signature();

struct ConvertTrack {
	TrackRef ref;
	std::string out;                   // the file to make (one that is there is replaced)
	// Not empty: a name (working_copy_name) the new file is made under, where nothing may be, and left under for
	// the caller to put in its place, or not. `out` is not touched then.
	std::string work;
	// The listener's corrections, over what the file's own tags say; the library's reading of the
	// rest with a "?" in front of the field ("?title"), for where the file says nothing (a part of a
	// file, a disc image, names guessed from folders). Also the measured loudness ("track_gain" ...),
	// left out where a mix changes the level.
	std::vector<NameChange> names;
	std::string picture;               // the album's picture: an image file, or an audio file with it inside
	bool picture_inside = false;
	// The tracks of its disc that run on into it, in order (each the one before the next), and the one
	// it runs on into: where a rate is changed, DSD becomes PCM or pre-emphasis is undone, what is made
	// of the end of one and the beginning of the next goes on over the join, as it does when they are
	// played one after the other. Without them a filter takes it that silence is there. (All that come
	// before, since the samples of the new rate go on from track to track: where they lie in this one
	// follows from the lengths of those.)
	std::vector<TrackRef> before;
	TrackRef after;                    // no path: none
};

struct ConvertResult {
	bool ok = false;
	std::string problem;
	std::string made;                  // converted_label() of what was written
	double seconds = 0;
	std::string sum;                   // the new file's SHA-256, in figures
	std::vector<std::string> notes;    // what the stages had to say (samples clipped ...)
};

// Decodes the track, writes the file beside where it goes and puts it there once it is whole and
// carries its names, so that a file is never half there. Does not throw.
ConvertResult convert_track(const ConvertTrack& job, const ConvertOptions& options, const std::function<bool()>& cancelled = {});

// A name for a file or folder that every file system takes (FAT and NTFS of a phone's card or a
// stick in a car too): no / \ : * ? " < > | or control characters, no dot or space at the end, not
// a name Windows keeps for itself, at most `bytes` bytes of UTF-8. Never empty.
std::string safe_file_name(const std::string& name, size_t bytes = 120);

// What a job would do in its folder.
struct ConvertPlan {
	size_t tracks = 0;                 // files the job is about (a track twice is one file)
	size_t fresh = 0;                  // not there: made
	size_t outdated = 0;               // made here before from music or names or choices since changed: made anew
	size_t current = 0;                // made here before as they would be made now: left
	size_t foreign = 0;                // there, not made here (or changed since): left, unless `replace`
	size_t library = 0;                // there, and a file of the library's own music: left, always
	size_t removed = 0;                // made here before for these owners alone and no longer part of it (in step)
	std::string refused;               // why nothing would be done at all (the folder's record is not one of ours)
};

// The job: tracks of the library into a folder of their own, "Album artist/Album/01 Title.opus".
//
// What the converter made in a folder is written down in it (`.arietta-converted`: the file with its
// length and a sum of its bytes, the music it was made from with its size and time, the choices it was made
// with, and what it was made for). So a later job into the same folder makes anew what is out of date (the
// music file changed, other choices) and leaves the rest; and a job "in step" removes what it made before for
// the same thing (a playlist, an album) and that no longer belongs to it.
//
// A file the converter did not make is never removed, nor made anew unless `replace`:
// - before a file goes or another takes its place, its bytes are what the record says, to the last. The plan goes by
//   the length alone, which costs no reading, so a job may leave more than was planned;
// - a file an Arietta before 1.0.0 made is known by its length only: it is never removed, and one that gives way to
//   a new version stays beside it with a number;
// - one that has come to a new file's name since the plan was made stays, whatever was asked;
// - nothing is done in a folder that leads out of the one chosen by a link, or under a record it cannot read;
// - what is there of a track goes only once the file that takes its place is there, also where tracks trade names;
// - one job at a time has the folder, and one that was broken off is put right by the next (convert_folder.h).
struct ConvertJob {
	std::vector<int64_t> tracks;       // the library's tracks, in order
	// What each track is there for ("playlist:12", "album:5"), one for each track; empty: nothing.
	std::vector<std::string> owners;
	std::string folder;
	ConvertOptions options;
	bool in_step = false;              // files made here before for these owners, no longer theirs, removed
	bool replace = false;              // a file that is there already is made again; otherwise left
	std::string playlist;              // non-empty: an M3U playlist of that name beside the folders,
	                                   // the tracks in order (paths relative to it)
	std::string helper;                // the helper program; empty: default_probe_path()
	unsigned workers = 0;              // helpers at once; 0: by the number of processors
	std::function<bool()> cancelled;
};

struct ConvertProgress {
	size_t done = 0, total = 0;
	std::string current;               // the title of the last track done
};

struct ConvertReport {
	size_t made = 0, kept = 0;         // files written; files there already and left
	size_t library = 0;                // of those kept, files of the library's own music
	size_t removed = 0;                // made here before and no longer part of it (in step)
	std::vector<std::pair<std::string, std::string>> problems;   // track, what went wrong
	std::vector<std::string> notes;    // track: what a stage said
	std::string playlist_file;
	double music_seconds = 0;
	bool cancelled = false;
};

class Library;
ConvertPlan convert_plan(Library& library, const ConvertJob& job);
ConvertReport convert_tracks(Library& library, const ConvertJob& job, const std::function<void(const ConvertProgress&)>& progress = {});

// The rate a file is written at: the music's if it is among those `allowed` (encode_rates(); empty:
// any) and not above the ceiling, else half of it, a quarter ... (88.2 kHz becomes 44.1, not 48),
// else the highest allowed under the ceiling.
uint32_t rate_for(uint32_t rate, uint32_t ceiling, const std::vector<uint32_t>& allowed);

}  // namespace arietta
