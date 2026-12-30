// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// DSD as a stream that has no end yet, in the two forms DSD files have: for a player on the
// network that plays such files and is given, in place of a file, what Arietta plays as it
// plays it (upnp_output.h). The bits are the bits of the music; only their wrapping is made here.
//
// - DSF: a header of 92 bytes, then blocks of 4096 bytes for each channel in turn, each byte
//   holding eight samples with the first in its lowest bit.
// - DSDIFF: chunks with their sizes, then the channels' bytes in turn, the first sample in
//   the highest bit, which is how Arietta holds DSD anyway.
//
// A file says how long it is in its first bytes. A stream cannot, so it says "a week": long
// enough never to end before the music does, and a length every reader can count with.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arietta {

constexpr uint64_t kDsdStreamSeconds = 7 * 24 * 3600;

// What stands before the audio. `rate`: one-bit samples a second and channel (2822400: DSD64); `bytes`: of audio in all
// channels, where that is known (a track by itself; whole blocks for DSF); 0: a week.
std::vector<uint8_t> dsf_stream_header(unsigned channels, uint32_t rate, uint64_t bytes = 0);
std::vector<uint8_t> dsdiff_stream_header(unsigned channels, uint32_t rate, uint64_t bytes = 0);

// DSD as Arietta holds it (the channels' bytes in turn, the first sample in the highest bit)
// into the blocks of a DSF file.
class DsfBlocks {
public:
	static constexpr size_t kBlock = 4096;         // bytes of one channel in a block
	explicit DsfBlocks(unsigned channels = 2) : channels_(channels ? channels : 1) {}
	// Takes bytes in; every block that is full by them is added to `out`.
	void put(const uint8_t* data, size_t bytes, std::vector<uint8_t>& out);
	// What is left, filled up with DSD silence to a whole block (nothing, if nothing is left).
	void finish(std::vector<uint8_t>& out);
	void clear() { held_.clear(); }
	size_t held() const { return held_.size(); }
	size_t block_bytes() const { return kBlock * channels_; }

private:
	void pack(const uint8_t* block, std::vector<uint8_t>& out) const;
	unsigned channels_;
	std::vector<uint8_t> held_;
};

}  // namespace arietta
