// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

namespace arietta {

// What a helper process (arietta-probe: the scanner's reader, the loudness measurement, the
// converter, the tag writer, the game music emulator) takes from the system once it is confined.
// Those read files nobody vouches for with FFmpeg, TagLib and Game Music Emu, whose faults are
// many (fuzz/README.md), so whatever a file makes of them must not reach beyond the helper.
struct Confined {
	bool calls = false;    // no network, no programs, no processes but its own threads, no signals to others
	bool files = false;    // no file written, made, removed or renamed but beneath the folders given
};

// Confines the calling process for good, as far as the system allows (Linux: a seccomp filter of
// the calls above, and Landlock for files; elsewhere nothing yet). It may write files only beneath
// `write_in` (the folders of the files the tag writer writes into, the converter's folder; none
// for every other helper), and reads anything. What it holds already (its input and output, files
// open) it keeps.
Confined confine_helper(const std::vector<std::string>& write_in);

// The folders of `write_in` that are not beneath another of them.
std::vector<std::string> outermost_folders(std::vector<std::string> folders);

}  // namespace arietta
