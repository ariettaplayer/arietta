// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reduces audio to fewer bits, for devices that take fewer bits than the audio has.
//
// Cutting or rounding the lower bits away makes an error that depends on the music: it shows up as
// distortion on quiet passages, and the quietest details vanish. Adding the right small noise before
// rounding (dither with a triangular distribution, two steps wide) makes the error independent of
// the music instead: a constant, featureless hiss at the very bottom, through which details below
// the last bit stay audible. That is the textbook result (Lipshitz, Wannamaker, Vanderkooy), and it
// is what this does. Noise shaping, which moves that hiss to where the ear is less sensitive, is a
// later refinement.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arietta {

class Dither {
public:
	// bits: 8 to 24. Every channel gets its own noise.
	Dither(unsigned channels, unsigned bits, uint64_t seed = 0x9E3779B97F4A7C15ull);

	unsigned bits() const { return bits_; }
	// Interleaved samples in (full scale = 1.0); integers of bits() bits out, one per sample.
	void process(const double* in, size_t frames, int32_t* out);
	// Samples that were beyond full scale and had to be clipped.
	uint64_t clipped() const { return clipped_; }

private:
	double uniform(unsigned channel);   // in [0, 1)

	unsigned channels_, bits_;
	double scale_;
	int32_t lowest_, highest_;
	std::vector<uint64_t> state_;
	uint64_t clipped_ = 0;
};

}  // namespace arietta
