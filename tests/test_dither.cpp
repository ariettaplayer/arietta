// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Dither: the properties that make it the right way to drop bits.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <vector>

#include "engine/dither.h"

using namespace arietta;

namespace {

const double kTau = 2.0 * std::numbers::pi;
const double kStep = 1.0 / 32768.0;   // one step of 16 bits

std::vector<int32_t> reduce(Dither& d, const std::vector<double>& x, unsigned channels = 1) {
	std::vector<int32_t> out(x.size());
	d.process(x.data(), x.size() / channels, out.data());
	return out;
}

// Level in dB (re full scale) of the tone at `hz` in 16-bit samples.
double tone_db(const std::vector<int32_t>& x, double hz, double rate) {
	double re = 0, im = 0;
	for (size_t i = 0; i < x.size(); ++i) {
		re += x[i] * kStep * std::cos(kTau * hz * (double)i / rate);
		im += x[i] * kStep * std::sin(kTau * hz * (double)i / rate);
	}
	return 20.0 * std::log10(std::max(2.0 * std::hypot(re, im) / (double)x.size(), 1e-300));
}

}  // namespace

// A level between two steps comes out right on average, wherever between the steps it lies.
TEST(Dither, TheAverageIsExact) {
	for (double steps : {0.0, 0.1, 0.25, 0.5, 0.77, -0.3, 100.4, -2000.9}) {
		Dither d(1, 16);
		const std::vector<int32_t> out = reduce(d, std::vector<double>(400000, steps * kStep));
		double sum = 0;
		for (int32_t v : out) sum += v;
		EXPECT_NEAR(sum / (double)out.size(), steps, 0.005) << steps;
	}
}

// The error is the same hiss whatever the signal: its power is a quarter of a step squared for any
// level. Plain rounding has an error between none and a quarter depending on the level, which is
// what makes it sound like distortion.
TEST(Dither, TheErrorDoesNotDependOnTheSignal) {
	for (double steps : {0.0, 0.1, 0.25, 0.5, 0.77}) {
		Dither d(1, 16);
		const std::vector<int32_t> out = reduce(d, std::vector<double>(400000, steps * kStep));
		double power = 0;
		for (int32_t v : out) power += (v - steps) * (v - steps);
		EXPECT_NEAR(power / (double)out.size(), 0.25, 0.005) << steps;
	}
}

// A tone a third of a step high: rounding would turn it into silence. Through dither it is still
// there, at its level, and no harmonics are added.
TEST(Dither, ATonesBelowTheLastBitSurvives) {
	const double rate = 44100, hz = 1000, amplitude = kStep / 3.0;
	std::vector<double> x(441000);
	for (size_t i = 0; i < x.size(); ++i) x[i] = amplitude * std::sin(kTau * hz * (double)i / rate);

	// Rounding alone: nothing is left.
	bool all_zero = true;
	for (double v : x) all_zero = all_zero && std::floor(v * 32768.0 + 0.5) == 0.0;
	EXPECT_TRUE(all_zero);

	Dither d(1, 16);
	const std::vector<int32_t> out = reduce(d, x);
	const double expected = 20.0 * std::log10(amplitude);
	EXPECT_NEAR(tone_db(out, hz, rate), expected, 0.3);
	// The noise in a measurement of this length is about 53 dB below the hiss, at about -150 dB.
	EXPECT_LT(tone_db(out, 2 * hz, rate), expected - 30);
	EXPECT_LT(tone_db(out, 3 * hz, rate), expected - 30);
	EXPECT_LT(tone_db(out, 5 * hz, rate), expected - 30);
}

// A louder tone that rounding would distort: with dither its harmonics are gone.
TEST(Dither, NoDistortionOnQuietMusic) {
	const double rate = 44100, hz = 1000, amplitude = 2.2 * kStep;
	std::vector<double> x(441000);
	for (size_t i = 0; i < x.size(); ++i) x[i] = amplitude * std::sin(kTau * hz * (double)i / rate);
	std::vector<int32_t> rounded(x.size());
	for (size_t i = 0; i < x.size(); ++i) rounded[i] = (int32_t)std::floor(x[i] * 32768.0 + 0.5);
	Dither d(1, 16);
	const std::vector<int32_t> dithered = reduce(d, x);
	const double level = 20.0 * std::log10(amplitude);
	EXPECT_GT(tone_db(rounded, 3 * hz, rate), level - 35);        // rounding: a third harmonic 32 dB below the tone
	EXPECT_LT(tone_db(dithered, 3 * hz, rate), level - 55);       // dither: nothing there
	EXPECT_NEAR(tone_db(dithered, hz, rate), level, 0.1);
}

TEST(Dither, StaysWithinTheBitsAndCountsClipping) {
	for (unsigned bits : {8u, 16u, 20u, 24u}) {
		Dither d(1, bits);
		const int32_t lowest = -(1 << (bits - 1)), highest = (1 << (bits - 1)) - 1;
		std::vector<double> x(20000);
		// Two steps below full scale at the coarsest setting: the dither itself is up to one step.
		for (size_t i = 0; i < x.size(); ++i) x[i] = 0.98 * std::sin(kTau * (double)i / 97.0);
		for (int32_t v : reduce(d, x)) {
			ASSERT_GE(v, lowest);
			ASSERT_LE(v, highest);
		}
		EXPECT_EQ(d.clipped(), 0u) << bits;
		const std::vector<int32_t> out = reduce(d, {1.5, -1.5, 1.0, -1.0, 0.0});
		EXPECT_EQ(out[0], highest);
		EXPECT_EQ(out[1], lowest);
		EXPECT_EQ(out[2], highest);
		EXPECT_GE(d.clipped(), 3u);
	}
}

// Each channel has noise of its own (the same noise on both would sit in the middle of the stereo
// image), and the same seed gives the same result.
TEST(Dither, ChannelsHaveTheirOwnNoise) {
	Dither d(2, 16), again(2, 16), other(2, 16, 0, false, 12345);
	const std::vector<double> silence(2 * 100000, 0.0);
	const std::vector<int32_t> out = reduce(d, silence, 2);
	EXPECT_EQ(out, reduce(again, silence, 2));
	EXPECT_NE(out, reduce(other, silence, 2));
	double both = 0, left = 0, right = 0;
	for (size_t i = 0; i < 100000; ++i) {
		both += (double)out[2 * i] * out[2 * i + 1];
		left += (double)out[2 * i] * out[2 * i];
		right += (double)out[2 * i + 1] * out[2 * i + 1];
	}
	EXPECT_LT(std::fabs(both) / std::sqrt(left * right), 0.02);
}

namespace {

// The power of what `out` adds to `x` (in steps) between `lo` and `hi` Hz, in dB: averaged over
// blocks of 4096 samples, each with a Hann window, every bin in the band summed.
double band_db(const std::vector<int32_t>& out, const std::vector<double>& x, double rate, double lo, double hi) {
	const size_t n = 4096;
	std::vector<double> window(n);
	for (size_t i = 0; i < n; ++i) window[i] = 0.5 - 0.5 * std::cos(kTau * (double)i / (double)n);
	const size_t first = (size_t)std::ceil(lo * n / rate), last = (size_t)std::floor(hi * n / rate);
	double power = 0;
	size_t blocks = 0;
	std::vector<double> e(n);
	for (size_t at = 0; at + n <= out.size(); at += n, ++blocks) {
		for (size_t i = 0; i < n; ++i) e[i] = ((double)out[at + i] - x[at + i] / kStep) * window[i];
		for (size_t k = first; k <= last; ++k) {
			double re = 0, im = 0;
			for (size_t i = 0; i < n; ++i) {
				re += e[i] * std::cos(kTau * (double)(k * i % n) / (double)n);
				im += e[i] * std::sin(kTau * (double)(k * i % n) / (double)n);
			}
			power += re * re + im * im;
		}
	}
	return 10.0 * std::log10(power / (double)blocks);
}

// Sets the shaping for one test and puts it back afterwards.
struct Shaping {
	bool was = noise_shaping();
	explicit Shaping(bool on) { set_noise_shaping(on); }
	~Shaping() { set_noise_shaping(was); }
};

}  // namespace

// Shaped, the hiss leaves the middle of the band for the top, by what the F-weighted filter of
// Lipshitz, Vanderkooy and Wannamaker says (dither.h): measured against plain dither of the same
// signal, band by band.
TEST(Dither, ShapedTheHissLiesWhereTheEarHearsLeast) {
	Shaping on(true);
	for (double rate : {44100.0, 48000.0}) {
		std::vector<double> x(4096 * 24);
		for (size_t i = 0; i < x.size(); ++i) x[i] = 0.01 * std::sin(kTau * 997.0 * (double)i / rate) + 0.3 * kStep;
		Dither plain(1, 16, (uint32_t)rate, false), shaped(1, 16, (uint32_t)rate);
		ASSERT_FALSE(plain.shaped());
		ASSERT_TRUE(shaped.shaped());
		const std::vector<int32_t> a = reduce(plain, x), b = reduce(shaped, x);
		const auto lower = [&](double lo, double hi) { return band_db(b, x, rate, lo, hi) - band_db(a, x, rate, lo, hi); };
		// What the filter's response says for each band (worked out from its coefficients).
		EXPECT_NEAR(lower(100, 400), -12.0, 1.0) << rate;
		EXPECT_NEAR(lower(1500, 2500), rate == 44100 ? -17.6 : -16.8, 1.5) << rate;
		EXPECT_NEAR(lower(3200, 3800), -24.5, 2.0) << rate;
		EXPECT_GT(lower(19000, 20000), 20.0) << rate;
	}
}

// Shaped, a level between two steps still comes out right on average, and a tone below the last bit
// survives at its level without harmonics.
TEST(Dither, ShapedTheAverageAndTheQuietToneStay) {
	Shaping on(true);
	for (double steps : {0.0, 0.25, 0.77, -2000.9}) {
		Dither d(1, 16, 44100);
		const std::vector<int32_t> out = reduce(d, std::vector<double>(400000, steps * kStep));
		double sum = 0;
		for (int32_t v : out) sum += v;
		EXPECT_NEAR(sum / (double)out.size(), steps, 0.005) << steps;
	}
	const double rate = 44100, hz = 1000, amplitude = kStep / 3.0;
	std::vector<double> x(441000);
	for (size_t i = 0; i < x.size(); ++i) x[i] = amplitude * std::sin(kTau * hz * (double)i / rate);
	Dither d(1, 16, 44100);
	const std::vector<int32_t> out = reduce(d, x);
	const double expected = 20.0 * std::log10(amplitude);
	EXPECT_NEAR(tone_db(out, hz, rate), expected, 0.3);
	EXPECT_LT(tone_db(out, 2 * hz, rate), expected - 30);
	EXPECT_LT(tone_db(out, 3 * hz, rate), expected - 30);
}

// Only at 16 bits and fewer, at 44.1 and 48 kHz, and while the setting says so: a change is taken
// at the next block. A dither made not to follow it never is.
TEST(Dither, ShapedOnlyWhereItCan) {
	Shaping on(true);
	EXPECT_TRUE(Dither(2, 16, 44100).shaped());
	EXPECT_TRUE(Dither(2, 8, 48000).shaped());
	EXPECT_FALSE(Dither(2, 24, 44100).shaped());
	EXPECT_FALSE(Dither(2, 16, 96000).shaped());
	EXPECT_FALSE(Dither(2, 16, 0).shaped());
	EXPECT_FALSE(Dither(2, 16, 44100, false).shaped());
	// Both draw the same noise, two numbers a sample: switched off, the shaped one gives what the
	// plain one gives from that sample on.
	Dither d(1, 16, 44100), plain(1, 16, 44100, false);
	const std::vector<double> silence(20000, 0.0);
	const std::vector<int32_t> before = reduce(d, silence), plain_before = reduce(plain, silence);
	EXPECT_NE(before, plain_before);
	set_noise_shaping(false);
	EXPECT_FALSE(d.shaped());
	EXPECT_EQ(reduce(d, silence), reduce(plain, silence));
	set_noise_shaping(true);
	EXPECT_NE(reduce(d, silence), reduce(plain, silence));
}

// What a clipped sample's error would feed back is held, so a shaped dither driven past full
// scale comes back to its plain hiss at once instead of running away.
TEST(Dither, ShapedComesBackFromClipping) {
	Shaping on(true);
	Dither d(1, 16, 44100);
	std::vector<double> x(4000, 0.0);
	for (size_t i = 0; i < 1000; ++i) x[i] = (i / 50) % 2 ? -1.6 : 1.6;
	const std::vector<int32_t> out = reduce(d, x);
	EXPECT_GE(d.clipped(), 900u);
	int32_t most = 0;
	for (size_t i = 1100; i < out.size(); ++i) most = std::max(most, std::abs(out[i]));
	EXPECT_LE(most, 40);      // the shaped hiss of silence: some 22 steps at the very most, as a rule a few
	// Music that peaks a step below full scale is not counted as clipped, though the hiss on it is.
	Dither loud(1, 16, 44100);
	std::vector<double> peaks(44100);
	for (size_t i = 0; i < peaks.size(); ++i) peaks[i] = (32766.0 / 32768.0) * std::sin(kTau * 1000.0 * (double)i / 44100.0);
	reduce(loud, peaks);
	EXPECT_EQ(loud.clipped(), 0u);
}
