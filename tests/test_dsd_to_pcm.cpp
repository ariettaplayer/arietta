// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The DSD to PCM converter: its filters by the numbers, and what comes out for known DSD signals.
#include <gtest/gtest.h>

#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <vector>

#include "engine/dsd_to_pcm.h"

using arietta::DsdConversion;
using arietta::DsdFilter;
using arietta::DsdToPcm;
using arietta::dsd_filter_from;
using arietta::dsd_filter_name;
using arietta::kDsdReferenceGainDb;

namespace {

const double kPi = std::numbers::pi;

// A second-order one-bit sigma-delta modulator: turns a signal in -1..1 into DSD bits. Good enough to
// make test signals; real recordings use better modulators.
struct Modulator {
	double i1 = 0, i2 = 0;
	int bit(double x) {
		const double y = i2 >= 0 ? 1.0 : -1.0;
		i1 += x - y;
		i2 += i1 - y;
		return y > 0 ? 1 : 0;
	}
};

// DSD bytes (interleaved) of one sine per channel. amplitude 0.5 is the SACD reference level.
std::vector<uint8_t> dsd_sines(const std::vector<double>& hz, double amplitude, uint32_t dsd_rate, double seconds) {
	const size_t channels = hz.size(), bytes = (size_t)(seconds * dsd_rate / 8);
	std::vector<Modulator> mod(channels);
	std::vector<uint8_t> out(bytes * channels);
	for (size_t n = 0; n < bytes; ++n)
		for (size_t c = 0; c < channels; ++c) {
			unsigned v = 0;
			for (int b = 0; b < 8; ++b) {
				const double t = (double)(n * 8 + b) / dsd_rate;
				v = (v << 1) | (unsigned)mod[c].bit(amplitude * std::sin(2 * kPi * hz[c] * t));
			}
			out[n * channels + c] = (uint8_t)v;
		}
	return out;
}

// Amplitude of the component at `hz` in one channel of interleaved PCM: a single-bin Fourier sum over
// a whole number of 10 ms spans, skipping the edges. With every test tone a multiple of 100 Hz, each
// tone fits the span a whole number of times and none of them shows up in another one's bin.
double tone_amplitude(const std::vector<float>& pcm, unsigned channels, unsigned channel, double hz, double rate) {
	const size_t frames = pcm.size() / channels, skip = frames / 8;
	size_t n = frames - 2 * skip;
	const size_t span = (size_t)(rate / 100);
	n -= n % span;
	std::complex<double> acc = 0;
	for (size_t i = 0; i < n; ++i) acc += (double)pcm[(skip + i) * channels + channel] * std::polar(1.0, -2 * kPi * hz * (double)i / rate);
	return 2.0 * std::abs(acc) / (double)n;
}

double db(double x) { return 20 * std::log10(std::max(x, 1e-300)); }

std::vector<float> convert(DsdToPcm& conv, const std::vector<uint8_t>& dsd, size_t chunk = 0) {
	std::vector<float> pcm;
	if (chunk == 0) {
		conv.process(dsd.data(), dsd.size(), pcm);
	} else {
		std::mt19937 rng(1);
		for (size_t at = 0; at < dsd.size();) {
			size_t n = (1 + rng() % chunk) * conv.channels();
			n = std::min(n, dsd.size() - at);
			conv.process(dsd.data() + at, n, pcm);
			at += n;
		}
	}
	conv.finish(pcm);
	return pcm;
}

}  // namespace

TEST(DsdToPcm, PicksRates) {
	EXPECT_EQ(DsdToPcm(2, 2822400, {}).out_rate(), 176400u);    // DSD64
	EXPECT_EQ(DsdToPcm(2, 5644800, {}).out_rate(), 176400u);    // DSD128
	EXPECT_EQ(DsdToPcm(2, 11289600, {}).out_rate(), 176400u);   // DSD256
	EXPECT_EQ(DsdToPcm(2, 3072000, {}).out_rate(), 192000u);    // DSD64 of the 48 kHz family
	DsdToPcm::Options o;
	o.out_rate = 88200;
	EXPECT_EQ(DsdToPcm(2, 2822400, o).out_rate(), 88200u);
	o.out_rate = 352800;   // would need no halving stage: not offered
	EXPECT_FALSE(DsdToPcm(2, 2822400, o).valid());
	o.out_rate = 96000;    // not the DSD rate divided by a power of two
	EXPECT_FALSE(DsdToPcm(2, 2822400, o).valid());
	EXPECT_FALSE(DsdToPcm(0, 2822400, {}).valid());
	EXPECT_FALSE(DsdToPcm(2, 0, {}).valid());
}

// The promises in the header, checked on the filters themselves.
TEST(DsdToPcm, FilterResponse) {
	for (uint32_t dsd_rate : {2822400u, 5644800u, 11289600u}) {
		DsdToPcm conv(2, dsd_rate, {});
		ASSERT_TRUE(conv.valid());
		const double gain = 0.0;
		// Flat through the audio band: within a thousandth of a dB up to 20 kHz.
		for (double hz = 0; hz <= 20000; hz += 250) EXPECT_NEAR(conv.response_db(hz), gain, 0.001) << hz << " Hz, DSD rate " << dsd_rate;
		EXPECT_NEAR(conv.response_db(conv.pass_hz()), gain, 0.01);
		// Nothing left from 60 kHz up to half the output rate (this is what you would otherwise get
		// as ultrasonic noise in the PCM) ...
		for (double hz = conv.stop_hz(); hz <= conv.out_rate() / 2.0; hz += 500) EXPECT_LT(conv.response_db(hz), -140) << hz << " Hz";
		// ... and nothing left of anything that would fold back onto 0..60 kHz: the bands within
		// 60 kHz of every multiple of the output rate, all the way up to half the DSD rate.
		double worst = -1000;
		for (double centre = conv.out_rate(); centre <= dsd_rate / 2.0; centre += conv.out_rate())
			for (double off = -conv.stop_hz(); off <= conv.stop_hz(); off += 1500) worst = std::max(worst, conv.response_db(centre + off));
		EXPECT_LT(worst, -140) << "DSD rate " << dsd_rate;
	}
}

// The listener's three filters, at every DSD rate: flat to where each says, nothing from where it
// says, and nothing that would fold back onto what is kept.
TEST(DsdToPcm, TheFiltersToChooseFrom) {
	struct Want {
		DsdFilter filter;
		double pass, stop;
	};
	for (const Want w : {Want{DsdFilter::Standard, 22000, 60000}, Want{DsdFilter::Steep, 20000, 24000}, Want{DsdFilter::Wide, 40000, 80000}})
		for (uint32_t dsd_rate : {2822400u, 5644800u, 11289600u}) {
			DsdConversion choice;
			choice.filter = w.filter;
			DsdToPcm conv(2, dsd_rate, DsdToPcm::Options::of(choice));
			ASSERT_TRUE(conv.valid());
			EXPECT_EQ(conv.pass_hz(), w.pass);
			EXPECT_EQ(conv.stop_hz(), w.stop);
			const std::string what = std::string(dsd_filter_name(w.filter)) + ", DSD rate " + std::to_string(dsd_rate);
			for (double hz = 0; hz <= w.pass; hz += 250) EXPECT_NEAR(conv.response_db(hz), 0.0, 0.01) << hz << " Hz, " << what;
			for (double hz = w.stop; hz <= conv.out_rate() / 2.0; hz += 500) EXPECT_LT(conv.response_db(hz), -140) << hz << " Hz, " << what;
			double worst = -1000;
			for (double centre = conv.out_rate(); centre <= dsd_rate / 2.0; centre += conv.out_rate())
				for (double off = -conv.stop_hz(); off <= conv.stop_hz(); off += 1500) worst = std::max(worst, conv.response_db(centre + off));
			EXPECT_LT(worst, -140) << what;
		}
	// Where the output's rate leaves no room for the band, it is narrowed to fit (DSD64 at 88.2 kHz).
	DsdConversion wide;
	wide.filter = DsdFilter::Wide;
	DsdToPcm narrow(2, 2822400, DsdToPcm::Options::of(wide, 88200));
	ASSERT_TRUE(narrow.valid());
	EXPECT_EQ(narrow.stop_hz(), 44100);
	EXPECT_LT(narrow.pass_hz(), 44100);
	// The names, both ways.
	DsdFilter f = DsdFilter::Standard;
	EXPECT_TRUE(dsd_filter_from("wide", f));
	EXPECT_EQ(f, DsdFilter::Wide);
	EXPECT_FALSE(dsd_filter_from("sharp", f));
	EXPECT_STREQ(dsd_filter_name(DsdFilter::Steep), "steep");
}

TEST(DsdToPcm, DesignedFiltersMeetTheirSpec) {
	const auto h = arietta::design_lowpass(352800, 22000, 60000, 150);
	double sum = 0;
	for (double v : h) sum += v;
	EXPECT_NEAR(sum, 1.0, 1e-12);
	for (size_t i = 0; i < h.size() / 2; ++i) EXPECT_DOUBLE_EQ(h[i], h[h.size() - 1 - i]);   // linear phase
	EXPECT_EQ(arietta::design_lowpass(2822400, 22000, 292800, 150, 8).size() % 8, 0u);
}

// DSD silence must come out as silence. Its bit pattern repeats every byte, which puts all of its
// energy exactly where the first stage has to have nothing left.
TEST(DsdToPcm, DigitalSilenceIsSilent) {
	DsdToPcm conv(2, 2822400, {});
	std::vector<uint8_t> dsd(2 * 352800 / 10, 0x69);
	const auto pcm = convert(conv, dsd);
	ASSERT_EQ(pcm.size(), dsd.size() / 2);
	double peak = 0;
	for (float v : pcm) peak = std::max(peak, (double)std::fabs(v));
	EXPECT_LT(db(peak), -140);
	EXPECT_EQ(conv.over_full_scale(), 0u);
}

TEST(DsdToPcm, ReferenceLevelToneComesOutSixDbBelowFullScale) {
	// 1 kHz left, 3.5 kHz right, at the SACD reference level. (Not 3 kHz: the simple test modulator
	// distorts a little, and the third harmonic of the left tone would be taken for leakage.)
	DsdToPcm conv(2, 2822400, {});
	const auto dsd = dsd_sines({1000, 3500}, 0.5, 2822400, 0.25);
	const auto pcm = convert(conv, dsd);
	EXPECT_NEAR(db(tone_amplitude(pcm, 2, 0, 1000, 176400)), -6.02, 0.02);
	EXPECT_NEAR(db(tone_amplitude(pcm, 2, 1, 3500, 176400)), -6.02, 0.02);
	// channels are not mixed up or leaking into each other
	EXPECT_LT(db(tone_amplitude(pcm, 2, 0, 3500, 176400)), -90);
	EXPECT_LT(db(tone_amplitude(pcm, 2, 1, 1000, 176400)), -90);
	// what is left besides the tone in the left channel is the test modulator's own noise
	double power = 0;
	const size_t frames = pcm.size() / 2, skip = frames / 8;
	for (size_t i = skip; i < frames - skip; ++i) power += (double)pcm[2 * i] * pcm[2 * i];
	const double rms = std::sqrt(power / (double)(frames - 2 * skip));
	EXPECT_NEAR(db(rms), db(0.5 / std::sqrt(2.0)), 0.05);   // the sine and next to nothing else
}

TEST(DsdToPcm, GainOption) {
	DsdToPcm::Options o;
	o.gain_db = 6.0206;
	DsdToPcm conv(1, 2822400, o);
	const auto pcm = convert(conv, dsd_sines({1000}, 0.5, 2822400, 0.2));
	EXPECT_NEAR(db(tone_amplitude(pcm, 1, 0, 1000, 176400)), 0.0, 0.02);
	EXPECT_NEAR(conv.response_db(1000), 6.0206, 0.001);
	// The listener's +6 dB is the same, and a tone above the reference level is counted as it clips.
	DsdConversion up;
	up.gain_db = kDsdReferenceGainDb;
	DsdToPcm loud(1, 2822400, DsdToPcm::Options::of(up));
	EXPECT_NEAR(loud.response_db(1000), 6.0206, 0.001);
	convert(loud, dsd_sines({1000}, 0.6, 2822400, 0.2));
	EXPECT_GT(loud.over_full_scale(), 0u);
}

TEST(DsdToPcm, PolarityAndFullScaleCounter) {
	// More ones than zeros is a positive level. All ones is the most a DSD stream can carry: exactly
	// full scale at the default gain, twice that at +6 dB.
	std::vector<uint8_t> ones(352800 / 20, 0xFF), zeros(352800 / 20, 0x00);
	DsdToPcm conv(1, 2822400, {});
	EXPECT_NEAR(convert(conv, ones)[ones.size() / 4], 1.0, 1e-6);
	DsdToPcm low(1, 2822400, {});
	EXPECT_NEAR(convert(low, zeros)[zeros.size() / 4], -1.0, 1e-6);
	DsdToPcm::Options o;
	o.gain_db = 6.0206;
	DsdToPcm hot(1, 2822400, o);
	const auto pcm = convert(hot, ones);
	EXPECT_NEAR(pcm[pcm.size() / 2], 2.0, 1e-6);
	EXPECT_GT(hot.over_full_scale(), pcm.size() / 2);
}

// N seconds in, N seconds out, and a sound that starts at a known moment starts there in the PCM.
TEST(DsdToPcm, LengthAndTimingArePreserved) {
	for (uint32_t dsd_rate : {2822400u, 5644800u}) {
		DsdToPcm conv(1, dsd_rate, {});
		const uint32_t byte_rate = dsd_rate / 8;
		const size_t bytes_per_frame = byte_rate / conv.out_rate();
		// silence, then a tone from exactly 20 ms on
		std::vector<uint8_t> dsd(byte_rate / 50, 0x69);
		const auto tone = dsd_sines({2000}, 0.5, dsd_rate, 0.05);
		dsd.insert(dsd.end(), tone.begin(), tone.end());
		const auto pcm = convert(conv, dsd, 997);
		EXPECT_EQ(pcm.size(), dsd.size() / bytes_per_frame);
		const size_t onset = conv.out_rate() / 50;
		double before = 0, after = 0;
		for (size_t i = 0; i + 40 < onset; ++i) before = std::max(before, (double)std::fabs(pcm[i]));
		// the first half cycle of a 2 kHz sine peaks 125 microseconds after it starts
		const size_t peak_at = onset + conv.out_rate() / 8000;
		for (size_t i = peak_at - 2; i <= peak_at + 2; ++i) after = std::max(after, (double)std::fabs(pcm[i]));
		EXPECT_LT(db(before), -60) << "sound before its time";
		EXPECT_NEAR(after, 0.5, 0.025) << "the first peak is not where it belongs";
		EXPECT_GT(conv.delay_frames(), 10u);
	}
}

TEST(DsdToPcm, SameResultHoweverTheInputIsCutUp) {
	std::mt19937 rng(3);
	std::vector<uint8_t> dsd(6 * 20000);
	for (auto& b : dsd) b = (uint8_t)rng();
	DsdToPcm a(6, 2822400, {}), b(6, 2822400, {});
	const auto one = convert(a, dsd), many = convert(b, dsd, 50);
	ASSERT_EQ(one.size(), many.size());
	EXPECT_EQ(one, many);
	// and again after a reset, with the same converter
	std::vector<float> again;
	a.reset();
	a.process(dsd.data(), dsd.size(), again);
	a.finish(again);
	EXPECT_EQ(one, again);
}

// The table lookup of the first stage and the block processing must be the plain convolution, nothing else.
TEST(DsdToPcm, MatchesAStraightforwardImplementation) {
	std::mt19937 rng(4);
	const size_t bytes = 4000;
	std::vector<uint8_t> dsd(bytes);
	for (auto& b : dsd) b = (uint8_t)rng();
	DsdToPcm conv(1, 2822400, {});
	ASSERT_EQ(conv.stages(), 2u);
	std::vector<float> got;
	conv.process(dsd.data(), dsd.size(), got);

	// bits as +-1, preceded by DSD silence
	const std::vector<double>& h1 = conv.stage_taps(0);
	const std::vector<double>& h2 = conv.stage_taps(1);
	std::vector<double> bits;
	for (size_t i = 0; i < h1.size() / 8; ++i)
		for (int b = 7; b >= 0; --b) bits.push_back((0x69 >> b) & 1 ? 1.0 : -1.0);
	const size_t lead = bits.size();
	for (uint8_t v : dsd)
		for (int b = 7; b >= 0; --b) bits.push_back((v >> b) & 1 ? 1.0 : -1.0);
	// stage 1: one sample per byte, using the bits up to the end of that byte
	std::vector<double> s1(h2.size() - 1, 0.0);   // preceded by silence for stage 2
	for (size_t m = 0; m < bytes; ++m) {
		const size_t newest = lead + 8 * m + 7;
		double acc = 0;
		for (size_t j = 0; j < h1.size(); ++j) acc += h1[j] * bits[newest - j];
		s1.push_back(acc);
	}
	// stage 2: every second position
	std::vector<double> s2;
	for (size_t at = 0; at + h2.size() + 1 <= s1.size(); at += 2) {
		double acc = 0;
		for (size_t k = 0; k < h2.size(); ++k) acc += h2[k] * s1[at + 1 + k];
		s2.push_back(acc);
	}
	ASSERT_GE(s2.size(), conv.delay_frames() + got.size());
	for (size_t i = 0; i < got.size(); ++i) ASSERT_NEAR(got[i], s2[conv.delay_frames() + i], 1e-6) << i;
}

// One channel of `dsd` (bytes of `channels` in turn) through the converter's stages as plain sums:
// stage 1 on the bits (DSD silence before them), then each halving stage on every second place.
static std::vector<double> plain_chain(const DsdToPcm& conv, const std::vector<uint8_t>& dsd, unsigned channels, unsigned c) {
	const std::vector<double>& h1 = conv.stage_taps(0);
	std::vector<double> bits;
	for (size_t i = 0; i < h1.size() / 8 + 1; ++i)
		for (int b = 7; b >= 0; --b) bits.push_back((0x69 >> b) & 1 ? 1.0 : -1.0);
	const size_t lead = bits.size(), bytes = dsd.size() / channels;
	for (size_t m = 0; m < bytes; ++m)
		for (int b = 7; b >= 0; --b) bits.push_back((dsd[m * channels + c] >> b) & 1 ? 1.0 : -1.0);
	std::vector<double> s;
	for (size_t m = 0; m < bytes; ++m) {
		const size_t newest = lead + 8 * m + 7;
		double acc = 0;
		for (size_t j = 0; j < h1.size(); ++j) acc += h1[j] * bits[newest - j];
		s.push_back(acc);
	}
	for (size_t stage = 1; stage < conv.stages(); ++stage) {
		const std::vector<double>& h = conv.stage_taps(stage);
		std::vector<double> in(h.size() - 1, 0.0);
		in.insert(in.end(), s.begin(), s.end());
		std::vector<double> out;
		for (size_t at = 0; at + h.size() + 1 <= in.size(); at += 2) {
			double acc = 0;
			for (size_t k = 0; k < h.size(); ++k) acc += h[k] * in[at + 1 + k];
			out.push_back(acc);
		}
		s = std::move(out);
	}
	return s;
}

// Every filter at every DSD rate, in one, two and six channels, and to lower rates, against the
// plain sums. The halving stages fold the symmetric taps four at a time, with what is left over
// and an odd middle tap; which of those a configuration reaches depends on its numbers of taps, and
// the one configuration compared before (DSD64, standard, one channel) reached neither an odd
// middle tap nor a third stage. A slip there changes the outer taps: the tones pass, the stopband
// does not hold.
TEST(DsdToPcm, EveryFilterAtEveryRateMatchesThePlainSums) {
	struct Case {
		uint32_t rate;
		DsdFilter filter;
		unsigned channels;
		uint32_t out_rate;
	};
	std::vector<Case> cases;
	for (uint32_t rate : {2822400u, 5644800u, 11289600u})
		for (DsdFilter filter : {DsdFilter::Standard, DsdFilter::Steep, DsdFilter::Wide})
			for (unsigned channels : {1u, 2u, 6u}) cases.push_back({rate, filter, channels, 0});
	cases.push_back({2822400, DsdFilter::Standard, 2, 88200});
	cases.push_back({5644800, DsdFilter::Steep, 2, 44100});
	bool odd = false, fourth = false;
	for (const Case& k : cases) {
		SCOPED_TRACE("DSD" + std::to_string(k.rate / 44100) + " " + dsd_filter_name(k.filter) + ", " + std::to_string(k.channels) + " channels, to " + std::to_string(k.out_rate));
		DsdConversion choice;
		choice.filter = k.filter;
		DsdToPcm conv(k.channels, k.rate, DsdToPcm::Options::of(choice, k.out_rate));
		ASSERT_TRUE(conv.valid());
		for (size_t stage = 1; stage < conv.stages(); ++stage) odd = odd || conv.stage_taps(stage).size() % 2 == 1;
		fourth = fourth || conv.stages() >= 4;
		const size_t per_frame = k.rate / 8 / conv.out_rate();      // bytes of a channel for each frame out
		const size_t bytes = (conv.delay_frames() + 300) * per_frame;
		std::mt19937 rng(k.rate / 1000 + 10 * (unsigned)k.filter + k.channels);
		std::vector<uint8_t> dsd(bytes * k.channels);
		for (auto& b : dsd) b = (uint8_t)rng();
		std::vector<float> got;
		conv.process(dsd.data(), dsd.size(), got);
		ASSERT_EQ(got.size() % k.channels, 0u);
		const size_t frames = got.size() / k.channels;
		ASSERT_GE(frames, 250u);
		for (unsigned c = 0; c < k.channels; ++c) {
			const std::vector<double> plain = plain_chain(conv, dsd, k.channels, c);
			ASSERT_GE(plain.size(), conv.delay_frames() + frames);
			for (size_t i = 0; i < frames; ++i) ASSERT_NEAR(got[i * k.channels + c], plain[conv.delay_frames() + i], 1e-6) << "channel " << c << ", frame " << i;
		}
	}
	EXPECT_TRUE(odd) << "no stage with an odd number of taps was tried";
	EXPECT_TRUE(fourth) << "no chain of four stages was tried";
}

TEST(DsdToPcm, ShortStreams) {
	// shorter than the filter delay: still the right length, no crash
	for (size_t bytes : {0u, 2u, 16u, 100u}) {
		DsdToPcm conv(2, 2822400, {});
		std::vector<uint8_t> dsd(bytes * 2, 0x69);
		EXPECT_EQ(convert(conv, dsd).size() / 2, bytes / 2) << bytes;
	}
}
