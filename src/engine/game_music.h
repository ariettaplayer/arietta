// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The music of game consoles and home computers, made by emulating their sound chips (Game Music
// Emu, optional at build time: ARIETTA_HAVE_GME). A file holds one song (SPC, VGM, GYM) or a
// game's every song (NSF, NSFe, GBS, HES, KSS, AY, SAP, and SP2 from libgme 0.6.6 on: a track
// each, `TrackRef::subtrack`).
//
// Such music mostly loops for ever. How much of a song is played: what the file says (SPC, NSFe,
// VGM without a loop and others name a length), else its first part and the loop twice, else two
// and a half minutes; then a fade, as long as the file says, else none where the file named the
// length and 8 s where it did not. A song that falls silent for some seconds ends there (the
// emulator's own rule, for the jingles of a game). So `duration()` is what is meant to be played,
// and a song may end before it.
//
// The samples are made here, 16 bits in two channels: at 32 kHz for the Super Nintendo, whose
// sound chip makes that rate (so nothing is resampled inside the emulator, and the player's own
// resampler takes it to the device's rate), and at 48 kHz for the others, whose emulators make
// their sound for whatever rate they are asked (band-limited synthesis).
//
// **The emulator runs in a helper process** (`arietta-probe --game-music`, one per song that
// plays, and one for each list of songs): Game Music Emu is old emulator code, and a crafted file
// made it abort (an assertion that distributions leave in), shift by hundreds of bits and loop
// for ever (fuzzing, 2026-12-08). Here that ends the song with a reason; what libgme does goes no
// further than the helper. Every question has a time limit, and the way to a place in a song is
// asked for in steps, so that no single question takes long. Where no helper can be started at
// all, the emulator runs here, as the library's reader then reads files itself.
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engine/source.h"

namespace arietta {

bool is_game_music(std::string_view name);   // by the ending of the name
bool game_music_plays();                     // this Arietta is built with Game Music Emu
// Its version as 0x000606 for 0.6.6; 0 without it. Before 0.6.4 the fade a file names is not
// known: such a song plays to its length without one.
unsigned game_music_emu_version();

// The list of a game's songs that rips of NSF, GBS and the like come with: `<name>.m3u` beside
// the file, whose lines are "game.nsf::NSF,3,Title,2:30,,10" (the song, its name, length, loop
// and fade). It names the songs, says how long each is and in which order they come; the file's
// songs are then the list's (where it names only songs the file has). Empty if there is none,
// or if what has that name is not such a list (an ordinary playlist).
std::string game_list_beside(const std::string& path);
// A line of such a list, and the file it names.
bool names_a_game_song(std::string_view line, std::string* file = nullptr);

struct GameSong {
	std::string title, game, author, copyright, comment;
	std::string date;     // the year the copyright names
	std::string system;   // "Nintendo NES", "Super Nintendo", ...
	std::string kind;     // the kind of file: "NSF", "SPC", "VGM", ...
	double seconds = 0;   // what is played of it, the fade included
	uint32_t rate = 0;    // what it is made at
};

// The songs of a file, in order. Throws SourceError.
std::vector<GameSong> game_songs(const std::string& path);

// A song of a file (ref.subtrack; -1: the first). Throws SourceError.
std::unique_ptr<Source> open_game_music(const TrackRef& ref);

// The emulator in the process that calls these, for the helper itself (and the library's reader,
// which runs in a helper already) and for fuzzing: what a file does to libgme happens here.
std::vector<GameSong> game_songs_here(const std::string& path);
std::unique_ptr<Source> open_game_music_here(const TrackRef& ref);

// The helper's side of the conversation: questions from `in`, answers to `out`, until `in` ends.
// What the program returns.
int game_music_helper(std::FILE* in, std::FILE* out);

}  // namespace arietta
