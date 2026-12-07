// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A path as Arietta keeps and compares it: with forward slashes on every system. Windows takes
// them as well as its own backslashes, Qt gives them there, and a library kept that way means
// the same everywhere. Every path that becomes text inside Arietta is a filesystem path's
// generic_string(); a path that comes in as text (the command line, a file manager) is brought
// to the same form here. On POSIX systems a backslash is a letter of a name and stays.
#include <algorithm>
#include <string>

namespace arietta {

inline std::string kept_path(std::string path) {
#ifdef _WIN32
	std::replace(path.begin(), path.end(), '\\', '/');
#endif
	return path;
}

}  // namespace arietta
