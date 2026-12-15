// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Dolby and DTS frames as files and discs hold them, laid into bursts for a receiver. The first
// byte says which coding; the rest is handed over in pieces of the sizes the bytes after it say.
#include <vector>

#include "engine/bitstream.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size < 2) return 0;
	const Coding codings[] = {Coding::Ac3, Coding::Eac3, Coding::TrueHd, Coding::Dts, Coding::DtsHd};
	const Coding coding = codings[data[0] % 5];
	const uint8_t piece = data[1];
	data += 2;
	size -= 2;
	dolby_frame(data, size);
	dts_frame(data, size);
	dts_substream_bytes(data, size);
	truehd_unit(data, size);
	streams_in_eld(data, size);
	monitor_in_eld(data, size);
	BurstPacker packer(coding);
	std::vector<uint8_t> out;
	for (size_t at = 0; at < size;) {
		const size_t n = std::min<size_t>(size - at, piece ? (size_t)piece * 37 : size);
		packer.put(data + at, n, out);
		at += n;
		if (out.size() > (16u << 20)) out.clear();
	}
	packer.finish(out);
	return 0;
}
