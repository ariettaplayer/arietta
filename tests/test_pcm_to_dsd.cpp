// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// PCM to DSD: what the modulator's rule promises (dsd_modulator.h), measured on the bits it
// makes, and the whole converter: level, timing, length, the ceiling.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "engine/dsd_modulator.h"
#include "engine/dsd_to_pcm.h"
#include "engine/fft.h"
#include "engine/pcm_to_dsd.h"
#include "engine/processor.h"

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDsd64 = 2822400.0;

double bit_at(const std::vector<uint8_t>& bytes, size_t i, size_t channels = 1, size_t channel = 0) {
	return (bytes[(i / 8) * channels + channel] >> (7 - i % 8)) & 1 ? 1.0 : -1.0;
}

// What is in a stretch of bits: the level of a tone (dB against "every bit up", and its phase),
// and everything else between two frequencies, by a transform over 2^20 samples.
struct Heard {
	double tone_db = -300, phase = 0, rest_db = -300, highest_db = -300;
	double stands_out_db = 0;          // the most a bin stands above the median of the 101 around it
};
Heard listen(const std::vector<uint8_t>& bytes, size_t from, double rate, double tone_hz, double low_hz, double high_hz, size_t channels = 1, size_t channel = 0) {
	const size_t n = 1 << 20;
	std::vector<double> x(n);
	for (size_t i = 0; i < n; ++i) x[i] = bit_at(bytes, from + i, channels, channel) * (0.5 - 0.5 * std::cos(2 * kPi * (double)i / (double)n));
	RealFft fft(n);
	std::vector<double> sp(2 * fft.bins());
	fft.forward(x.data(), sp.data());
	const auto power = [&](size_t bin) { return (sp[2 * bin] * sp[2 * bin] + sp[2 * bin + 1] * sp[2 * bin + 1]) / ((double)n * (double)n / 16.0) / 1.5; };
	const size_t k = (size_t)std::llround(tone_hz * (double)n / rate);
	Heard h;
	double tone = 0, rest = 0, highest = 0;
	std::vector<double> bins;
	for (size_t bin = std::max<size_t>(3, (size_t)(low_hz * (double)n / rate)); bin <= (size_t)(high_hz * (double)n / rate); ++bin) {
		if (tone_hz > 0 && bin + 3 >= k && bin <= k + 3) tone += power(bin);
		else {
			rest += power(bin);
			highest = std::max(highest, power(bin));
			bins.push_back(power(bin));
		}
	}
	// (Noise alone: some 11 dB, the most of seven thousand bins of it above their median.)
	for (size_t i = 50; i + 50 < bins.size(); ++i) {
		std::vector<double> near(bins.begin() + (ptrdiff_t)(i - 50), bins.begin() + (ptrdiff_t)(i + 51));
		std::nth_element(near.begin(), near.begin() + 50, near.end());
		h.stands_out_db = std::max(h.stands_out_db, 10 * std::log10(bins[i] / std::max(near[50], 1e-300)));
	}
	h.tone_db = 10 * std::log10(std::max(tone, 1e-30));
	h.rest_db = 10 * std::log10(std::max(rest, 1e-30));
	h.highest_db = 10 * std::log10(std::max(highest, 1e-30));
	// The phase, plainly: against a sine that starts at the stretch's first sample.
	double c = 0, s = 0;
	for (size_t i = 0; i < n; ++i) {
		const double w = 2 * kPi * tone_hz * (double)(from + i) / rate;
		c += bit_at(bytes, from + i, channels, channel) * std::cos(w);
		s += bit_at(bytes, from + i, channels, channel) * std::sin(w);
	}
	h.phase = std::atan2(c, s);
	return h;
}

// A tone that makes a whole number of turns in 2^20 samples at the rate, near `hz`.
double whole_tone(double hz, double rate) { return std::round(hz * (double)(1 << 20) / rate) * rate / (double)(1 << 20); }

std::vector<uint8_t> modulated(const ModulatorDesign& d, const std::vector<double>& in, uint64_t* overloads = nullptr, bool look_ahead = false) {
	DsdModulator m(d, look_ahead);
	std::vector<uint8_t> out(in.size() / 8 + DsdModulator::kLookAhead / 8);
	size_t made = m.process(in.data(), in.size() / 8 * 8, out.data());
	if (overloads) *overloads = m.overloads();
	made += m.finish(out.data() + made);
	out.resize(made);
	return out;
}

// The rule of the modulator that looks ahead, and what the converter gives it at DSD128.
ModulatorDesign ahead_design(double rate = kDsd64, double band = 20000) { return ModulatorDesign::make(8, rate, band, PcmToDsd::kLookAheadGain); }

std::vector<double> tone(double amplitude, double hz, double rate, size_t count, double offset = 0) {
	std::vector<double> x(count);
	for (size_t i = 0; i < count; ++i) x[i] = offset + amplitude * std::sin(2 * kPi * hz * (double)i / rate);
	return x;
}

constexpr size_t kLead = 1 << 16;                    // samples left out before listening
constexpr size_t kStretch = (1 << 20) + kLead;

AudioFormat pcm_format(uint32_t rate, uint32_t channels) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	return f;
}

}  // namespace

TEST(Modulator, TheRuleIsWhatItSays) {
	for (const unsigned order : {5u, 7u}) {
		const ModulatorDesign d = ModulatorDesign::make(order, kDsd64, 20000, 1.3);
		ASSERT_TRUE(d.valid());
		ASSERT_EQ(d.b.size(), order + 1);
		ASSERT_EQ(d.a.size(), order + 1);
		EXPECT_EQ(d.b[0], 1.0);
		EXPECT_EQ(d.a[0], 1.0);
		// The error is raised by no more than asked for, anywhere, and by nearly that much far above the band.
		double most = -300;
		for (double hz = 0; hz <= kDsd64 / 2; hz += 1000) most = std::max(most, d.noise_db(hz));
		EXPECT_NEAR(most, 20 * std::log10(1.3), 0.02) << order;
		// It is nearly gone all over the band, and gone altogether at `order` frequencies in it:
		// the roots of the Legendre polynomial of that degree times the band's edge (for 5: 0, 0.5385, 0.9062).
		for (double hz = 0; hz <= 20000; hz += 250) EXPECT_LT(d.noise_db(hz), order == 7 ? -80.0 : -65.0) << order << " at " << hz;
		// (As far as numbers of sixteen digits can say "gone": the rule is kept as a polynomial.)
		EXPECT_LT(d.noise_db(0), -140.0) << order;
		if (order == 5) {
			EXPECT_LT(d.noise_db(0.5384693101 * 20000), -140.0);
			EXPECT_LT(d.noise_db(0.9061798459 * 20000), -140.0);
			EXPECT_GT(d.noise_db(0.75 * 20000), -110.0);                 // between two of them it comes up a little
		}
		// Above the band it comes up: that is where the noise goes.
		EXPECT_GT(d.noise_db(100000), -6.0) << order;
	}
	EXPECT_FALSE(ModulatorDesign::make(0, kDsd64).valid());
	EXPECT_FALSE(ModulatorDesign::make(9, kDsd64).valid());
	EXPECT_FALSE(ModulatorDesign::make(7, kDsd64, 20000, 1.0).valid());
	EXPECT_FALSE(ModulatorDesign::make(7, kDsd64, 900000).valid());
}

TEST(Modulator, KeepsItsNoiseOutOfTheAudioBand) {
	const ModulatorDesign d = ModulatorDesign::make(7, kDsd64, 20000, 1.3);
	const double hz = whole_tone(5000, kDsd64);
	for (const double amplitude : {0.001, 0.25, 0.5, 0.7}) {
		uint64_t overloads = 0;
		const std::vector<uint8_t> bits = modulated(d, tone(amplitude, hz, kDsd64, kStretch), &overloads);
		const Heard h = listen(bits, kLead, kDsd64, hz, 0, 20000);
		// The tone is in the bits at its own level, and what else is in the band is, all told,
		// 124 dB below a tone at "every bit up" (118 dB below one at the reference level of DSD).
		// (The dither at the quantiser costs some 2 dB of that at DSD64 below its level of 0.5; see
		// SilenceStaysSilence for what it buys.)
		EXPECT_NEAR(h.tone_db, 20 * std::log10(amplitude), 0.01) << amplitude;
		EXPECT_LT(h.rest_db, -124.0) << amplitude;
		EXPECT_LT(h.highest_db, -140.0) << amplitude;           // and no single tone stands out of it
		EXPECT_EQ(overloads, 0u) << amplitude;
	}
	// The simpler rule: less quiet, still far below what a recording holds.
	const ModulatorDesign five = ModulatorDesign::make(5, kDsd64, 20000, 1.3);
	const Heard h5 = listen(modulated(five, tone(0.5, hz, kDsd64, kStretch)), kLead, kDsd64, hz, 0, 20000);
	EXPECT_NEAR(h5.tone_db, -6.02, 0.01);
	EXPECT_LT(h5.rest_db, -108.0);
	// Where the noise went: above the band, as much as there has to be (the bits are all at full level).
	const Heard above = listen(modulated(d, tone(0.5, hz, kDsd64, kStretch)), kLead, kDsd64, 0, 100000, kDsd64 / 2);
	// All the power of the bits but the tone's (bits have a power of 1, a tone at 0.5 has an eighth
	// of that; the scale here is one on which a tone at full level reads 0 dB, which has a power of a half).
	EXPECT_NEAR(above.rest_db, 10 * std::log10((1.0 - 0.125) / 0.5), 0.2);
}

TEST(Modulator, SilenceStaysSilence) {
	const ModulatorDesign d = ModulatorDesign::make(7, kDsd64, 20000, 1.3);
	// Nothing in, and steady levels so small that they are nearly nothing (a PCM file's offset of
	// -66 to -20 dBFS): no tone of the modulator's own making appears in the band. Without dither
	// at its quantiser, such a level made a line at offset times the rate, up to -118 dB and 40 dB
	// and more above the noise around it, and the noise in the band rose to -116 dB. The same holds
	// for the one that looks ahead (without its dither, lines up to 31 dB above the noise around
	// them, though at -162 dB).
	for (const bool ahead : {false, true})
		for (const double offset : {0.0, 0.0003, 0.0007, 0.001, 0.0015, 0.002, 0.0025, 0.003, 0.0035, 0.0039, 0.005, 0.007, 0.01, 0.02, 0.05}) {
			const std::vector<uint8_t> bits = modulated(ahead ? ahead_design() : d, tone(0, 1000, kDsd64, kStretch, offset), nullptr, ahead);
			const Heard h = listen(bits, kLead, kDsd64, 0, 10, 20000);
			EXPECT_LT(h.rest_db, ahead ? -145.0 : -122.0) << offset << " " << ahead;
			EXPECT_LT(h.highest_db, ahead ? -158.0 : -135.0) << offset << " " << ahead;
			EXPECT_LT(h.stands_out_db, 20.0) << offset << " " << ahead;
			// As many bits up as down (and a few more up for a level a little above nothing).
			double sum = 0;
			for (size_t i = kLead; i < kStretch; ++i) sum += bit_at(bits, i);
			EXPECT_NEAR(sum / (double)(kStretch - kLead), offset, 1e-4) << offset << " " << ahead;
		}
}

TEST(Modulator, LookingAheadKeepsItsNoiseFurtherOutOfTheBand) {
	const double hz = whole_tone(5000, kDsd64);
	for (const double amplitude : {0.001, 0.25, 0.5, 0.7, 0.72}) {
		uint64_t overloads = 0;
		const std::vector<uint8_t> bits = modulated(ahead_design(), tone(amplitude, hz, kDsd64, kStretch), &overloads, true);
		const Heard h = listen(bits, kLead, kDsd64, hz, 0, 20000);
		// The plain modulator leaves -124 dB in the band; this one some 25 dB less, up to the ceiling.
		EXPECT_NEAR(h.tone_db, 20 * std::log10(amplitude), 0.01) << amplitude;
		EXPECT_LT(h.rest_db, -145.0) << amplitude;
		EXPECT_LT(h.highest_db, -160.0) << amplitude;
		EXPECT_EQ(overloads, 0u) << amplitude;
	}
	// The same rule without looking ahead does not hold at that level: it runs away (over a
	// thousand times here, 924 under Wine, whose sines differ in their last bits: where it runs
	// away is chaos).
	uint64_t overloads = 0;
	modulated(ahead_design(), tone(0.7, hz, kDsd64, kStretch), &overloads, false);
	EXPECT_GT(overloads, 100u);
	// At DSD128 the converter keeps its noise out of a band of 35 kHz: below 20 kHz 7 dB less than a
	// band of 40 kHz left (-154 dB here), and the stretch from 35 to 40 kHz still well below the music.
	const double rate = 2 * kDsd64, hz128 = whole_tone(5000, rate);
	const std::vector<uint8_t> bits = modulated(ahead_design(rate, 35000), tone(0.25, hz128, rate, kStretch), nullptr, true);
	EXPECT_LT(listen(bits, kLead, rate, hz128, 0, 20000).rest_db, -159.0);
	EXPECT_LT(listen(bits, kLead, rate, hz128, 0, 35000).rest_db, -155.0);
	EXPECT_LT(listen(bits, kLead, rate, hz128, 0, 40000).rest_db, -135.0);
}

TEST(Modulator, LookingAheadItsBitsComeLateAndWhole) {
	const ModulatorDesign d = ahead_design();
	const std::vector<double> in = tone(0.3, 1234, kDsd64, 80000);
	DsdModulator m(d, true);
	EXPECT_TRUE(m.looks_ahead());
	EXPECT_EQ(m.delay(), 64u);
	// 64 samples (8 bytes) are held back, and finish() gives them as if silence followed.
	std::vector<uint8_t> at_once(in.size() / 8);
	size_t made = m.process(in.data(), in.size(), at_once.data());
	EXPECT_EQ(made, in.size() / 8 - 8);
	made += m.finish(at_once.data() + made);
	EXPECT_EQ(made, in.size() / 8);
	// In pieces of any size (whole bytes), the same bits.
	std::vector<uint8_t> pieces(in.size() / 8);
	size_t at = 0, given = 0, turn = 0;
	const size_t sizes[] = {8, 64, 800, 16, 4000, 56};
	while (at < in.size()) {
		const size_t n = std::min(sizes[turn++ % 6], in.size() - at);
		given += m.process(in.data() + at, n, pieces.data() + given);
		at += n;
	}
	given += m.finish(pieces.data() + given);
	EXPECT_EQ(given, in.size() / 8);
	EXPECT_EQ(pieces, at_once);
	// The bits are where the samples were: what the plain modulator of the same rule makes of a
	// quiet tone (where it holds) is the same music, not 64 samples later.
	const std::vector<double> quiet = tone(0.2, whole_tone(3000, kDsd64), kDsd64, kStretch);
	const Heard a = listen(modulated(d, quiet, nullptr, true), kLead, kDsd64, whole_tone(3000, kDsd64), 0, 20000);
	const Heard b = listen(modulated(ModulatorDesign::make(7, kDsd64, 20000, 1.3), quiet), kLead, kDsd64, whole_tone(3000, kDsd64), 0, 20000);
	EXPECT_NEAR(a.phase, b.phase, 1e-4);
	EXPECT_NEAR(a.tone_db, b.tone_db, 0.01);
}

TEST(Modulator, StaysCleanUpToTheCeiling) {
	// Tones low, middle and at the top of the band, and steady levels of both signs, at the
	// ceiling the converter keeps (0.70), and the one that looks ahead a little above it: never
	// driven too hard.
	for (const bool ahead : {false, true}) {
		const ModulatorDesign d = ahead ? ahead_design() : ModulatorDesign::make(7, kDsd64, 20000, 1.3);
		const double top = ahead ? PcmToDsd::kCeiling + 0.02 : PcmToDsd::kCeiling;
		for (const double hz : {30.0, 1000.0, 19000.0}) {
			uint64_t overloads = 0;
			const std::vector<uint8_t> bits = modulated(d, tone(top, whole_tone(hz, kDsd64), kDsd64, kStretch), &overloads, ahead);
			EXPECT_EQ(overloads, 0u) << hz << " " << ahead;
			// (At 30 Hz a way that was held came to be the best now and then, with an error held at
			// 1.5, and left 16 dB more noise in the band.)
			if (ahead) EXPECT_LT(listen(bits, kLead, kDsd64, whole_tone(hz, kDsd64), 0, 20000).rest_db, -140.0) << hz;
		}
		const double small = whole_tone(1000, kDsd64);
		for (const double level : {top, -top}) {
			uint64_t overloads = 0;
			const std::vector<uint8_t> bits = modulated(d, tone(0.005, small, kDsd64, kStretch, level), &overloads, ahead);
			EXPECT_EQ(overloads, 0u) << level << " " << ahead;
			const Heard h = listen(bits, kLead, kDsd64, small, 10, 20000);
			EXPECT_LT(h.rest_db, ahead ? -140.0 : -120.0) << level << " " << ahead;
		}
	}
}

TEST(Modulator, DrivenTooHardItRecoversByItself) {
	for (const bool ahead : {false, true}) {
		const ModulatorDesign d = ahead ? ahead_design() : ModulatorDesign::make(7, kDsd64, 20000, 1.3);
		DsdModulator m(d, ahead);
		const double hz = whole_tone(1000, kDsd64);
		// Ten milliseconds far beyond what one bit can say, then music level.
		const size_t burst = (size_t)(kDsd64 / 100) / 8 * 8;
		std::vector<double> loud = tone(1.3, hz, kDsd64, burst);
		std::vector<uint8_t> out(burst / 8);
		m.process(loud.data(), burst, out.data());
		EXPECT_GT(m.overloads(), 1000u);
		const uint64_t during = m.overloads();
		// A millisecond later it is at work again as if nothing had been (the plain one at once).
		const size_t ms = (size_t)(kDsd64 / 1000) / 8 * 8;
		std::vector<double> after = tone(0.5, hz, kDsd64, ms + kStretch);
		std::vector<uint8_t> bits(after.size() / 8);
		// (The one that looks ahead gives the burst's last 8 bytes here first.)
		size_t made = m.process(after.data(), ms, bits.data());
		if (!ahead) EXPECT_EQ(m.overloads(), during);
		const uint64_t gathered = m.overloads();
		made += m.process(after.data() + ms, kStretch, bits.data() + made);
		EXPECT_EQ(made, after.size() / 8);
		EXPECT_EQ(m.overloads(), gathered) << ahead;
		const Heard h = listen(bits, ms + kLead, kDsd64, hz, 0, 20000);
		EXPECT_NEAR(h.tone_db, -6.02, 0.01) << ahead;
		EXPECT_LT(h.rest_db, ahead ? -140.0 : -125.0) << ahead;
		// Even in the burst the bits stayed bits of music: the tone is in them, as loud as bits can make it.
		const std::vector<uint8_t> all = modulated(d, tone(1.3, hz, kDsd64, kStretch), nullptr, ahead);
		EXPECT_GT(listen(all, kLead, kDsd64, hz, 0, 20000).tone_db, -3.0) << ahead;
	}
}

TEST(PcmToDsd, ATonesLevelTimingAndLength) {
	struct Case {
		uint32_t pcm, dsd;
		double band;
		bool ahead;
	};
	// Both modulators (the plain one keeps its noise out of 30 kHz at DSD128, the one that looks
	// ahead out of 35).
	for (const Case& c : {Case{44100, 2822400, 20000, false}, Case{48000, 2822400, 20000, false}, Case{96000, 2822400, 20000, false}, Case{192000, 5644800, 30000, false}, Case{176400, 2822400, 20000, false},
	                      Case{44100, 2822400, 20000, true}, Case{96000, 2822400, 20000, true}, Case{192000, 5644800, 35000, true}}) {
		PcmToDsd::Options options;
		options.look_ahead = c.ahead ? PcmToDsd::LookAhead::Always : PcmToDsd::LookAhead::Never;
		PcmToDsd converter(1, c.pcm, c.dsd, options);
		ASSERT_TRUE(converter.valid()) << c.pcm;
		EXPECT_EQ(converter.looks_ahead(), c.ahead);
		EXPECT_EQ(converter.band_hz(), c.band);
		EXPECT_NEAR(converter.pass_hz(), 0.907 * c.pcm / 2, c.pcm * 0.001);
		const double hz = whole_tone(1000, c.dsd);
		const size_t frames = (size_t)(c.pcm * 0.8);
		std::vector<double> in(frames);
		for (size_t i = 0; i < frames; ++i) in[i] = 0.5 * std::sin(2 * kPi * hz * (double)i / c.pcm);
		std::vector<uint8_t> bits;
		// In pieces of odd sizes, as a player gives them.
		size_t at = 0, turn = 0;
		const size_t pieces[] = {2205, 1, 4410, 333, 9999};
		while (at < frames) {
			const size_t n = std::min(pieces[turn++ % 5], frames - at);
			converter.process(in.data() + at, n, bits);
			at += n;
			EXPECT_EQ(converter.held(), (size_t)((uint64_t)at * c.dsd / c.pcm / 8) - bits.size());
		}
		converter.finish(bits);
		// As long as what went in, to the byte.
		EXPECT_EQ(bits.size(), (size_t)(((uint64_t)frames * c.dsd + c.pcm - 1) / c.pcm + 7) / 8) << c.pcm;
		EXPECT_EQ(converter.held(), 0u);
		// Full scale of PCM is the reference level of DSD: half of what a bit can carry. And the
		// tone is where it was in time (a 2.8 MHz sample is a third of a microsecond).
		const size_t from = (size_t)(c.dsd * 0.1);
		const Heard h = listen(bits, from, c.dsd, hz, 0, 20000);
		EXPECT_NEAR(h.tone_db, 20 * std::log10(0.25), 0.002) << c.pcm;
		EXPECT_NEAR(h.phase, 0.0, 2 * kPi * hz * 0.02 / c.dsd) << c.pcm;       // within a fiftieth of a sample
		// (DSD64 plain: the dither's 2 dB, see SilenceStaysSilence.)
		EXPECT_LT(h.rest_db, c.ahead ? (c.dsd > 2822400 ? -159.0 : -145.0) : c.dsd > 2822400 ? -140.0 : -124.0) << c.pcm << " " << c.ahead;
		if (c.dsd > 2822400) {
			// The plain modulator keeps the noise of DSD128 out of the band to 30 kHz, so its room goes
			// into the music's band (-146 dB to 20 kHz, and from there to 30 kHz) where a band of 40 kHz
			// left -130 dB; the one that looks ahead out of 35 kHz.
			EXPECT_LT(listen(bits, from, c.dsd, 0, 20000, c.band).rest_db, c.ahead ? -145.0 : -140.0) << c.pcm;
		}
		EXPECT_EQ(converter.rounded_off(), 0u);
		EXPECT_EQ(converter.overloads(), 0u);
		// The same again gives the same again, bit for bit, however it is cut into pieces.
		std::vector<uint8_t> again;
		converter.process(in.data(), frames, again);
		converter.finish(again);
		EXPECT_EQ(again, bits) << c.pcm << " " << c.ahead;
	}
	// The first stage through the filters halfway between and apodizing: the tone as loud, in its
	// place (within what the delay's rounding to a whole sample of the doubled rate leaves).
	for (const ResampleFilter f : {ResampleFilter::SharpIntermediate, ResampleFilter::Apodizing}) {
		PcmToDsd::Options options;
		options.filter = f;
		options.look_ahead = PcmToDsd::LookAhead::Never;
		PcmToDsd converter(1, 44100, 2822400, options);
		ASSERT_TRUE(converter.valid());
		EXPECT_EQ(converter.intermediate_phase(), f == ResampleFilter::SharpIntermediate);
		EXPECT_EQ(converter.minimum_phase(), f == ResampleFilter::Apodizing);
		EXPECT_NEAR(converter.pass_hz(), (f == ResampleFilter::Apodizing ? 0.86 : 0.907) * 22050, 50);
		const double hz = whole_tone(1000, 2822400);
		const size_t frames = 44100 * 4 / 5;
		std::vector<double> in(frames);
		for (size_t i = 0; i < frames; ++i) in[i] = 0.5 * std::sin(2 * kPi * hz * (double)i / 44100);
		std::vector<uint8_t> bits;
		converter.process(in.data(), frames, bits);
		converter.finish(bits);
		EXPECT_EQ(bits.size(), (size_t)(((uint64_t)frames * 64 + 7) / 8));
		const Heard h = listen(bits, 282240, 2822400, hz, 0, 20000);
		EXPECT_NEAR(h.tone_db, 20 * std::log10(0.25), 0.002) << resample_filter_name(f);
		EXPECT_NEAR(h.phase, 0.0, 2 * kPi * hz / 88200) << resample_filter_name(f);
	}
	EXPECT_FALSE(PcmToDsd(2, 44100, 2822400 * 3).valid());
	EXPECT_FALSE(PcmToDsd(2, 44100, 3000000).valid());
	EXPECT_FALSE(PcmToDsd(2, 768000, 2822400).valid());          // a quarter of the DSD rate at most
	EXPECT_FALSE(PcmToDsd(0, 44100, 2822400).valid());
}

TEST(PcmToDsd, TheWholeBandComesThroughAlike) {
	const uint32_t pcm = 44100, dsd = 2822400;
	double levels[4];
	int i = 0;
	for (const double want : {100.0, 5000.0, 15000.0, 19500.0}) {
		PcmToDsd converter(1, pcm, dsd);
		const double hz = whole_tone(want, dsd);
		const size_t frames = (size_t)(pcm * 0.6);
		std::vector<double> in(frames);
		for (size_t k = 0; k < frames; ++k) in[k] = 0.5 * std::sin(2 * kPi * hz * (double)k / pcm);
		std::vector<uint8_t> bits;
		converter.process(in.data(), frames, bits);
		converter.finish(bits);
		levels[i++] = listen(bits, (size_t)(dsd * 0.1), dsd, hz, 0, 21000).tone_db;
	}
	for (int k = 0; k < 4; ++k) EXPECT_NEAR(levels[k], 20 * std::log10(0.25), 0.003) << k;
}

TEST(PcmToDsd, BackThroughOurOwnConverterItIsTheSameMusic) {
	// Five tones at once, different in the two channels, to DSD and back to PCM with Arietta's
	// converter for the other way: each tone comes back at its level (6.02 dB lower: PCM full
	// scale is half of what DSD carries), and nothing else comes back with them.
	const uint32_t pcm = 44100, dsd = 2822400;
	const double tones[5] = {110, 997, 4001, 9973, 17011};
	const double levels[2][5] = {{0.2, 0.15, 0.1, 0.08, 0.05}, {0.05, 0.1, 0.2, 0.03, 0.12}};
	const size_t frames = pcm * 2;
	std::vector<double> in(frames * 2);
	for (size_t i = 0; i < frames; ++i)
		for (int ch = 0; ch < 2; ++ch) {
			double v = 0;
			for (int k = 0; k < 5; ++k) v += levels[ch][k] * std::sin(2 * kPi * tones[k] * (double)i / pcm + k);
			in[2 * i + ch] = v;
		}
	PcmToDsd converter(2, pcm, dsd);
	std::vector<uint8_t> bits;
	converter.process(in.data(), frames, bits);
	converter.finish(bits);
	ASSERT_EQ(bits.size(), (size_t)dsd / 8 * 2 * 2);
	DsdToPcm back(2, dsd, DsdToPcm::Options{});
	ASSERT_TRUE(back.valid());
	std::vector<float> out;
	back.process(bits.data(), bits.size(), out);
	back.finish(out);
	const uint32_t rate = back.out_rate();
	ASSERT_EQ(out.size(), (size_t)rate * 2 * 2);
	// One second from the middle: every tone makes a whole number of turns in it.
	const size_t from = rate / 2, count = rate;
	for (int ch = 0; ch < 2; ++ch) {
		std::vector<double> rest(count);
		for (size_t i = 0; i < count; ++i) rest[i] = out[2 * (from + i) + ch];
		for (int k = 0; k < 5; ++k) {
			double c = 0, s = 0;
			for (size_t i = 0; i < count; ++i) {
				const double w = 2 * kPi * tones[k] * (double)(from + i) / rate;
				c += out[2 * (from + i) + ch] * std::cos(w);
				s += out[2 * (from + i) + ch] * std::sin(w);
			}
			c *= 2.0 / count;
			s *= 2.0 / count;
			EXPECT_NEAR(20 * std::log10(std::hypot(c, s) / levels[ch][k]), -6.0206, 0.002) << "channel " << ch << ", " << tones[k] << " Hz";
			for (size_t i = 0; i < count; ++i) {
				const double w = 2 * kPi * tones[k] * (double)(from + i) / rate;
				rest[i] -= c * std::cos(w) + s * std::sin(w);
			}
		}
		// What is left with the tones taken out, in the audio band (by a transform; the PCM also
		// holds what DSD always has above it).
		const size_t n = 1 << 16;
		std::vector<double> x(n);
		for (size_t i = 0; i < n; ++i) x[i] = rest[i] * (0.5 - 0.5 * std::cos(2 * kPi * (double)i / (double)n));
		RealFft fft(n);
		std::vector<double> sp(2 * fft.bins());
		fft.forward(x.data(), sp.data());
		double left = 0;
		for (size_t bin = 2; bin <= (size_t)(20000.0 * n / rate); ++bin) left += (sp[2 * bin] * sp[2 * bin] + sp[2 * bin + 1] * sp[2 * bin + 1]) / ((double)n * (double)n / 16.0) / 1.5;
		EXPECT_LT(10 * std::log10(left), -118.0) << "channel " << ch;
	}
	EXPECT_EQ(converter.overloads(), 0u);
	EXPECT_EQ(converter.rounded_off(), 0u);
}

TEST(PcmToDsd, WhatIsTooLoudIsRoundedOffNotBroken) {
	const uint32_t pcm = 44100, dsd = 2822400;
	const double hz = whole_tone(1000, dsd);
	const auto run = [&](double amplitude, uint64_t& rounded, uint64_t& overloads) {
		PcmToDsd converter(1, pcm, dsd);
		const size_t frames = (size_t)(pcm * 0.6);
		std::vector<double> in(frames);
		// (Faded out at its end: a tone cut off in mid-swing overshoots there, which is not what is asked here.)
		for (size_t k = 0; k < frames; ++k) in[k] = amplitude * std::sin(2 * kPi * hz * (double)k / pcm) * std::min(1.0, (double)(frames - k) / 2000.0);
		std::vector<uint8_t> bits;
		converter.process(in.data(), frames, bits);
		converter.finish(bits);
		rounded = converter.rounded_off();
		overloads = converter.overloads();
		return listen(bits, (size_t)(dsd * 0.1), dsd, hz, 0, 20000);
	};
	uint64_t rounded = 0, overloads = 0;
	// 1.6 dB above PCM full scale (peaks between the samples of a loud master get there): untouched.
	Heard h = run(1.2, rounded, overloads);
	EXPECT_EQ(rounded, 0u);
	EXPECT_EQ(overloads, 0u);
	EXPECT_NEAR(h.tone_db, 20 * std::log10(0.60), 0.002);
	EXPECT_LT(h.rest_db, -125.0);
	// Twice full scale: its tops are rounded off below the ceiling (a tone with flat tops is at
	// most 4/pi times as loud as they are high), and the modulator is never driven too hard.
	h = run(2.0, rounded, overloads);
	EXPECT_GT(rounded, 100000u);
	EXPECT_EQ(overloads, 0u);
	EXPECT_LT(h.tone_db, 20 * std::log10(PcmToDsd::kCeiling * 4 / kPi));
	EXPECT_GT(h.tone_db, 20 * std::log10(PcmToDsd::kKnee));
}

TEST(PcmToDsd, EveryChannelIsItsOwn) {
	const uint32_t pcm = 48000, dsd = 2822400;
	const size_t frames = pcm / 2;
	std::vector<std::vector<double>> channels(3, std::vector<double>(frames));
	for (size_t c = 0; c < 3; ++c)
		for (size_t i = 0; i < frames; ++i) channels[c][i] = 0.3 * std::sin(2 * kPi * (500.0 + 700.0 * (double)c) * (double)i / pcm);
	std::vector<double> together(frames * 3);
	for (size_t i = 0; i < frames; ++i)
		for (size_t c = 0; c < 3; ++c) together[3 * i + c] = channels[c][i];
	for (const auto ahead : {PcmToDsd::LookAhead::Never, PcmToDsd::LookAhead::Always}) {
		PcmToDsd::Options options;
		options.look_ahead = ahead;
		PcmToDsd three(3, pcm, dsd, options);
		std::vector<uint8_t> bits;
		for (size_t at = 0; at < frames; at += 2400) three.process(together.data() + 3 * at, std::min<size_t>(2400, frames - at), bits);
		three.finish(bits);
		// Each channel of three is bit for bit what it is when converted alone.
		for (size_t c = 0; c < 3; ++c) {
			PcmToDsd one(1, pcm, dsd, options);
			std::vector<uint8_t> alone;
			one.process(channels[c].data(), frames, alone);
			one.finish(alone);
			ASSERT_EQ(alone.size() * 3, bits.size());
			bool same = true;
			for (size_t i = 0; i < alone.size() && same; ++i) same = alone[i] == bits[3 * i + c];
			EXPECT_TRUE(same) << "channel " << c;
		}
	}
}

TEST(PcmToDsd, TheStage) {
	const auto stage = make_pcm_to_dsd(pcm_format(44100, 2), 2822400);
	ASSERT_TRUE(stage);
	EXPECT_EQ(stage->output_format().kind, SampleKind::DSD);
	EXPECT_EQ(stage->output_format().rate, 2822400u);
	EXPECT_EQ(stage->output_format().channels, 2u);
	// The modulator that looks ahead where this computer keeps up with it, else the plain one.
	EXPECT_EQ(stage->description(),
	          PcmToDsd::look_ahead_keeps_up(2822400, 2)
	              ? "44.1 kHz PCM made into DSD64 by Arietta (full scale at the DSD reference level, flat to 20.0 kHz, a modulator of order 8 that looks 64 samples ahead and keeps its noise out of the band below 20 kHz)"
	              : "44.1 kHz PCM made into DSD64 by Arietta (full scale at the DSD reference level, flat to 20.0 kHz, a modulator of order 7 that keeps its noise out of the band below 20 kHz)");
	EXPECT_EQ(make_pcm_to_dsd(pcm_format(44100, 2), 2822400, 7)->description(),
	          "44.1 kHz PCM made into DSD64 by Arietta (full scale at the DSD reference level, flat to 20.0 kHz, a modulator of order 7 that keeps its noise out of the band below 20 kHz)");
	// Not from DSD256 on: there the plain one leaves -161 dB below 20 kHz, and looking ahead would
	// take more than half a core for each channel.
	EXPECT_FALSE(PcmToDsd::look_ahead_keeps_up(4 * 2822400, 1));
	EXPECT_NE(make_pcm_to_dsd(pcm_format(96000, 2), 11289600)->description().find("a modulator of order 7 that keeps its noise out of the band below 50 kHz"), std::string::npos);
	EXPECT_NE(make_pcm_to_dsd(pcm_format(96000, 2), 11289600, 5)->description().find("96.0 kHz PCM made into DSD256 by Arietta"), std::string::npos);
	EXPECT_NE(make_pcm_to_dsd(pcm_format(96000, 2), 11289600, 5)->description().find("a modulator of order 5 that keeps its noise out of the band below 50 kHz"), std::string::npos);
	// 16-bit samples in, DSD bytes out: 64 bits for every sample, a byte per channel for every eight.
	std::vector<uint8_t> in(4410 * 4, 0), out;
	for (size_t i = 0; i < 4410; ++i) {
		const auto v = (int16_t)(20000 * std::sin(2 * kPi * 441.0 * (double)i / 44100));
		std::memcpy(in.data() + 4 * i, &v, 2);
		std::memcpy(in.data() + 4 * i + 2, &v, 2);
	}
	stage->process(in.data(), in.size(), out);
	EXPECT_EQ(stage->held_frames(), 4410u * 8 - out.size() / 2);
	stage->finish(out);
	EXPECT_EQ(out.size(), 4410u * 8 * 2);
	EXPECT_TRUE(stage->report().empty());
	EXPECT_FALSE(make_pcm_to_dsd(pcm_format(44100, 2), 1000000));
	EXPECT_FALSE(make_pcm_to_dsd(pcm_format(768000, 2), 2822400));
	AudioFormat dsd = pcm_format(2822400, 2);
	dsd.kind = SampleKind::DSD;
	EXPECT_FALSE(make_pcm_to_dsd(dsd, 2822400));
	// Too loud: said once, per track.
	std::vector<uint8_t> loud(44100 * 4);
	for (size_t i = 0; i < 44100; ++i) {
		const auto v = (int16_t)(i % 40 < 20 ? 32767 : -32768);     // a square wave at full scale: its corners overshoot between the samples
		std::memcpy(loud.data() + 4 * i, &v, 2);
		std::memcpy(loud.data() + 4 * i + 2, &v, 2);
	}
	out.clear();
	stage->process(loud.data(), loud.size(), out);
	stage->finish(out);
	EXPECT_EQ(stage->report().find("the modulator"), std::string::npos);
}
