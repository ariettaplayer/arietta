// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// DST frames (SACDs and DSDIFF files) into the frame decoder. The first byte says the channels
// and the frame's size.
#include <vector>

#include "dstdec.h"
#include "fuzz_common.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size < 1) return 0;
	static dstdec::FrameDecoder decoder;      // large: one for the whole run, as the player keeps one per thread
	const unsigned channels = data[0] % 6 + 1;
	const unsigned bytes = (data[0] & 0x80) ? 9408 : 4704;   // DSD128 or DSD64
	if (!decoder.configure(channels, bytes)) return 0;
	std::vector<uint8_t> out(decoder.frame_bytes());
	decoder.decode(data + 1, size - 1, out.data());
	return 0;
}
