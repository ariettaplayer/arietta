// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What the scanner's helpers answer. A helper reads files with FFmpeg and TagLib; a file that
// took one of them over could send the program any bytes in place of an answer. The first byte
// says which kind of answer; one that is taken is packed again and must be taken again.
#include "library/probe.h"
#include "fuzz_common.h"

using namespace arietta;

namespace {
template <typename T>
void again(std::string_view bytes) {
	T taken;
	if (!unpack(bytes, taken)) return;
	T twice;
	if (!unpack(pack(taken), twice)) __builtin_trap();
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size < 1) return 0;
	const std::string_view bytes = fuzz::text(data + 1, size - 1);
	switch (data[0] % 5) {
	case 0: again<FileRecord>(bytes); break;
	case 1: again<LoudnessResult>(bytes); break;
	case 2: again<Lyrics>(bytes); break;
	case 3: again<NamesWrite>(bytes); break;
	default: again<ConvertResult>(bytes); break;
	}
	return 0;
}
