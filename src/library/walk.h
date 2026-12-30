// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Going through one of the library's folders, the one way for everybody who does it (the scan
// reads the files, the watch only wants the folders).
//
// - Folders and files whose names begin with a dot are left out, and so are folders that are
//   library folders in their own right.
// - Links to folders are followed where they lead out of the folder: music kept elsewhere and
//   linked in. A link to a place inside (or around) the folder itself would only bring the same
//   files a second time, or go round for ever; and each place outside is entered once, by
//   whatever way it is reached first.
// - Folders are gone through in order of their names, so that this is the same way every time.
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace arietta {

struct WalkedFolder {
	std::filesystem::path dir;                             // the folder as it is reached
	std::string inside;                                    // its path inside the root, "" for the root itself
	std::vector<std::filesystem::directory_entry> entries; // what lies in it, by name; names with a dot in front are not among them
	// What lies in it under a name that has no text (listed_name in path_text.h), as near as it gets,
	// and whether it is a folder. Left out of `entries`, and such a folder is not gone into.
	std::vector<std::pair<std::string, bool>> nameless;
};

// Calls `visit` for the folder and for every folder below it. A visit that returns false ends the walk.
// `unlisted`, where given, gets the path inside the root ("" for the root) of every folder that
// could not be listed or not wholly (no permission, an error of the disk) and of every link that
// leads nowhere now or cannot be followed: what is known to lie there may still be there.
void walk_folders(const std::filesystem::path& root, const std::set<std::string>& other_roots, const std::function<bool(const WalkedFolder&)>& visit,
                  std::vector<std::string>* unlisted = nullptr);

// Whether a file or folder is a link (on Windows a symbolic link or a junction).
bool is_a_link(const std::filesystem::path& path);
// Where a file or folder really is, links followed, as text; false where that leads nowhere.
bool real_place(const std::filesystem::path& path, std::string& real);

// Whether a path inside a root lies in a folder inside it ("" is the root itself).
inline bool lies_within(const std::string& inside, const std::string& folder) {
	return folder.empty() || inside == folder || (inside.size() > folder.size() && inside.compare(0, folder.size(), folder) == 0 && inside[folder.size()] == '/');
}

}  // namespace arietta
