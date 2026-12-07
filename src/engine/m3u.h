// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Playlist files (M3U, M3U8): a text file with one file per line, which every player reads.
//
// Reading takes what is found in the wild: the plain list and the "extended" one with a title
// and a length before each file ("#EXTINF"), names relative to the playlist's folder or whole,
// "file://" addresses, names written on Windows (backslashes), text in UTF-8 or in the Western
// code page such files were written in before it. An http or https address is a station
// (radio.h) and kept as it is, in its place; other addresses on the network are counted and
// passed over.
//
// Writing is UTF-8 with names relative to the playlist's folder where the file lies in it or
// near it, so that music and playlist can be moved together.
//
// One thing the format cannot say is "track 3 of this disc image" or "this part of that file"
// (a track of an album kept as one file with a cue sheet). Arietta says it in a comment line of
// its own before the file's line; other players pass that over and play the file whole.
//
//   #EXTM3U
//   #PLAYLIST:Late evening
//   #EXTINF:215,Nina Example - A Song
//   ../Music/Nina Example/Album/03 A Song.flac
//   #ARIETTA:track=3,area=multichannel
//   #EXTINF:301,Second Movement
//   /music/discs/Some Disc.iso
//   #ARIETTA:track=2,from=254.52,to=431.3
//   #EXTINF:177,A Song from an Album in One File
//   ../Music/Album.flac
#include <string>
#include <string_view>
#include <vector>

#include "engine/source.h"

namespace arietta {

struct PlaylistFileEntry {
	TrackRef ref;                      // the file as a full path, and which part of it if the list says
	std::string title;                 // what "#EXTINF" says after the comma; often "Artist - Title"
	double seconds = 0;                // from "#EXTINF"; 0: not said
};

struct PlaylistFile {
	std::string name;                  // "#PLAYLIST:", if there is one
	std::vector<PlaylistFileEntry> entries;
	int passed_over = 0;               // lines that name something Arietta does not play
};

// By the ending of the name: ".m3u" or ".m3u8".
bool is_playlist_file(std::string_view name);

// `folder`: the folder the playlist lies in, against which its relative names are read.
PlaylistFile parse_m3u(std::string_view text, const std::string& folder);
bool read_m3u(const std::string& path, PlaylistFile& out, std::string* error = nullptr);

// The text of a playlist file that will lie in `folder`.
std::string format_m3u(const PlaylistFile& list, const std::string& folder);
// Written beside the target first and moved into place, so that a failure leaves the old file.
bool write_m3u(const std::string& path, const PlaylistFile& list, std::string* error = nullptr);

}  // namespace arietta
