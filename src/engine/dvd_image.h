// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace arietta {

// Half-open byte ranges in a local ISO 9660 image. Each starts at a pack boundary.
// Only linear, contiguous title sets are supported. Menus are never audio tracks.
struct DvdPart {
	int64_t start, end;
	// Of a DVD-Audio title set (AUDIO_TS): its LPCM has a header of its own, which FFmpeg
	// before 9 reads as DVD-Video's, so that it would play as noise (ffmpeg_source.cpp refuses it).
	bool audio = false;
};
std::vector<DvdPart> dvd_parts(const std::string& path);

}  // namespace arietta
