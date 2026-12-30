// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Playlist files: M3U and M3U8 (a text file with one file per line, which every player reads),
// PLS (Winamp's "File1=...", also what stations hand out) and XSPF (the XML kind VLC, Audacious
// and Strawberry write). Which one a file is goes by its ending.
//
// Reading M3U takes what is found in the wild: the plain list and the "extended" one with a title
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
//
// PLS says the same with keys of its own ("Arietta2=track=3,area=multichannel" beside "File2=");
// XSPF with a "meta" element in the track whose "rel" is kPartRel. Names in PLS are read as in
// M3U; in XSPF a location is an address (RFC 3986: "file:///music/A%20Song.flac", or relative to
// the playlist, percent-encoded), and so is written.
#include <string>
#include <string_view>
#include <vector>

#include "engine/source.h"

namespace arietta {

struct PlaylistFileEntry {
	TrackRef ref;                      // the file as a full path, and which part of it if the list says
	std::string title;                 // what "#EXTINF" or PLS's "Title" says, often "Artist - Title"; XSPF's title
	double seconds = 0;                // 0: not said
	std::string artist, album;         // where the file says them apart (XSPF's creator and album); written
	                                   // into M3U and PLS as "Artist - Title"
};

struct PlaylistFile {
	std::string name;                  // "#PLAYLIST:", XSPF's title, if there is one
	std::vector<PlaylistFileEntry> entries;
	int passed_over = 0;               // lines that name something Arietta does not play
	bool too_long = false;             // it names more than any list of music does (200,000 entries, or 64 MiB): read as far as that
};

// By the ending of the name: ".m3u", ".m3u8", ".pls" or ".xspf".
bool is_playlist_file(std::string_view name);

// What a path from a list may mean where no file is called as it is written: names near the list are
// written percent-encoded by some players ("01%20One.flac", VLC). The path with its last name decoded, then
// its last two and so on; the folders the list itself lies in stand in front as they are called. Only those that
// differ, in UTF-8.
std::vector<std::string> percent_readings(const std::string& path);
enum class PlaylistKind { M3u, Pls, Xspf };
PlaylistKind playlist_kind(std::string_view name);      // M3U for any other ending

// What Arietta's part of a file is called in XSPF ("rel" of a track's "meta").
inline constexpr const char* kPartRel = "https://github.com/ariettaplayer/arietta/part";

// `folder`: the folder the playlist lies in, against which its relative names are read.
PlaylistFile parse_m3u(std::string_view text, const std::string& folder);
PlaylistFile parse_pls(std::string_view text, const std::string& folder);
PlaylistFile parse_xspf(std::string_view text, const std::string& folder);
// Of the kind its ending says.
bool read_playlist(const std::string& path, PlaylistFile& out, std::string* error = nullptr);

// The text of a playlist file that will lie in `folder`.
std::string format_m3u(const PlaylistFile& list, const std::string& folder);
std::string format_pls(const PlaylistFile& list, const std::string& folder);
std::string format_xspf(const PlaylistFile& list, const std::string& folder);
// Written beside the target first and moved into place, so that a failure leaves the old file.
bool write_m3u(const std::string& path, const PlaylistFile& list, std::string* error = nullptr);
bool write_playlist(const std::string& path, const PlaylistFile& list, std::string* error = nullptr, bool free = false);   // of the kind its ending says; `free`: only where nothing has the name

}  // namespace arietta
