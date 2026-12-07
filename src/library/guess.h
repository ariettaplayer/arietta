// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a file's place and name say about its music, for files whose tags do not say it.
//
// Collectors name folders "Artist - Album (1971) [some edition]" and files "03 - Title", and many
// files (above all DSD files, which often carry no tags at all) say nothing else. So what the tags
// lack is read from there, and only that: a tag always wins. What came from the name is marked,
// so that it can be shown as a guess and later written into the file.
#include <string>

#include "library/tags.h"

namespace arietta {

struct PathGuess {
	std::string artist, album, title, date;
	// Who the album is by: the album folder's (or a disc image's) artist only. An artist in a file's
	// own name ("006 - The Doors - Light My Fire") is the track's: in a folder of a compilation
	// each file names another, and as the album's artist that made an album of each of them.
	std::string album_artist;
	int track = 0, disc = 0;
};

// The guess alone. `path_in_root`: the file with its folders, "/" between them. `file_is_album`:
// the file holds a whole album (a disc image), so its own name stands where a folder's would.
PathGuess guess_from_path(const std::string& path_in_root, bool file_is_album);

enum GuessedField { GuessedTitle = 1, GuessedArtist = 2, GuessedAlbum = 4, GuessedDate = 8, GuessedTrack = 16 };

// Fills in what the tags lack. Returns which fields were taken from the path (GuessedField bits).
int fill_from_path(const std::string& path_in_root, bool file_is_album, Tags& tags);

}  // namespace arietta
