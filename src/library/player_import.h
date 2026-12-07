// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What another player knows of the music: ratings, how often each file was played and skipped,
// when it was last played, and its playlists. Read from the player's own record, never written:
// Strawberry and Clementine (their SQLite files), Rhythmbox (rhythmdb.xml and playlists.xml),
// iTunes, Apple Music and MusicBee (the "iTunes Music Library.xml" they write), Kodi (its
// MyMusic database) and MPD (the sticker database its clients keep ratings in).
//
// A database is copied to a folder of its own first and read there, so that nothing is ever
// opened, locked or written beside the other player's files. Library::import_player() (in
// imports.cpp) matches what was read to the library's tracks by path and takes it in.
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

struct ImportError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

// One file as the other player knows it.
struct ImportedTrack {
	std::string path;                  // a path with "/" ("C:/Music/...", "/home/...", or inside MPD's folder)
	std::string title, artist, album;  // to tell the tracks of one file apart, and for words
	int rating = 0;                    // 0 to 10 as the library counts (half stars), 0: not rated
	int plays = 0, skips = 0;
	int64_t last_played = 0;           // Unix time; 0: not known
};

struct ImportedPlaylist {
	std::string name;
	std::vector<ImportedTrack> entries;   // path and names only
};

struct PlayerRecord {
	std::string kind;                  // "strawberry", "clementine", "rhythmbox", "itunes", "kodi", "mpd"
	std::string name;                  // as the player calls itself: "Strawberry"
	std::string file;                  // what was read
	std::vector<ImportedTrack> tracks;
	std::vector<ImportedPlaylist> playlists;
	int left_out = 0;                  // entries that are no file (streams, podcasts) or name none
};

struct PlayerSource {
	std::string kind, name, file;
};

// The players' records in the places they keep them (Flatpak's too; on Windows the folders of
// the programs' data), that are there. `home` is the user's home folder; the XDG folders are
// taken from the environment unless `xdg` is false (then they are the usual ones in `home`).
std::vector<PlayerSource> find_players(const std::string& home, bool xdg = true);
std::string home_folder();             // HOME, or on Windows USERPROFILE; "" if neither

// Reads a record: the kind is told by the file's content. ImportError with the reason if it is
// none of the kinds above or cannot be read.
PlayerRecord read_player(const std::string& file);

// The readers of the two kinds that are text, for tests and the fuzzer.
PlayerRecord parse_rhythmdb(std::string_view songs_xml, std::string_view playlists_xml);
PlayerRecord parse_itunes_xml(std::string_view plist);

// A file:// address as a path ("file:///home/a%20b.flac" is "/home/a b.flac",
// "file://localhost/C:/x.mp3" is "C:/x.mp3"); a path given as one is returned with "/" for "\".
// Empty for an address of anything else (http://, smb:// is kept as a path of its own kind).
std::string path_of_url(std::string_view url);

}  // namespace arietta
