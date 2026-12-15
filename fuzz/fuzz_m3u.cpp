// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Playlist files: M3U with our own comment lines, PLS, XSPF (one input read as each).
#include "engine/m3u.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	parse_m3u(fuzz::text(data, size), "/nowhere-for-fuzzing");
	parse_pls(fuzz::text(data, size), "/nowhere-for-fuzzing");
	parse_xspf(fuzz::text(data, size), "/nowhere-for-fuzzing");
	return 0;
}
