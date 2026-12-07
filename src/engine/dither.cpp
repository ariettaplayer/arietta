// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dither.h"

#include <algorithm>
#include <cmath>

namespace arietta {

Dither::Dither(unsigned channels, unsigned bits, uint64_t seed)
	: channels_(std::max(1u, channels)), bits_(std::clamp(bits, 8u, 24u)), scale_((double)(1u << (bits_ - 1))),
	  lowest_(-(int32_t)(1u << (bits_ - 1))), highest_((int32_t)(1u << (bits_ - 1)) - 1), state_(channels_) {
	// Different, never-zero starting points per channel (splitmix64).
	for (unsigned c = 0; c < channels_; ++c) {
		uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		state_[c] = (z ^ (z >> 31)) | 1;
	}
}

// xorshift64*: fast, and far better than this needs.
double Dither::uniform(unsigned channel) {
	uint64_t& s = state_[channel];
	s ^= s >> 12;
	s ^= s << 25;
	s ^= s >> 27;
	return (double)((s * 0x2545F4914F6CDD1Dull) >> 11) * (1.0 / 9007199254740992.0);
}

void Dither::process(const double* in, size_t frames, int32_t* out) {
	for (size_t i = 0; i < frames; ++i)
		for (unsigned c = 0; c < channels_; ++c) {
			// The difference of two uniform numbers is triangular over (-1, 1) steps.
			const double noise = uniform(c) - uniform(c);
			const double v = std::floor(in[i * channels_ + c] * scale_ + noise + 0.5);
			if (v < lowest_ || v > highest_) ++clipped_;
			out[i * channels_ + c] = (int32_t)std::clamp(v, (double)lowest_, (double)highest_);
		}
}

}  // namespace arietta
