// SPDX-License-Identifier: LGPL-2.1-or-later
/*
 * Direct Stream Transfer (DST) decoder
 * Copyright (c) 2014 Peter Ross <pross@xvid.org>
 * Copyright (c) 2026 Arietta contributors (the changes listed in dstdec.cpp)
 *
 * Derived from FFmpeg's libavcodec/dstdec.c (release n9.1). See dstdec.cpp for
 * the license notice and the list of changes made for Arietta.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace dstdec {

inline constexpr unsigned kMaxChannels = 6;
inline constexpr unsigned kMaxElements = 2 * kMaxChannels;
inline constexpr uint8_t kDsdSilence = 0x69;

enum class Result {
	Ok,           // the frame was decoded
	Invalid,      // damaged or malformed frame
	Unsupported,  // well-formed DST that uses a feature this decoder lacks (more than one segment per frame)
};

// Decodes single DST frames. Frames are independent of each other, so one decoder can be used for any
// frame of a stream, and several decoders can work on different frames at the same time.
class FrameDecoder {
public:
	// channels: 1..6. bytes_per_channel: DSD bytes per channel in one frame (4704 for DSD64 at 75 frames/s).
	bool configure(unsigned channels, unsigned bytes_per_channel);
	unsigned channels() const { return channels_; }
	size_t frame_bytes() const { return static_cast<size_t>(channels_) * bytes_per_channel_; }

	// Decode one DST frame to DSD: byte-interleaved channels, most significant bit first.
	// `out` must hold frame_bytes() bytes. Unless the result is Ok, `out` is filled with DSD silence.
	Result decode(const uint8_t* in, size_t in_bytes, uint8_t* out);

private:
	struct Table {
		unsigned elements;
		unsigned length[kMaxElements];
		int coeff[kMaxElements][128];
	};

	unsigned channels_ = 0;
	unsigned bytes_per_channel_ = 0;
	Table fsets_{}, probs_{};
	alignas(16) int16_t filter_[kMaxElements][16][256];
};

}  // namespace dstdec
