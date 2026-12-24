// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Crossfeed: the things its form promises (see crossfeed.h), measured on samples.
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "engine/crossfeed.h"
#include "engine/processor.h"

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Tone {
	double level = 0;                 // as a factor of what went in
	double phase = 0;                 // in radians
};

// A tone of `hz` in the left channel (and in the right one, `right` times as loud and `shift`
// radians later) through the crossfeed: what comes out of each channel once it has settled.
std::pair<Tone, Tone> through(const CrossfeedSetting& setting, uint32_t rate, double hz, double right = 0, double shift = 0) {
	Crossfeed feed(setting, rate);
	const size_t settle = rate / 2, count = rate;
	std::vector<double> wave(2 * (settle + count));
	for (size_t i = 0; i < settle + count; ++i) {
		const double w = 2 * kPi * hz * (double)i / rate;
		wave[2 * i] = 0.5 * std::sin(w);
		wave[2 * i + 1] = 0.5 * right * std::sin(w - shift);
	}
	feed.process(wave.data(), settle + count);
	Tone out[2];
	for (int ch = 0; ch < 2; ++ch) {
		double c = 0, s = 0;
		for (size_t i = settle; i < settle + count; ++i) {
			const double w = 2 * kPi * hz * (double)i / rate;
			c += wave[2 * i + ch] * std::cos(w);
			s += wave[2 * i + ch] * std::sin(w);
		}
		out[ch].level = std::hypot(c, s) * 2 / (double)count / 0.5;
		out[ch].phase = std::atan2(c, s);
	}
	return {out[0], out[1]};
}

double db(double factor) { return 20 * std::log10(factor); }

AudioFormat pcm(uint32_t rate, uint32_t channels) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	return f;
}

}  // namespace

TEST(Crossfeed, TheSettings) {
	const CrossfeedSetting medium = crossfeed_preset("medium");
	EXPECT_TRUE(medium.on());
	EXPECT_EQ(medium.hz, 700);
	EXPECT_EQ(medium.db, 6.0);
	// 6 dB between the ears: one ear keeps two thirds, the other gets one third.
	EXPECT_NEAR(medium.share(), 1.0 / 3.0, 0.002);
	EXPECT_NEAR(medium.delay_seconds(), 341e-6, 2e-6);
	EXPECT_NEAR(crossfeed_preset("light").share(), 0.251, 0.001);
	EXPECT_NEAR(crossfeed_preset("strong").share(), 0.373, 0.001);
	EXPECT_FALSE(crossfeed_preset("other").on());
	EXPECT_FALSE(CrossfeedSetting{}.on());

	CrossfeedSetting s;
	EXPECT_TRUE(parse_crossfeed("light", s));
	EXPECT_EQ(s.hz, 650);
	EXPECT_EQ(s.name, "light");
	EXPECT_TRUE(parse_crossfeed("800,7.5", s));
	EXPECT_EQ(s.hz, 800);
	EXPECT_EQ(s.db, 7.5);
	EXPECT_TRUE(s.name.empty());
	EXPECT_TRUE(parse_crossfeed("off", s));
	EXPECT_FALSE(s.on());
	for (const char* wrong : {"", "loud", "700", "700,", ",6", "700,6x", "100,6", "700,40", "700;6", "nan,6", "700,nan", "nan,nan", "inf,6"}) EXPECT_FALSE(parse_crossfeed(wrong, s)) << wrong;
}

TEST(Crossfeed, WhatIsInTheMiddleGoesThroughUntouched) {
	const CrossfeedSetting setting = crossfeed_preset("strong");
	Crossfeed feed(setting, 44100);
	std::mt19937 rng(1);
	std::uniform_real_distribution<double> d(-1, 1);
	std::vector<double> in(20000), out;
	for (size_t i = 0; i < in.size(); i += 2) in[i] = in[i + 1] = d(rng);
	out = in;
	feed.process(out.data(), out.size() / 2);
	// The same in both channels: nothing crosses, nothing is filtered. Only the lowering is there,
	// one multiplication with one number.
	const double lowering = std::pow(10.0, feed.lowered_db() / 20.0);
	for (size_t i = 0; i < in.size(); ++i) ASSERT_DOUBLE_EQ(out[i], in[i] * lowering) << i;
	EXPECT_LT(feed.lowered_db(), 0.0);
	EXPECT_GT(feed.lowered_db(), -1.0);
}

TEST(Crossfeed, ASoundOnOneSideReachesTheOtherEarSofterAndLater) {
	for (const char* name : {"light", "medium", "strong"}) {
		const CrossfeedSetting setting = crossfeed_preset(name);
		for (const uint32_t rate : {44100u, 96000u, 192000u}) {
			Crossfeed feed(setting, rate);
			const double lowering = std::pow(10.0, feed.lowered_db() / 20.0);
			// A low note: its own ear keeps 1 - g of it, the other gets g: `db` softer, and together as before.
			const auto [own, other] = through(setting, rate, 40);
			EXPECT_NEAR(db(own.level / other.level), setting.db, 0.05) << name << " at " << rate;
			EXPECT_NEAR((own.level + other.level) / lowering, 1.0, 0.005) << name << " at " << rate;
			// Later by what the form says (a third of a millisecond).
			double behind = own.phase - other.phase;
			while (behind < 0) behind += 2 * kPi;
			EXPECT_NEAR(behind / (2 * kPi * 40), setting.delay_seconds(), setting.delay_seconds() * 0.02) << name << " at " << rate;
			// Over the frequencies: as the curve of a first-order low-pass says, at any sample rate.
			for (const double hz : {100.0, 300.0, 700.0, 1500.0}) {
				const auto [near_ear, far_ear] = through(setting, rate, hz);
				EXPECT_NEAR(db(far_ear.level / lowering), db(setting.across(hz)), 0.05) << name << ", " << hz << " Hz at " << rate;
				EXPECT_NEAR(db(near_ear.level / lowering), db(setting.direct(hz)), 0.05) << name << ", " << hz << " Hz at " << rate;
			}
			// High notes stay on their side.
			const auto [high_own, high_other] = through(setting, rate, 10000);
			EXPECT_NEAR(db(high_own.level / lowering), 0.0, 0.05);
			EXPECT_LT(db(high_other.level), -25.0);
		}
	}
	// At the turning frequency what crosses is 3 dB below what crosses at the bottom.
	const CrossfeedSetting own{900, 8.0, {}};
	EXPECT_NEAR(db(own.across(900) / own.across(1)), -3.01, 0.01);
}

TEST(Crossfeed, NoToneComesOutLouderThanItWentIn) {
	for (const char* name : {"light", "medium", "strong"}) {
		const CrossfeedSetting setting = crossfeed_preset(name);
		double worst = 0;
		// A tone in both channels at full level, in every relation to each other.
		for (const double hz : {50.0, 200.0, 400.0, 700.0, 1000.0, 2000.0, 5000.0})
			for (int step = 0; step < 24; ++step) {
				const auto [left, right] = through(setting, 48000, hz, 1.0, 2 * kPi * step / 24);
				worst = std::max({worst, left.level, right.level});
			}
		EXPECT_LE(worst, 1.0 + 1e-6) << name;
		// And the lowering is no more than that takes: somewhere the limit is nearly reached.
		EXPECT_GT(worst, 0.985) << name;
	}
}

TEST(Crossfeed, TheStageIsForLeftAndRightOnly) {
	const CrossfeedSetting medium = crossfeed_preset("medium");
	EXPECT_FALSE(make_crossfeed(pcm(44100, 1), medium));
	EXPECT_FALSE(make_crossfeed(pcm(44100, 6), medium));
	EXPECT_FALSE(make_crossfeed(pcm(44100, 2), CrossfeedSetting{}));
	AudioFormat odd = pcm(44100, 2);
	odd.layout[0] = Channel::FC;
	odd.layout[1] = Channel::LFE;
	EXPECT_FALSE(make_crossfeed(odd, medium));
	const auto stage = make_crossfeed(pcm(44100, 2), medium);
	ASSERT_TRUE(stage);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	EXPECT_EQ(stage->description().rfind("crossfeed by Arietta (medium: 700 Hz, 6.0 dB; played 0.", 0), 0u) << stage->description();
	// Samples in, samples out: the same number, and what was in the left channel alone is now in both.
	std::vector<uint8_t> in(4410 * 4, 0), out;
	for (size_t i = 0; i < 4410; ++i) {
		const auto v = (int16_t)(12000 * std::sin(2 * kPi * 100 * (double)i / 44100));
		std::memcpy(in.data() + 4 * i, &v, 2);
	}
	stage->process(in.data(), in.size(), out);
	ASSERT_EQ(out.size(), 4410u * 8);
	float right_peak = 0;
	for (size_t i = 2205; i < 4410; ++i) {
		float v;
		std::memcpy(&v, out.data() + 8 * i + 4, 4);
		right_peak = std::max(right_peak, std::fabs(v));
	}
	EXPECT_NEAR(right_peak, 12000 / 32768.0 * medium.across(100) * std::pow(10.0, -0.6 / 20), 0.01);
	EXPECT_TRUE(stage->report().empty());
}
