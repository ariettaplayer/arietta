// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The library's playlists as files other players read, and such files as playlists of the
// library (the M3U format: see engine/m3u.h for what is read and written).
#include <string>

#include "library/library.h"

namespace arietta {

struct PlaylistImport {
	int64_t playlist = 0;
	std::string name;
	int entries = 0;                   // what the playlist holds now
	int in_library = 0;                // of those, tracks the library knows
	int not_there = 0;                 // files that are named and are not there
	int passed_over = 0;               // lines that name something Arietta does not play
};

// Takes a playlist file in as a new playlist: named `name`, or as the file says, or after the
// file. A disc image or an album in one file that the list names without saying which track
// becomes all of its tracks. False if the file cannot be read or names nothing.
bool import_playlist(Library& library, const std::string& file, const std::string& name, PlaylistImport& out, std::string* error = nullptr);

// Writes a playlist of the library as a file, with names relative to the file's folder where
// the music is near it.
bool export_playlist(Library& library, int64_t playlist, const std::string& file, std::string* error = nullptr);

}  // namespace arietta
