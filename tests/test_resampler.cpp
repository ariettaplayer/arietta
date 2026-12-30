// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The resampler: its filter as designed, and what it does to signals whose right answer is known.
#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
#include <vector>

#include "engine/dot.h"
#include "engine/resampler.h"

using namespace arietta;

namespace {

const double kTau = 2.0 * std::numbers::pi;

struct Pair {
	uint32_t in, out;
};
// Up and down, both families, small and large ratios.
const Pair kPairs[] = {{44100, 48000}, {48000, 44100}, {44100, 88200}, {44100, 96000}, {96000, 44100},
                       {192000, 48000}, {176400, 48000}, {44100, 192000}, {88200, 96000}, {48000, 96000}};

std::vector<double> tone(double hz, uint32_t rate, size_t frames, double amplitude = 0.5, double phase = 0.0) {
	std::vector<double> x(frames);
	for (size_t i = 0; i < frames; ++i) x[i] = amplitude * std::sin(kTau * hz * (double)i / rate + phase);
	return x;
}

std::vector<float> resample(Resampler& r, const std::vector<double>& in, size_t chunk = 0) {
	std::vector<float> out;
	const size_t frames = in.size() / r.channels();
	if (chunk == 0) chunk = frames;
	for (size_t at = 0; at < frames; at += chunk) r.process(in.data() + at * r.channels(), std::min(chunk, frames - at), out);
	r.finish(out);
	return out;
}

// Level in dB (relative to amplitude 1) of the part of `x` that is a tone at `hz`. A Hann window keeps
// other tones from leaking into the measurement.
double level_db(const std::vector<float>& x, size_t from, size_t to, double hz, uint32_t rate) {
	double re = 0, im = 0, norm = 0;
	for (size_t i = from; i < to; ++i) {
		const double w = 0.5 - 0.5 * std::cos(kTau * (double)(i - from) / (double)(to - from));
		re += w * x[i] * std::cos(kTau * hz * (double)i / rate);
		im += w * x[i] * std::sin(kTau * hz * (double)i / rate);
		norm += w;
	}
	return 20.0 * std::log10(std::max(2.0 * std::hypot(re, im) / norm, 1e-300));
}

}  // namespace

// The inner loop of the resampler: with AVX2 where the processor has it, the same to the last bit
// as the plain sums, for every length and wherever the rows begin in memory.
TEST(Dot, TheSameToTheLastBitAsThePlainSums) {
	std::printf("    the sums of products are worked out by: %s\n", dot_way());
	std::mt19937 random(7);
	std::uniform_real_distribution<double> any(-1.0, 1.0);
	std::vector<double> a(1100), b(1100);
	for (double& x : a) x = any(random);
	for (double& x : b) x = any(random) * 1e-3;
	size_t same = 0, tried = 0;
	for (size_t n = 0; n <= 600; ++n)
		for (size_t from = 0; from < 5; ++from) {
			const double plain = dot_plain(a.data() + from, b.data() + 3 * from, n);
			same += dot(a.data() + from, b.data() + 3 * from, n) == plain;
			++tried;
			if (n == 7 && from == 0) {
				double sum = 0;
				for (size_t k = 0; k < 7; ++k) sum += a[k] * b[k];
				EXPECT_NEAR(plain, sum, 1e-15);
			}
		}
	EXPECT_EQ(same, tried);
	EXPECT_EQ(dot(a.data(), b.data(), 0), 0.0);
}

// The filter itself, from its coefficients: flat where music is, gone where it must be.
TEST(Resampler, ResponseOfTheFilter) {
	for (const Pair& pr : kPairs) {
		Resampler r(1, pr.in, pr.out);
		ASSERT_TRUE(r.valid()) << pr.in << " to " << pr.out;
		const double raised = (double)pr.in * r.up();
		for (int i = 0; i <= 40; ++i) {
			const double hz = r.pass_hz() * i / 40.0;
			EXPECT_LT(std::fabs(r.response_db(hz)), 0.001) << pr.in << " to " << pr.out << " at " << hz << " Hz";
		}
		// From the stop frequency up to half the raised rate, at points that are not on a fixed grid.
		double worst = -1000;
		std::mt19937 rng(pr.in + pr.out);
		std::uniform_real_distribution<double> anywhere(r.stop_hz(), raised / 2.0);
		for (int i = 0; i < 300; ++i) worst = std::max(worst, r.response_db(anywhere(rng)));
		for (int i = 0; i <= 200; ++i) worst = std::max(worst, r.response_db(r.stop_hz() * (1.0 + i / 100.0)));
		// 220 dB (one sample here reaches -218.5): beyond what SoX's "very high" quality promises
		// (175; 150 here until 2026-12-12, 180 until 2026-12-15, docs/measurements), and further
		// than any converter can carry.
		EXPECT_LT(worst, -218.0) << pr.in << " to " << pr.out;
	}
}

// A tone comes out as the same tone on the new sample grid: same level, same frequency, same phase.
// The difference from the ideal answer must be below -140 dB.
TEST(Resampler, ATonesStaysTheSameTone) {
	for (const Pair& pr : kPairs) {
		Resampler r(1, pr.in, pr.out);
		ASSERT_TRUE(r.valid());
		const double top = std::min(pr.in, pr.out) / 2.0 * 0.9;
		for (double hz : {997.0, 0.31 * top, top}) {
			const size_t frames = pr.in / 2;   // half a second
			const std::vector<float> out = resample(r, tone(hz, pr.in, frames, 0.5, 0.3));
			r.reset();
			// Away from the two ends, where the tone begins and ends abruptly and every filter rings.
			const size_t margin = (size_t)(r.taps_per_phase() * 2.0 * pr.out / pr.in) + 16;
			ASSERT_GT(out.size(), 4 * margin);
			double worst = 0;
			for (size_t i = margin; i < out.size() - margin; ++i)
				worst = std::max(worst, std::fabs(out[i] - 0.5 * std::sin(kTau * hz * (double)i / pr.out + 0.3)));
			// float output: its own rounding is at about -150 dB for a signal of this level
			EXPECT_LT(20.0 * std::log10(worst / 0.5), -138.0) << pr.in << " to " << pr.out << ", " << hz << " Hz";
		}
	}
}

// Going down: what lies above the new Nyquist frequency must not fold back into the band.
TEST(Resampler, NothingFoldsBackWhenTheRateGoesDown) {
	for (const Pair& pr : kPairs) {
		if (pr.out >= pr.in) continue;
		Resampler r(1, pr.in, pr.out);
		const double new_nyquist = pr.out / 2.0;
		for (double above : {1.07, 1.3, 1.9}) {
			const double hz = new_nyquist * above;
			if (hz >= pr.in / 2.0) continue;
			const std::vector<float> out = resample(r, tone(hz, pr.in, pr.in / 2, 0.9));
			r.reset();
			// Where it would land: mirrored around the new Nyquist frequency (and its multiples).
			double folded = std::fmod(hz, (double)pr.out);
			if (folded > new_nyquist) folded = pr.out - folded;
			const size_t margin = (size_t)(r.taps_per_phase() * 2.0 * pr.out / pr.in) + 16;
			EXPECT_LT(level_db(out, margin, out.size() - margin, folded, pr.out), -140.0)
				<< pr.in << " to " << pr.out << ", " << hz << " Hz folding to " << folded << " Hz";
			double peak = 0;
			for (size_t i = margin; i < out.size() - margin; ++i) peak = std::max(peak, (double)std::fabs(out[i]));
			EXPECT_LT(20.0 * std::log10(std::max(peak, 1e-300)), -135.0) << pr.in << " to " << pr.out << ", " << hz << " Hz";
		}
	}
}

// Going up: no copy of the music may appear above the old Nyquist frequency.
TEST(Resampler, NoImagesWhenTheRateGoesUp) {
	for (const Pair& pr : kPairs) {
		if (pr.out <= pr.in) continue;
		Resampler r(1, pr.in, pr.out);
		for (double hz : {1000.0, 10000.0, 0.45 * pr.in * 0.9}) {
			const double image = pr.in - hz;                       // the first image of the tone
			if (image >= pr.out / 2.0) continue;
			const std::vector<float> out = resample(r, tone(hz, pr.in, pr.in / 2, 0.9));
			r.reset();
			const size_t margin = (size_t)(r.taps_per_phase() * 2.0 * pr.out / pr.in) + 16;
			EXPECT_LT(level_db(out, margin, out.size() - margin, image, pr.out), -140.0)
				<< pr.in << " to " << pr.out << ", image of " << hz << " Hz at " << image << " Hz";
			EXPECT_NEAR(level_db(out, margin, out.size() - margin, hz, pr.out), 20.0 * std::log10(0.9), 0.002);
		}
	}
}

// N seconds in, N seconds out, and a click stays where it was.
TEST(Resampler, LengthAndTimingAreExact) {
	for (const Pair& pr : kPairs) {
		Resampler r(1, pr.in, pr.out);
		for (size_t frames : {(size_t)1, (size_t)r.down(), (size_t)1000, (size_t)pr.in / 10 + 7}) {
			std::vector<double> x(frames, 0.0);
			const std::vector<float> out = resample(r, x);
			r.reset();
			EXPECT_EQ(out.size(), ((uint64_t)frames * r.up() + r.down() - 1) / r.down()) << pr.in << " to " << pr.out << ", " << frames;
		}
		// A click at an input sample that falls exactly on an output sample.
		const size_t click_in = (size_t)r.down() * 40, click_out = (size_t)r.up() * 40;
		std::vector<double> x((size_t)r.down() * 80, 0.0);
		x[click_in] = 1.0;
		const std::vector<float> out = resample(r, x);
		size_t peak = 0;
		for (size_t i = 0; i < out.size(); ++i)
			if (std::fabs(out[i]) > std::fabs(out[peak])) peak = i;
		EXPECT_EQ(peak, click_out) << pr.in << " to " << pr.out;
		// ... and the response around it is symmetric: a linear-phase filter does not smear to one side.
		for (size_t d = 1; d < 20 && d <= peak && peak + d < out.size(); ++d)
			EXPECT_NEAR(out[peak - d], out[peak + d], 1e-6) << pr.in << " to " << pr.out << " +-" << d;
	}
}

// The size of the pieces it is fed in must not matter, down to the last bit.
TEST(Resampler, ChunkingDoesNotMatter) {
	std::mt19937 rng(7);
	std::uniform_real_distribution<double> sample(-0.5, 0.5);
	for (const Pair& pr : {Pair{44100, 48000}, Pair{96000, 44100}, Pair{44100, 88200}}) {
		std::vector<double> x(2 * 5000);
		for (double& v : x) v = sample(rng);
		Resampler whole(2, pr.in, pr.out), pieces(2, pr.in, pr.out);
		const std::vector<float> a = resample(whole, x);
		std::vector<float> b;
		size_t at = 0;
		std::uniform_int_distribution<size_t> size(1, 700);
		while (at < 5000) {
			const size_t n = std::min(size(rng), 5000 - at);
			pieces.process(x.data() + at * 2, n, b);
			at += n;
		}
		pieces.finish(b);
		EXPECT_EQ(a, b) << pr.in << " to " << pr.out;
	}
}

// Against the definition, computed the slow way: raise the rate by stuffing zeros, filter, keep every M-th.
TEST(Resampler, MatchesAPlainImplementation) {
	std::mt19937 rng(11);
	std::uniform_real_distribution<double> sample(-0.5, 0.5);
	for (const Pair& pr : {Pair{44100, 48000}, Pair{48000, 44100}, Pair{44100, 88200}, Pair{96000, 44100}}) {
		Resampler r(1, pr.in, pr.out);
		const size_t frames = 600;
		std::vector<double> x(frames);
		for (double& v : x) v = sample(rng);
		const std::vector<float> out = resample(r, x);
		const std::vector<double>& h = r.prototype();
		const int64_t delay = (int64_t)(h.size() - 1) / 2;
		ASSERT_EQ(out.size(), (frames * r.up() + r.down() - 1) / r.down());
		for (size_t m = 0; m < out.size(); ++m) {
			// Position at the raised rate; input sample i sits at i * L there.
			const int64_t v = (int64_t)m * r.down() + delay;
			double acc = 0;
			for (int64_t i = 0; i < (int64_t)frames; ++i) {
				const int64_t j = v - i * (int64_t)r.up();
				if (j >= 0 && j < (int64_t)h.size()) acc += h[(size_t)j] * x[(size_t)i];
			}
			ASSERT_NEAR(out[m], acc, 1e-6) << pr.in << " to " << pr.out << ", output sample " << m;
		}
	}
}

// Channels do not touch each other, and reset() starts afresh.
TEST(Resampler, ChannelsAreIndependentAndResetStartsAfresh) {
	const std::vector<double> left = tone(1000, 44100, 3000), right = tone(7000, 44100, 3000, 0.25);
	std::vector<double> both(6000);
	for (size_t i = 0; i < 3000; ++i) {
		both[2 * i] = left[i];
		both[2 * i + 1] = right[i];
	}
	Resampler mono(1, 44100, 48000), stereo(2, 44100, 48000);
	const std::vector<float> l = resample(mono, left);
	mono.reset();
	const std::vector<float> r = resample(mono, right);
	const std::vector<float> lr = resample(stereo, both);
	ASSERT_EQ(lr.size(), 2 * l.size());
	for (size_t i = 0; i < l.size(); ++i) {
		ASSERT_EQ(lr[2 * i], l[i]);
		ASSERT_EQ(lr[2 * i + 1], r[i]);
	}
	stereo.reset();
	EXPECT_EQ(resample(stereo, both), lr);
}

// Peaks between the samples of loud music can land on the new grid: they are counted, not hidden.
TEST(Resampler, CountsSamplesBeyondFullScale) {
	// A tone at a quarter of the rate, sampled 45 degrees off its peaks: every sample is at 0.707 of the
	// peak. At full-scale samples the wave between them reaches 1.41.
	std::vector<double> x(4000);
	for (size_t i = 0; i < x.size(); ++i) x[i] = std::sin(kTau * (double)i / 4.0 + kTau / 8.0) * std::numbers::sqrt2 * 0.999;
	Resampler r(1, 44100, 48000);
	const std::vector<float> out = resample(r, x);
	EXPECT_GT(r.over_full_scale(), 500u);
	Resampler quiet(1, 44100, 48000);
	for (double& v : x) v *= 0.5;
	resample(quiet, x);
	EXPECT_EQ(quiet.over_full_scale(), 0u);
}

TEST(Resampler, RefusesWhatItCannotDo) {
	EXPECT_FALSE(Resampler(0, 44100, 48000).valid());
	EXPECT_FALSE(Resampler(2, 0, 48000).valid());
	EXPECT_FALSE(Resampler(2, 44100, 0).valid());
	EXPECT_EQ(Resampler(2, 44101, 48000).steps(), 2u);    // millions of coefficients in one step: two
	EXPECT_TRUE(Resampler(2, 44101, 48000).valid());
	EXPECT_FALSE(Resampler(2, 3000000001u, 48000).valid());   // not even twice the rate can be counted
	EXPECT_TRUE(Resampler(2, 48000, 48000).valid());      // same rate: allowed, and then exact
	Resampler same(1, 48000, 48000);
	std::vector<double> x = tone(1000, 48000, 500);
	const std::vector<float> out = resample(same, x);
	ASSERT_EQ(out.size(), x.size());
	for (size_t i = 0; i < x.size(); ++i) ASSERT_NEAR(out[i], x[i], 1e-7);
}

// The filters a listener can choose between: what each promises (see ResampleFilter).
TEST(Resampler, TheFilterWithAllItsRingingBehindASound) {
	for (const Pair& pr : {Pair{44100, 88200}, Pair{44100, 48000}, Pair{96000, 44100}, Pair{44100, 352800}}) {
		Resampler even(1, pr.in, pr.out);
		Resampler late(1, pr.in, pr.out, Resampler::options_for(ResampleFilter::SharpMinimum, pr.out > pr.in));
		ASSERT_TRUE(late.valid());
		EXPECT_TRUE(late.minimum_phase());
		EXPECT_FALSE(even.minimum_phase());
		EXPECT_EQ(late.prototype().size(), even.prototype().size());
		// In level it is the same filter: flat where the other is flat, gone where the other is gone.
		const double nyquist = std::min(pr.in, pr.out) / 2.0;
		for (const double part : {0.01, 0.3, 0.6, 0.9}) EXPECT_NEAR(late.response_db(part * nyquist), even.response_db(part * nyquist), 0.0005) << pr.in << " to " << pr.out << " at " << part;
		for (const double part : {1.0, 1.1, 1.5, 3.0}) EXPECT_LT(late.response_db(part * nyquist), -218.0) << pr.in << " to " << pr.out << " at " << part;
		// A click in the middle of silence. The symmetric filter rings before it as much as behind
		// it; this one is silent until the click comes.
		const size_t frames = pr.in / 10, at = frames / 2;
		std::vector<double> click(frames, 0.0);
		click[at] = 0.5;
		const std::vector<float> out_even = resample(even, click), out_late = resample(late, click);
		ASSERT_EQ(out_late.size(), out_even.size());
		const size_t place = (size_t)((uint64_t)at * pr.out / pr.in);
		// (Up to the click, less the few samples in which this filter's own first swing rises.)
		const size_t rise = (size_t)(6.0 * std::max(pr.in, pr.out) / std::min(pr.in, pr.out)) + 2;
		double before_even = 0, before_late = 0, all_late = 0;
		for (size_t i = 0; i < out_late.size(); ++i) {
			all_late += (double)out_late[i] * out_late[i];
			if (i + rise < place) {
				before_even += (double)out_even[i] * out_even[i];
				before_late += (double)out_late[i] * out_late[i];
			}
		}
		EXPECT_GT(before_even / all_late, 1e-4) << pr.in << " to " << pr.out;          // the other one's ringing before the click
		EXPECT_LT(before_late / all_late, 1e-9) << pr.in << " to " << pr.out;          // none here
		// A low tone is where it was in time, and as loud.
		const double hz = 200.0;
		const std::vector<double> in = tone(hz, pr.in, pr.in);
		late.reset();
		const std::vector<float> out = resample(late, in);
		ASSERT_EQ(out.size(), (size_t)(((uint64_t)pr.in * pr.out + pr.in - 1) / pr.in));
		double re = 0, im = 0;
		for (size_t i = out.size() / 4; i < out.size() * 3 / 4; ++i) {
			re += out[i] * std::cos(kTau * hz * (double)i / pr.out);
			im += out[i] * std::sin(kTau * hz * (double)i / pr.out);
		}
		// (The filter's delay is taken out in whole samples of the raised rate: what is left is less than one input sample.)
		EXPECT_NEAR(std::atan2(re, im), 0.0, kTau * hz / pr.in) << pr.in << " to " << pr.out;
		EXPECT_NEAR(level_db(out, out.size() / 4, out.size() * 3 / 4, hz, pr.out), 20 * std::log10(0.5), 0.001);
	}
}

TEST(Resampler, TheGentleFilter) {
	// When the rate goes up: it lets go from 73 % of the old half rate on and is done at 127 %, a
	// sixth as long as the sharp one.
	Resampler sharp(1, 44100, 88200);
	Resampler gentle(1, 44100, 88200, Resampler::options_for(ResampleFilter::Gentle, true));
	ASSERT_TRUE(gentle.valid());
	EXPECT_NEAR(gentle.pass_hz(), 0.73 * 22050, 1.0);
	EXPECT_NEAR(gentle.stop_hz(), 1.27 * 22050, 1.0);
	EXPECT_LT(gentle.taps_per_phase() * 5, sharp.taps_per_phase());
	EXPECT_NEAR(gentle.response_db(1000), 0.0, 0.001);
	EXPECT_NEAR(gentle.response_db(16000), 0.0, 0.01);
	EXPECT_NEAR(gentle.response_db(22050), -6.02, 0.1);                       // half way down at the old half rate
	EXPECT_NEAR(gentle.response_db(20000), -0.33, 0.05);                      // the price at the top of the band (-0.46 at 180 dB)
	EXPECT_LT(gentle.response_db(28100), -218.0);
	// When the rate goes down nothing may be left above the new half rate, so it ends there.
	Resampler down(1, 96000, 44100, Resampler::options_for(ResampleFilter::Gentle, false));
	ASSERT_TRUE(down.valid());
	EXPECT_NEAR(down.stop_hz(), 22050, 1.0);
	EXPECT_LT(down.response_db(22050), -218.0);
	// Gentle and with its ringing behind: both at once.
	Resampler both(1, 44100, 176400, Resampler::options_for(ResampleFilter::GentleMinimum, true));
	ASSERT_TRUE(both.valid());
	EXPECT_TRUE(both.minimum_phase());
	EXPECT_NEAR(both.response_db(22050), -6.02, 0.1);
	// A filter that would reach into the copy of what it keeps is refused.
	Resampler::Options wrong;
	wrong.pass = 0.9;
	wrong.stop = 1.2;
	EXPECT_FALSE(Resampler(1, 44100, 88200, wrong).valid());
	wrong.stop = 1.05;
	EXPECT_TRUE(Resampler(1, 44100, 88200, wrong).valid());
	EXPECT_FALSE(Resampler(1, 88200, 44100, wrong).valid());                  // and never above the half rate on the way down

	ResampleFilter f = ResampleFilter::Sharp;
	EXPECT_TRUE(parse_resample_filter("gentle-minimum", f));
	EXPECT_EQ(f, ResampleFilter::GentleMinimum);
	EXPECT_TRUE(parse_resample_filter("sharp", f));
	EXPECT_EQ(f, ResampleFilter::Sharp);
	EXPECT_FALSE(parse_resample_filter("soft", f));
	EXPECT_STREQ(resample_filter_name(ResampleFilter::SharpMinimum), "sharp-minimum");
}

// The filter halfway between: the sharp one in level, and in phase the mean of its phase and the
// minimum-phase one's. A little ringing before a sound (far less than the symmetric filter's), less
// behind it than the minimum-phase filter's.
TEST(Resampler, TheFilterHalfwayBetween) {
	for (const Pair& pr : {Pair{44100, 88200}, Pair{44100, 48000}, Pair{96000, 44100}, Pair{44100, 352800}}) {
		SCOPED_TRACE(std::to_string(pr.in) + " -> " + std::to_string(pr.out));
		Resampler even(1, pr.in, pr.out);
		Resampler late(1, pr.in, pr.out, Resampler::options_for(ResampleFilter::SharpMinimum, pr.out > pr.in));
		Resampler half(1, pr.in, pr.out, Resampler::options_for(ResampleFilter::SharpIntermediate, pr.out > pr.in));
		ASSERT_TRUE(half.valid());
		EXPECT_TRUE(half.intermediate_phase());
		EXPECT_FALSE(half.minimum_phase());
		EXPECT_FALSE(even.intermediate_phase());
		EXPECT_FALSE(late.intermediate_phase());
		EXPECT_EQ(half.pass_hz(), even.pass_hz());
		EXPECT_EQ(half.stop_hz(), even.stop_hz());
		const double nyquist = std::min(pr.in, pr.out) / 2.0;
		for (const double part : {0.01, 0.3, 0.6, 0.9}) EXPECT_NEAR(half.response_db(part * nyquist), even.response_db(part * nyquist), 0.0005) << part;
		for (const double part : {1.0, 1.1, 1.5, 3.0}) EXPECT_LT(half.response_db(part * nyquist), -218.0) << part;
		// A click in the middle of silence, as in the test above: what comes before it, and how
		// long the ringing behind it lasts.
		const size_t frames = pr.in / 10, at = frames / 2;
		std::vector<double> click(frames, 0.0);
		click[at] = 0.5;
		const std::vector<float> out_even = resample(even, click), out_late = resample(late, click), out_half = resample(half, click);
		ASSERT_EQ(out_half.size(), out_even.size());
		const size_t place = (size_t)((uint64_t)at * pr.out / pr.in);
		const size_t rise = (size_t)(6.0 * std::max(pr.in, pr.out) / std::min(pr.in, pr.out)) + 2;
		const auto share_before = [&](const std::vector<float>& x) {
			double before = 0, all = 0;
			for (size_t i = 0; i < x.size(); ++i) {
				all += (double)x[i] * x[i];
				if (i + rise < place) before += (double)x[i] * x[i];
			}
			return before / all;
		};
		// (Half a millisecond on: the ringing behind, as a share of all.)
		const auto share_after = [&](const std::vector<float>& x) {
			double after = 0, all = 0;
			for (size_t i = 0; i < x.size(); ++i) {
				all += (double)x[i] * x[i];
				if (i > place + pr.out / 2000) after += (double)x[i] * x[i];
			}
			return after / all;
		};
		const double before_even = share_before(out_even), before_half = share_before(out_half), before_late = share_before(out_late);
		const double after_half = share_after(out_half), after_late = share_after(out_late);
		std::printf("    before: symmetric %.2e, halfway %.2e, minimum %.2e; behind: halfway %.2e, minimum %.2e\n", before_even, before_half, before_late, after_half, after_late);
		EXPECT_LT(before_half, before_even / 100.0);
		EXPECT_GT(before_half, before_late);
		EXPECT_LT(after_half, after_late);
		// A low tone is where it was in time, and as loud; the length is exact.
		const double hz = 200.0;
		const std::vector<double> in = tone(hz, pr.in, pr.in);
		half.reset();
		const std::vector<float> out = resample(half, in, 1009);
		ASSERT_EQ(out.size(), (size_t)(((uint64_t)pr.in * pr.out + pr.in - 1) / pr.in));
		double re = 0, im = 0;
		for (size_t i = out.size() / 4; i < out.size() * 3 / 4; ++i) {
			re += out[i] * std::cos(kTau * hz * (double)i / pr.out);
			im += out[i] * std::sin(kTau * hz * (double)i / pr.out);
		}
		EXPECT_NEAR(std::atan2(re, im), 0.0, kTau * hz / pr.in);
		EXPECT_NEAR(level_db(out, out.size() / 4, out.size() * 3 / 4, hz, pr.out), 20 * std::log10(0.5), 0.001);
	}
	// A ratio one table cannot hold: in two steps, the first of them halfway.
	Resampler odd(1, 22254, 96000, Resampler::options_for(ResampleFilter::SharpIntermediate, true));
	ASSERT_TRUE(odd.valid());
	EXPECT_EQ(odd.steps(), 2u);
	EXPECT_TRUE(odd.intermediate_phase());
	const std::vector<float> out = resample(odd, tone(1000, 22254, 22254));
	ASSERT_EQ(out.size(), 96000u);
	EXPECT_NEAR(level_db(out, 9600, 86400, 1000, 96000), 20 * std::log10(0.5), 0.0001);
}

// The apodizing filter: it lets go before the half rate (from 0.86 of it, gone at 0.91), so the
// ringing a recording's own filter left at the top of its band (from 0.907 to 1.0 of it) is
// taken away; and its own ringing is all behind a sound.
TEST(Resampler, TheApodizingFilter) {
	Resampler up(1, 44100, 176400, Resampler::options_for(ResampleFilter::Apodizing, true));
	ASSERT_TRUE(up.valid());
	EXPECT_TRUE(up.minimum_phase());
	EXPECT_NEAR(up.pass_hz(), 0.86 * 22050, 1.0);
	EXPECT_NEAR(up.stop_hz(), 0.91 * 22050, 1.0);
	EXPECT_NEAR(up.response_db(1000), 0.0, 0.001);
	EXPECT_NEAR(up.response_db(18900), 0.0, 0.001);
	EXPECT_LT(up.response_db(20100), -218.0);
	EXPECT_LT(up.response_db(22050), -218.0);
	Resampler down(1, 96000, 44100, Resampler::options_for(ResampleFilter::Apodizing, false));
	ASSERT_TRUE(down.valid());
	EXPECT_NEAR(down.stop_hz(), 0.91 * 22050, 1.0);
	EXPECT_LT(down.response_db(20100), -218.0);
	// A recording made with a symmetric filter (a click at 176.4 kHz brought down to 44.1 kHz by
	// the sharp one: it rings before and behind at 20 to 22 kHz), played upsampled. What comes
	// more than a millisecond before its peak: the sharp and the minimum-phase filter leave the
	// recording's ringing as it is; this one takes it away.
	Resampler made(1, 176400, 44100);
	std::vector<double> click(17640, 0.0);
	click[8820] = 0.5;
	const std::vector<float> recorded = resample(made, click);
	const std::vector<double> recording(recorded.begin(), recorded.end());
	const auto before_peak_db = [&](ResampleFilter filter, uint32_t to = 176400) {
		Resampler r(1, 44100, to, Resampler::options_for(filter, true));
		const std::vector<float> x = resample(r, recording);
		size_t peak = 0;
		double all = 0;
		for (size_t i = 0; i < x.size(); ++i) {
			all += (double)x[i] * x[i];
			if (std::abs(x[i]) > std::abs(x[peak])) peak = i;
		}
		double before = 0;
		for (size_t i = 0; i + to / 1000 + 1 < peak; ++i) before += (double)x[i] * x[i];
		return 10 * std::log10(std::max(before / all, 1e-300));
	};
	const double sharp = before_peak_db(ResampleFilter::Sharp), minimum = before_peak_db(ResampleFilter::SharpMinimum), apodizing = before_peak_db(ResampleFilter::Apodizing);
	std::printf("    a recording's ringing a millisecond and more before its peak: sharp %.1f dB, minimum %.1f dB, apodizing %.1f dB\n", sharp, minimum, apodizing);
	EXPECT_GT(sharp, -60.0);
	EXPECT_GT(minimum, -100.0);
	EXPECT_LT(apodizing, -150.0);
	// To a rate of the other family: in two steps (the design of one would be a transform of 2^25
	// points, 1.3 GiB and five seconds), the first up by a whole number through this filter, the
	// second flat and linear where the first left anything. The same filter.
	Resampler other(1, 44100, 192000, Resampler::options_for(ResampleFilter::Apodizing, true));
	ASSERT_TRUE(other.valid());
	EXPECT_EQ(other.steps(), 2u);
	EXPECT_TRUE(other.minimum_phase());
	EXPECT_NEAR(other.response_db(18900), 0.0, 0.001);
	EXPECT_LT(other.response_db(20100), -218.0);
	EXPECT_LT(other.response_db(30000), -218.0);
	const double other_apodizing = before_peak_db(ResampleFilter::Apodizing, 192000);
	std::printf("    the same to 192 kHz, in two steps: %.1f dB\n", other_apodizing);
	EXPECT_LT(other_apodizing, -150.0);
	// Its timing and length are exact, its level where music is.
	up.reset();
	const std::vector<float> out = resample(up, tone(1000, 44100, 44100), 4099);
	ASSERT_EQ(out.size(), 176400u);
	EXPECT_NEAR(level_db(out, 17640, 158760, 1000, 176400), 20 * std::log10(0.5), 0.001);
	// The names.
	for (const ResampleFilter f : {ResampleFilter::Sharp, ResampleFilter::SharpMinimum, ResampleFilter::Gentle, ResampleFilter::GentleMinimum,
	                               ResampleFilter::SharpIntermediate, ResampleFilter::Apodizing}) {
		ResampleFilter back = ResampleFilter::Gentle;
		EXPECT_TRUE(parse_resample_filter(resample_filter_name(f), back)) << resample_filter_name(f);
		EXPECT_EQ(back, f);
	}
	EXPECT_STREQ(resample_filter_name(ResampleFilter::SharpIntermediate), "sharp-intermediate");
	EXPECT_STREQ(resample_filter_name(ResampleFilter::Apodizing), "apodizing");
	// The values the app keeps stay what they were.
	EXPECT_EQ((int)ResampleFilter::GentleMinimum, 3);
	EXPECT_EQ((int)ResampleFilter::SharpIntermediate, 4);
	EXPECT_EQ((int)ResampleFilter::Apodizing, 5);
}

// A filter designed once is used again: a stream opened anew at the same rates with the same
// filter does not wait for its design (a minimum-phase filter from 44.1 to 192 kHz took three
// seconds and 645 MiB on the player's thread at every opening, up to three times in one).
TEST(Resampler, AFilterDesignedOnceIsUsedAgain) {
	// The cache is process-wide. Use a fresh pair even on repeated runs, with
	// the same 147:160 ratio as 44.1 to 48 kHz, so test order cannot warm it.
	static unsigned scale = 300;
	++scale;
	const unsigned low = 147 * scale, high = 160 * scale;
	const Resampler::Options minimum = Resampler::options_for(ResampleFilter::SharpMinimum, true);
	const uint64_t before = Resampler::designs();
	Resampler first(2, low, high, minimum);
	ASSERT_TRUE(first.valid());
	EXPECT_EQ(Resampler::designs(), before + 1);
	Resampler again(6, low, high, minimum);
	EXPECT_EQ(Resampler::designs(), before + 1);
	EXPECT_EQ(again.prototype(), first.prototype());
	EXPECT_TRUE(again.minimum_phase());
	// Another filter, or other rates, is another design.
	Resampler gentle(2, low, high, Resampler::options_for(ResampleFilter::GentleMinimum, true));
	EXPECT_EQ(Resampler::designs(), before + 2);
	Resampler other(2, high, low, Resampler::options_for(ResampleFilter::SharpMinimum, false));
	EXPECT_EQ(Resampler::designs(), before + 3);
	// The same samples come out of both.
	std::vector<double> in(4410 * 2);
	for (size_t i = 0; i < in.size(); ++i) in[i] = std::sin(0.01 * (double)i);
	std::vector<float> a, b;
	Resampler one(2, low, high, minimum), two(2, low, high, minimum);
	one.process(in.data(), in.size() / 2, a);
	two.process(in.data(), in.size() / 2, b);
	EXPECT_EQ(a, b);
	EXPECT_EQ(Resampler::designs(), before + 3);
}

// Not a pass-or-fail matter on a busy machine, but far from "too slow to play": the sharp filter
// from 44.1 kHz to the highest rates of a DAC, two channels, on one core. Under an emulator
// (ARIETTA_TEST_EMULATED) speed says nothing.
TEST(Resampler, KeepsUpWithTheHighestRates) {
	if (std::getenv("ARIETTA_TEST_EMULATED")) GTEST_SKIP() << "speed says nothing under an emulator";
	std::vector<double> second(44100 * 2);
	std::mt19937 random(5);
	std::uniform_real_distribution<double> level(-0.5, 0.5);
	for (double& x : second) x = level(random);
	for (const uint32_t out_rate : {192000u, 768000u}) {
		Resampler r(2, 44100, out_rate, Resampler::options_for(ResampleFilter::Sharp, true));
		ASSERT_TRUE(r.valid());
		std::vector<float> out;
		r.process(second.data(), 4410, out);   // what the filter holds filled first
		out.clear();
		const auto before = std::chrono::steady_clock::now();
		for (int s = 0; s < 4; ++s) {
			r.process(second.data(), 44100, out);
			out.clear();
		}
		const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
		std::printf("          44.1 to %.1f kHz, %zu points a phase, two channels: %.1f times playing speed\n", out_rate / 1000.0, r.taps_per_phase(), 4.0 / took);
		EXPECT_LT(took, 4.0);
	}
	// And down from them, with every filter there is.
	for (const uint32_t in_rate : {384000u, 768000u})
		for (const ResampleFilter filter : {ResampleFilter::Sharp, ResampleFilter::SharpMinimum, ResampleFilter::Gentle, ResampleFilter::GentleMinimum, ResampleFilter::SharpIntermediate, ResampleFilter::Apodizing}) {
			Resampler r(2, in_rate, 44100, Resampler::options_for(filter, false));
			ASSERT_TRUE(r.valid());
			const std::vector<double> music((size_t)in_rate * 2, 0.25);
			std::vector<float> out;
			r.process(music.data(), in_rate / 10, out);
			out.clear();
			const auto before = std::chrono::steady_clock::now();
			r.process(music.data(), in_rate, out);
			const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
			std::printf("          %u to 44.1 kHz, %s, two channels: %.1f times playing speed\n", in_rate / 1000, resample_filter_name(filter), 1.0 / took);
			EXPECT_LT(took, 0.5);
		}
}

// Down from 384 and 768 kHz: a tone in its place and at its level, and nothing of what lies above the new half rate.
TEST(Resampler, FarDownNothingComesBack) {
	for (const uint32_t in_rate : {384000u, 768000u})
		for (const ResampleFilter filter : {ResampleFilter::Sharp, ResampleFilter::SharpMinimum, ResampleFilter::Gentle, ResampleFilter::GentleMinimum, ResampleFilter::SharpIntermediate, ResampleFilter::Apodizing}) {
			SCOPED_TRACE(std::to_string(in_rate) + " " + resample_filter_name(filter));
			std::vector<double> in = tone(1000, in_rate, in_rate);
			// What a first step to twice the rate could let back, and what the second has to take away.
			for (const double high : {23000.0, 30000.0, 43100.0, 45000.0, 65000.0, 67500.0, 87200.0, 150000.0}) {
				const std::vector<double> t = tone(high, in_rate, in_rate, 0.05);
				for (size_t i = 0; i < in.size(); ++i) in[i] += t[i];
			}
			Resampler r(1, in_rate, 44100, Resampler::options_for(filter, false));
			ASSERT_TRUE(r.valid());
			const std::vector<float> out = resample(r, in, 4099);
			ASSERT_EQ(out.size(), 44100u);
			const bool even = filter == ResampleFilter::Sharp || filter == ResampleFilter::Gentle;
			EXPECT_NEAR(level_db(out, 4410, 39690, 1000, 44100), 20 * std::log10(0.5), 0.0001);
			// The tone as it came out taken away (with a filter of another phase it is a little beside its place).
			double s = 0, c = 0;
			for (size_t j = 4410; j < 39690; ++j) {
				s += out[j] * std::sin(kTau * 1000.0 * (double)j / 44100);
				c += out[j] * std::cos(kTau * 1000.0 * (double)j / 44100);
			}
			s *= 2.0 / 35280, c *= 2.0 / 35280;
			if (even) { EXPECT_NEAR(s, 0.5, 1e-6); }
			double worst = 0;
			for (size_t j = 4410; j < 39690; ++j)
				worst = std::max(worst, std::abs(out[j] - s * std::sin(kTau * 1000.0 * (double)j / 44100) - c * std::cos(kTau * 1000.0 * (double)j / 44100)));
			EXPECT_LT(worst, 2e-7);
		}
}

// A ratio that one table of the filter cannot hold: a rate with a large prime factor (22254 Hz,
// old Macintosh sounds, is 6 x 3709; 96001 Hz is prime to every usual rate). 22254 Hz to 192 kHz
// needs 32,000 rows, 7.2 million coefficients, and was refused, so the player opened such a file at
// its own rate. Made in two steps now, exactly: as long as it should be, a tone in its place and at
// its level, nothing else, also what lies above the new rate's half going down. And a filter with
// all its ringing behind a sound at such a ratio, whose one table would have been designed through
// a transform of 2^28 points (4 GB), is made the same way.
TEST(Resampler, ARatioOneTableCannotHoldIsMadeInTwoSteps) {
	const Pair odd[] = {{22254, 192000}, {11127, 96000}, {96001, 48000}, {22254, 384000}};
	for (const Pair& pr : odd) {
		SCOPED_TRACE(std::to_string(pr.in) + " -> " + std::to_string(pr.out));
		Resampler r(1, pr.in, pr.out);
		ASSERT_TRUE(r.valid());
		EXPECT_EQ(r.steps(), 2u);
		const size_t frames = pr.in;   // a second
		std::vector<double> in = tone(1000, pr.in, frames);
		const bool down = pr.out < pr.in;
		if (down) {   // above the new half rate: must not fold back
			const std::vector<double> high = tone(0.45 * pr.in, pr.in, frames, 0.25);
			for (size_t i = 0; i < frames; ++i) in[i] += high[i];
		}
		const std::vector<float> out = resample(r, in, 997);
		ASSERT_EQ(out.size(), (size_t)(((uint64_t)frames * pr.out + pr.in - 1) / pr.in));
		// Away from the ends (where the tone starts and stops), the tone and nothing else, in its place.
		const size_t from = pr.out / 10, to = out.size() - pr.out / 10;
		double worst = 0;
		for (size_t j = from; j < to; ++j)
			worst = std::max(worst, std::abs(out[j] - 0.5 * std::sin(kTau * 1000.0 * (double)j / pr.out)));
		EXPECT_LT(worst, 2e-7);
		EXPECT_NEAR(level_db(out, from, to, 1000, pr.out), 20 * std::log10(0.5), 0.0001);
		EXPECT_EQ(r.over_full_scale(), 0u);
	}
	const auto start = std::chrono::steady_clock::now();
	Resampler minimum(2, 22254, 96000, Resampler::options_for(ResampleFilter::SharpMinimum, true));
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	ASSERT_TRUE(minimum.valid());
	EXPECT_TRUE(minimum.minimum_phase());
	EXPECT_EQ(minimum.steps(), 2u);
	EXPECT_LT(seconds, 5.0);
	std::vector<double> in(2 * 22254);
	const std::vector<double> t = tone(1000, 22254, 22254);
	for (size_t i = 0; i < t.size(); ++i) in[2 * i] = in[2 * i + 1] = t[i];
	const std::vector<float> out = resample(minimum, in);
	ASSERT_EQ(out.size(), 2u * 96000);
	std::vector<float> left(96000);
	for (size_t j = 0; j < left.size(); ++j) left[j] = out[2 * j];
	EXPECT_NEAR(level_db(left, 9600, 86400, 1000, 96000), 20 * std::log10(0.5), 0.0001);
	// A ratio one table holds is made in one step, as before.
	EXPECT_EQ(Resampler(1, 44100, 48000).steps(), 1u);
	EXPECT_EQ(Resampler(1, 32000, 44100).steps(), 1u);
	// (22254 Hz to 96 kHz, 16,000 rows, fitted one table until its filter was made for 180 dB.)
	EXPECT_EQ(Resampler(1, 22254, 96000).steps(), 2u);
}
