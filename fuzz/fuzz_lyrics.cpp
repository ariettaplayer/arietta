// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Words of songs, with times (.lrc) or without.
#include "library/lyrics.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const Lyrics lyrics = parse_lyrics(fuzz::text(data, size));
	// The times of words: each piece within itself and after the one before it.
	for (const LyricLine& line : lyrics.lines) {
		for (size_t k = 0; k < line.pieces.size(); ++k) {
			const LyricPiece& p = line.pieces[k];
			if (!(p.to >= p.from) || p.from < line.at || (k > 0 && p.from < line.pieces[k - 1].from)) __builtin_trap();
		}
		if (line.at < 0 && !line.pieces.empty()) __builtin_trap();
	}
	// And written back, read again without harm.
	parse_lyrics(timed_text(lyrics.lines));
	return 0;
}
