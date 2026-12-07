// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What an audio CD's table of contents says, and what follows from it, without a drive:
// where each track begins and ends, the disc's name in the catalogue of the world's records
// (MusicBrainz), and how a track of a disc in a drive is named in a TrackRef.
//
// A disc is counted in sectors of 1/75 s (588 stereo frames of 16 bits, 2352 bytes). Places
// are logical sector numbers (LSN): 0 is where track 1 usually begins, two seconds into the
// disc (the catalogue counts from the disc's beginning: LSN + 150).
#include <cstdint>
#include <string>
#include <vector>

namespace arietta {

constexpr int kCdSectorFrames = 588;
constexpr int kCdSectorBytes = 2352;
constexpr int kCdRate = 44100;
constexpr int kCdLeadIn = 150;        // sectors before LSN 0 (two seconds)
constexpr int kCdSessionGap = 11400;  // between the audio of an enhanced CD and its data session

struct CdTocTrack {
	int number = 0;
	int32_t start = 0;                // its first sector (INDEX 01)
	bool audio = true;
	bool preemphasis = false;         // mastered with a treble boost that the player is to undo
};

struct CdToc {
	std::vector<CdTocTrack> tracks;   // as the disc lists them, data tracks included
	int32_t leadout = 0;              // the sector after the last track of the last session
};

// A track to play: sectors [start, end).
struct CdAudioTrack {
	int number = 0;
	int32_t start = 0, end = 0;
	bool preemphasis = false;
	double seconds() const { return (double)(end - start) / 75.0; }
};

// The audio tracks, each to where the next begins (the pause before a track belongs to the one
// before it, as on SACDs and in cue sheets). The last audio track of an enhanced CD ends where
// its session does: 11400 sectors before the data track that follows.
std::vector<CdAudioTrack> cd_audio_tracks(const CdToc& toc);

// The catalogue's name for the disc (28 letters, from the places of its tracks; libdiscid's
// algorithm) and the table it can be looked up by when that name is unknown to it ("1 12
// 198400 150 17032 ..."). A data session after the audio is left out, as the catalogue does.
std::string musicbrainz_disc_id(const CdToc& toc);
std::string musicbrainz_toc(const CdToc& toc);

// A track of a disc in a drive is TrackRef{cd_path(device, disc), index among the audio tracks}.
// The disc's name is part of it so that a queue kept from before does not play another disc that
// is in the drive now. A device that is a cue sheet of an image (tests) is read as a disc too.
std::string cd_path(const std::string& device, const std::string& disc_id);
bool is_cd_path(const std::string& path);
bool parse_cd_path(const std::string& path, std::string& device, std::string& disc_id);

}  // namespace arietta
