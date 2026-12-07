// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Makes DSD: turns samples at the DSD rate into one bit each.
//
// One bit can only say "up" or "down", so each sample is wrong by a lot. The trick of DSD is to
// decide each bit with the errors of the bits before it in mind, in such a way that the errors
// cancel in the audio band and pile up far above it, where a DAC's analogue filter (and the ear)
// leaves them behind. A modulator is the rule for that: a filter through which the error of
// each bit acts on the next ones. Its "noise transfer function" says how much of the error is
// left at each frequency: nearly nothing in the audio band, more than all of it above.
//
// The rule used here (designed when the modulator is made, in double precision):
//   - the error is cancelled completely at `order` frequencies spread over the audio band so
//     that what is left between them is as little as it can be (the roots of a Legendre
//     polynomial, scaled to the band's edge);
//   - above the band the error is raised by no more than `peak_gain` (1.4 here; the textbook
//     limit is 1.5), and levelled out there like a Butterworth filter. This number is the
//     trade: higher means less noise in the band, and a modulator that gives up at lower
//     levels.
//
// A modulator of high order is only stable up to some level below "every bit up". The level
// that comes in is therefore to be at most about 0.7 (the DSD reference level is 0.5; discs
// peak at up to 0.71). Should it be overdriven all the same, the error that is fed back is
// held within bounds, which keeps it from running away: it distorts for that moment and
// recovers by itself (counted in overloads()).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arietta {

struct ModulatorDesign {
	unsigned order = 0;
	double rate = 0, band_hz = 0, peak_gain = 0;
	std::vector<double> b, a;         // the noise transfer function B/A in powers of 1/z, order + 1 numbers each, both beginning with 1

	bool valid() const { return order != 0; }
	// How much of the bits' error is left at a frequency, in dB (negative in the band).
	double noise_db(double hz) const;
	// `order` 1 to 8; `band_hz`: the band the noise is kept out of; `peak_gain` above 1.
	static ModulatorDesign make(unsigned order, double dsd_rate, double band_hz = 20000, double peak_gain = 1.4);
};

// One channel's modulator.
class DsdModulator {
public:
	explicit DsdModulator(const ModulatorDesign& design);
	// `count` samples in (a multiple of 8; 1.0 would be "every bit up"), count / 8 bytes out, the
	// first bit of each byte in its highest place (as DSD is kept in this program).
	void process(const double* in, size_t count, uint8_t* out, size_t out_step = 1);
	void reset();
	// Samples at which the modulator was driven too hard and had to hold its error back.
	uint64_t overloads() const { return overloads_; }

	void set_hold(double most) { kHold = most; }

private:
	static constexpr unsigned kMaxOrder = 8;
	double kHold = 1.25;              // the most of a bit's error that is fed back (in clean work it stays below 1.2)
	unsigned order_;
	double e_gain_[kMaxOrder] = {}, w_gain_[kMaxOrder] = {};
	double ahead_[kMaxOrder + 1] = {};        // what is already known of the sums due 1, 2, ... samples from now; the last stays 0
	uint64_t overloads_ = 0;
};

}  // namespace arietta
