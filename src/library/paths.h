// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where Arietta keeps its own files.
#include <string>

namespace arietta {

// The library file: what ARIETTA_LIBRARY names, or "arietta/library.db" in the user's data folder
// (XDG_DATA_HOME, by default ~/.local/share). The folder is made if it is not there, unless told
// not to (for looking whether there is a library, without leaving anything behind).
std::string default_library_path(bool make_folder = true);
// Where this Arietta's id and the keys of the endpoints paired with it are kept: beside the
// library file (engine/endpoint_output.h).
std::string endpoint_keys_path();

}  // namespace arietta
