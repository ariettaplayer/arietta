// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace arietta {

struct BluRayTrack {
	std::string playlist;
	int number, total;
};

// Only chapter-per-clip playlists in a BDMV/STREAM folder. File names, never paths
// supplied by the disc. Other videos can still be opened explicitly.
std::map<std::string, BluRayTrack> bluray_tracks(const std::filesystem::path& folder);

std::vector<std::string> ordered_bluray_tracks(const std::filesystem::path& folder);

}  // namespace arietta
