// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/paths.h"

#include <cstdlib>
#include <filesystem>

namespace arietta {

std::string default_library_path(bool make_folder) {
	namespace fs = std::filesystem;
	if (const char* named = std::getenv("ARIETTA_LIBRARY"); named && *named) return named;
	fs::path data;
#ifdef _WIN32
	// Windows: the user's own data that stays on this computer (%LOCALAPPDATA%\Arietta).
	if (const char* local = std::getenv("LOCALAPPDATA"); local && *local) data = fs::path(local) / "Arietta";
	else data = fs::temp_directory_path() / "Arietta";
#else
	if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg == '/') data = xdg;
	else if (const char* home = std::getenv("HOME"); home && *home) data = fs::path(home) / ".local" / "share";
	else data = fs::temp_directory_path();
	data /= "arietta";
#endif
	std::error_code ec;
	if (make_folder) fs::create_directories(data, ec);
	return (data / "library.db").generic_string();
}

std::string endpoint_keys_path() {
	return (std::filesystem::path(default_library_path()).parent_path() / "endpoints").generic_string();
}

}  // namespace arietta
