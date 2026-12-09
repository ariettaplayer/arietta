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
// is what this does.
//
// Noise shaping (16 bits or fewer, at 44.1 and 48 kHz): the error of each rounding, dither and
// all, is fed back through a filter so that the hiss leaves the middle of the band, where the ear
// hears best, for the top, where it hears least. The filter is the nine-point "F-weighted" one of
// Lipshitz, Vanderkooy and Wannamaker ("Minimally audible noise shaping", JAES 39, 1991), the
// same SoX has: worked out from its numbers (tests/test_dither.cpp checks it on the noise itself),
// at 44.1 kHz the hiss is 12 dB lower in the bass, 18 dB at 2 kHz and 24 dB at 3.5 kHz, and 25 dB
// higher at 20 kHz; at 48 kHz much the same. At 24 bits the hiss lies 144 dB down and shaping
// would gain nothing that can be heard; at higher rates the filter's shape would fall elsewhere.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arietta {

// Whether reductions that can be shaped are (on unless switched off). Every Dither that follows it
// reads it at each block, so a change is heard at once. Any thread.
void set_noise_shaping(bool on);
bool noise_shaping();

class Dither {
public:
	// bits: 8 to 24. Every channel gets its own noise. rate: the audio's (0: not known), for the
	// shaping; `follows` false leaves this one unshaped whatever the setting.
	Dither(unsigned channels, unsigned bits, uint32_t rate = 0, bool follows = true, uint64_t seed = 0x9E3779B97F4A7C15ull);

	unsigned bits() const { return bits_; }
	// Whether its noise is shaped now.
	bool shaped() const { return can_shape_ && noise_shaping(); }
	// Whether a reduction to `bits` at `rate` can be shaped.
	static bool can_shape(unsigned bits, uint32_t rate);
	// Interleaved samples in (full scale = 1.0); integers of bits() bits out, one per sample.
	void process(const double* in, size_t frames, int32_t* out);
	// Samples that were beyond full scale and had to be clipped.
	uint64_t clipped() const { return clipped_; }

private:
	double uniform(unsigned channel);   // in [0, 1)

	unsigned channels_, bits_;
	bool can_shape_;
	bool was_shaped_ = false;
	double scale_;
	int32_t lowest_, highest_;
	std::vector<uint64_t> state_;
	std::vector<double> errors_;       // shaping: the last errors of each channel, newest first
	uint64_t clipped_ = 0;
};

}  // namespace arietta
