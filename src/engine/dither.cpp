// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dither.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>

namespace arietta {

namespace {

std::atomic<bool> shaping_on{true};

// The F-weighted filter (see dither.h): the noise that leaves is e[n] - sum c[k] e[n-1-k].
constexpr double kShape[] = {2.412, -3.370, 3.937, -4.174, 3.353, -2.205, 1.281, -0.569, 0.0847};
constexpr size_t kTaps = std::size(kShape);
// An error is the dither (up to a step either way) and the rounding (half a step): beyond that
// only where a sample was clipped, which must not be fed back (it would grow).
constexpr double kMostError = 1.5;

}  // namespace

void set_noise_shaping(bool on) { shaping_on.store(on, std::memory_order_relaxed); }
bool noise_shaping() { return shaping_on.load(std::memory_order_relaxed); }

bool Dither::can_shape(unsigned bits, uint32_t rate) { return bits <= 16 && (rate == 44100 || rate == 48000); }

Dither::Dither(unsigned channels, unsigned bits, uint32_t rate, bool follows, uint64_t seed)
	: channels_(std::max(1u, channels)), bits_(std::clamp(bits, 8u, 24u)), can_shape_(follows && can_shape(bits_, rate)), scale_((double)(1u << (bits_ - 1))),
	  lowest_(-(int32_t)(1u << (bits_ - 1))), highest_((int32_t)(1u << (bits_ - 1)) - 1), state_(channels_), errors_(can_shape_ ? channels_ * kTaps : 0) {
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
	const bool shape = shaped();
	if (shape != was_shaped_) {
		std::fill(errors_.begin(), errors_.end(), 0.0);     // switched on: nothing from before to feed back
		was_shaped_ = shape;
	}
	if (shape) {
		for (size_t i = 0; i < frames; ++i)
			for (unsigned c = 0; c < channels_; ++c) {
				double* e = errors_.data() + c * kTaps;
				double fed = 0;
				for (size_t k = 0; k < kTaps; ++k) fed += kShape[k] * e[k];
				const double signal = in[i * channels_ + c] * scale_;
				const double want = signal - fed;
				const double noise = uniform(c) - uniform(c);
				double v = std::floor(want + noise + 0.5);
				// Counted where the music itself is beyond full scale: the shaped hiss reaches some
				// twenty steps, and a master that peaks just below full scale is no fault of its own.
				if (signal < lowest_ - 0.5 || signal > highest_ + 0.5) ++clipped_;
				v = std::clamp(v, (double)lowest_, (double)highest_);
				out[i * channels_ + c] = (int32_t)v;
				for (size_t k = kTaps - 1; k > 0; --k) e[k] = e[k - 1];
				e[0] = std::clamp(v - want, -kMostError, kMostError);
			}
		return;
	}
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
