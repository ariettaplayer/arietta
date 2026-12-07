// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Applies a long filter given as its impulse response: every sample of the audio starts a copy of
// the response, scaled by the sample, and the copies add up (convolution). That is how a room
// correction made by a measuring program is played, and the only way to play a filter that is
// not made of a few simple sections.
//
// Done sample by sample, a response of N points costs N multiplications per sample. Here the
// audio is worked on in blocks, in the frequency domain: the response is cut into pieces as long
// as a block, each piece is kept as its spectrum, and a block of output is the sum of the last
// blocks' spectra times the pieces' spectra, brought back with one transform. The result is the
// same sum of products (to the last few digits of double precision); only the order of the
// arithmetic differs.
//
// Timing: a filter delays what goes through it; one with a symmetric response by half its
// length. That delay is known (ConvolverPlan::delay) and taken out again: so many frames are
// left out at the start, and finish() gives the same number at the end, so that N frames in are
// N frames out and the music stays where the player thinks it is.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/fft.h"

namespace arietta {

// Filters made ready for use: cut up and transformed. Made once, used by every stream that needs it.
struct ConvolverPlan {
	size_t block = 0;                 // frames worked on at a time
	size_t pieces = 0;                // how many blocks a response spans
	size_t points = 0;                // the length of the responses
	size_t delay = 0;                 // frames left out at the start of a stream
	// Per filter, its pieces one after the other, each block + 1 pairs (see fft.h).
	std::vector<std::vector<double>> spectra;
	std::vector<std::vector<bool>> silent;        // per filter and piece: nothing in it, nothing to add

	// `filters`: one response for all channels, or one per channel (shorter ones count as followed by zeros).
	// `block`: 0 for a size that suits the length.
	static std::shared_ptr<const ConvolverPlan> make(const std::vector<std::vector<double>>& filters, size_t delay, size_t block = 0);
};

class Convolver {
public:
	Convolver(std::shared_ptr<const ConvolverPlan> plan, unsigned channels);
	// Interleaved frames in; interleaved frames are appended to `out`, a block's worth whenever one is full.
	void process(const double* in, size_t frames, std::vector<double>& out);
	// End of the stream: appends what is still to come for the audio put in (as if silence followed),
	// as many frames as went in and have not come out. Fresh afterwards.
	void finish(std::vector<double>& out);
	void reset();
	// Frames that went in and have not come out yet.
	size_t held() const { return (size_t)(taken_ - given_); }

private:
	void feed(const double* in, size_t frames, std::vector<double>& out, uint64_t at_most);
	void run_block(std::vector<double>& out, uint64_t at_most);

	std::shared_ptr<const ConvolverPlan> plan_;
	unsigned channels_;
	RealFft fft_;
	std::vector<std::vector<double>> recent_;     // per channel: the block before and the block being filled
	std::vector<std::vector<double>> line_;       // per channel: the spectra of the last `pieces` blocks, in a ring
	std::vector<double> sum_, time_, block_out_;
	size_t fill_ = 0, head_ = 0;
	uint64_t taken_ = 0, given_ = 0, skip_ = 0;
};

// The plain sum of products, for comparison in tests: `out` gets signal.size() values.
void convolve_plainly(const std::vector<double>& signal, const std::vector<double>& filter, size_t delay, std::vector<double>& out);

}  // namespace arietta
