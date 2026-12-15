// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Correction filters: the WAV files a measuring program writes.
#include "engine/correction.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string path = fuzz::as_file(".wav", data, size);
	Correction correction;
	read_correction({path}, correction);
	return 0;
}
