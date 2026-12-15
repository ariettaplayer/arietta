// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Text of any age and encoding (cue sheets, playlists, lyrics files).
#include "engine/text_in.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string utf8 = text_to_utf8(fuzz::text(data, size));
	if (!valid_utf8(utf8)) __builtin_trap();   // what comes out is always UTF-8
	western_to_utf8(fuzz::text(data, size));
	return 0;
}
