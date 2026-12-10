// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The voice made quieter, for singing along. A singer is mostly recorded in the middle of the
// stereo picture: the same sound, at the same time, in both channels. What is placed to one side
// is louder in one channel than in the other, or comes later in one of them.
//
// So the music is looked at frequency by frequency, a few hundredths of a second at a time (a
// short-time Fourier transform: windows of about 90 ms, each a quarter of that after the one
// before), and at each frequency it is asked how alike the two channels are there:
//
//   alike = 2 Re(L conj(R)) / (|L|^2 + |R|^2)
//
// which is 1 where the two are the same, 0 where one is silent, below 0 where they are opposed.
// Where they are alike (from 0.6, wholly from 0.95), what they have in common, M = (L + R) / 2,
// is taken out of both; where they are not, nothing is done. Only between about 150 Hz and 8 kHz,
// where the voice is (the bass, the kick drum and the cymbals stay). How much is taken out at a
// frequency changes smoothly from one window to the next, so that it does not flutter.
//
// What is placed to one side stays whole. What else is in the middle in that band goes with the
// voice (often the snare and a bass line's overtones), and a voice recorded in stereo or with
// much reverb stays partly. Separating a voice from the rest by a trained model does it far
// better and is not done here.
//
// The first version took the middle out of everything in the band, whatever was placed where:
// every instrument lost half of itself, and it was heard as everything made quieter, not the
// voice (2026-12-10).
//
// The windows are a Hann window's square root on the way in and on the way out, so that where
// nothing is taken out the music comes back as it went in, to the rounding. The stage holds back
// one window less a step (held()) and gives exactly as many frames out as came in, in step with
// them: the first frames it makes are silence from before the music and are left out, and
// finish() gives the end.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/fft.h"

namespace arietta {

class VoiceQuieter {
public:
	static constexpr double kLowHz = 150, kHighHz = 8000;
	// How alike the channels must be for anything to be taken out, and to be taken out wholly.
	static constexpr double kFrom = 0.6, kWholly = 0.95;

	explicit VoiceQuieter(uint32_t rate);
	// Interleaved stereo frames (left, right) in; what is ready is added to `out`, interleaved.
	void process(const double* in, size_t frames, std::vector<double>& out);
	// What is still held, so that as many frames have come out as went in; then as new.
	void finish(std::vector<double>& out);
	void reset();
	// The frames that went in and have not come out yet.
	size_t held() const { return (size_t)(in_count_ - out_count_); }
	// The window, in frames.
	size_t window() const { return n_; }

private:
	void step();
	uint32_t rate_;
	size_t n_, hop_;
	RealFft fft_;
	std::vector<double> window_;       // the square root of a periodic Hann window
	std::vector<double> band_;         // per frequency: 1 in the voice's band, 0 outside, smooth between
	std::vector<double> taken_;        // per frequency: how much of the middle is taken out now
	std::vector<double> in_[2];        // the last window of each channel
	std::vector<double> sum_[2];       // what the windows add up to, the oldest step complete
	std::vector<double> frame_, spectrum_[2];
	size_t filled_ = 0;                // frames of the step being filled
	size_t drop_ = 0;                  // frames still to be left out at the start
	uint64_t in_count_ = 0, out_count_ = 0;
};

}  // namespace arietta
