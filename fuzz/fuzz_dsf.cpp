// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// DSF files: the whole file read, and read again from the middle.
#include <vector>

#include "engine/dsf_source.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string path = fuzz::as_file(".dsf", data, size);
	try {
		DsfSource source(path);
		std::vector<uint8_t> piece(8192);
		size_t total = 0;
		while (total < (8u << 20)) {
			const size_t n = source.read(piece.data(), piece.size());
			if (n == 0) break;
			total += n;
		}
		if (source.seek(source.duration() / 2)) source.read(piece.data(), piece.size());
	} catch (const std::exception&) {
	}
	return 0;
}
