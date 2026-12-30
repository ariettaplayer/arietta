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
// the music is near it. An entry at whose path another song lies now is left out, which `error` then says though it was written.
bool export_playlist(Library& library, int64_t playlist, const std::string& file, std::string* error = nullptr);

// Playlists found in a library folder, shown by themselves (the scanner hands over what it found).
// A file that is new or has changed is read, one that is gone (or no longer a playlist) is
// forgotten, the others are left as they are. Not playlists: a file that names nothing Arietta
// plays, and an album's list, which names the files of its own folder and of none other, every
// one of them (rippers write one beside each album, and the library has the album already).
struct FoundPlaylistFile {
	std::string path;                  // inside the library folder
	int64_t size = 0, mtime = 0;
};
// Lists in `unlisted` folders (inside the root: the walk could not list them) are left as they are.
// Each list is a change of its own, so call it outside any other: one that cannot be kept stays as
// it was, for the next scan, and takes nothing else with it. What the library said of the first
// of those comes back; "" where all went well.
std::string keep_found_playlists(Library& library, int64_t root, const std::string& root_path, const std::vector<FoundPlaylistFile>& files,
                          const std::vector<std::string>& unlisted = {});

}  // namespace arietta
