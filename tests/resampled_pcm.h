// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include "engine/resampler.h"
#include "test_files.h"

namespace test_files {

// Quarter-rate tone. The peaks between samples reach nearly sqrt(2).
inline Bytes intersample_peaks() {
	Bytes bytes;
	for (int i = 0; i < 6000; ++i) {
		const uint16_t v = (i / 2) % 2 ? -32767 : 32767;
		for (int ch = 0; ch < 2; ++ch) {
			bytes.push_back(uint8_t(v));
			bytes.push_back(uint8_t(v >> 8));
		}
	}
	return wav(2, 24000, 16, bytes);
}

// Exact 24-bit input, well below clipping. The reference goes straight from
// the resampler's doubles to integer words. A float detour loses low bits.
struct ResampledPcm {
	Bytes wav;
	std::vector<int32_t> left;

	ResampledPcm() {
		Bytes bytes;
		std::vector<double> samples;
		for (int i = 0; i < 11025; ++i) {
			const auto v = int32_t(std::lround(6000000 * std::sin(2 * std::numbers::pi * 997 * i / 44100)));
			samples.push_back(v / 8388608.0);
			for (int32_t channel : {v, -v})
				for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t(channel) >> (8 * b)));
		}
		wav = test_files::wav(2, 44100, 24, bytes);
		arietta::Resampler resampler(1, 44100, 96000);
		std::vector<double> reference;
		resampler.process(samples.data(), samples.size(), reference);
		resampler.finish(reference);
		for (double v : reference) left.push_back(int32_t(std::nearbyint(v * 2147483648.0)));
	}
};

}  // namespace test_files
