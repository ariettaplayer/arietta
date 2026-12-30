// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Cue sheets, which come with downloads and rips of every age, and FLAC's cue sheet block (the
// same bytes taken as one, with the rate from the first four).
#include "engine/cue.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	CueSheet sheet;
	parse_cue(std::string(fuzz::text(data, size)), "/nowhere-for-fuzzing", sheet);
	for (const CueTrack& t : sheet.tracks) in_file(t, "/nowhere-for-fuzzing/album.flac");
	CueSheet inside;
	parse_cue(std::string(fuzz::text(data, size)), "/nowhere-for-fuzzing", inside, "/nowhere-for-fuzzing/album.flac");
	if (size >= 4) {
		CueSheet block;
		const uint32_t rate = (uint32_t)data[0] << 16 | (uint32_t)data[1] << 8 | data[2];
		parse_flac_cue_block(data + 4, size - 4, rate, "/nowhere-for-fuzzing/album.flac", block);
	}
	return 0;
}
