// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The equaliser: what each kind of filter must do by its definition, that the filters at work on
// samples do what their numbers say, and the reading of profiles.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "engine/crossfeed.h"
#include "engine/eq.h"
#include "engine/loudness.h"
#include "engine/processor.h"
#include "engine/resampler.h"
#include "engine/tiny_numbers.h"
#include "engine/volume.h"
#include "test_files.h"

#include <random>

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;

EqProfile one(EqBand::Kind kind, double hz, double gain_db, double q) {
	EqProfile p;
	p.bands.push_back({kind, hz, gain_db, q});
	return p;
}

// The level of a tone after it has gone through the filters, against its level before, in dB:
// measured on samples, once the filters have settled.
double measured_db(const EqProfile& profile, double hz, uint32_t rate) {
	Equaliser eq(profile, rate, 1);
	const size_t settle = rate, count = rate;                     // a second to settle, a second to measure
	std::vector<double> wave(settle + count);
	for (size_t i = 0; i < wave.size(); ++i) wave[i] = 0.25 * std::sin(2 * kPi * hz * (double)i / rate);
	eq.process(wave.data(), wave.size());
	double c = 0, s = 0;
	for (size_t i = 0; i < count; ++i) {
		const double w = 2 * kPi * hz * (double)(settle + i) / rate;
		c += wave[settle + i] * std::cos(w);
		s += wave[settle + i] * std::sin(w);
	}
	return 20 * std::log10(std::hypot(c, s) * 2 / (double)count / 0.25);
}

}  // namespace

TEST(Eq, EachKindOfFilterDoesWhatItIsFor) {
	const uint32_t rate = 96000;
	// A bell: its full gain at its frequency, nothing far away, and half of it (in dB) where its width ends.
	EqProfile bell = one(EqBand::Kind::Peak, 1000, 6.0, 1.41);
	EXPECT_NEAR(bell.response_db(1000, rate), 6.0, 1e-6);
	EXPECT_NEAR(bell.response_db(20, rate), 0.0, 0.01);
	EXPECT_NEAR(bell.response_db(20000, rate), 0.0, 0.05);
	// A Q of 1.41 is a width of one octave: half the gain (in dB) half an octave to either side.
	EXPECT_NEAR(bell.response_db(1000 / std::sqrt(2.0), rate), 3.0, 0.02);
	EXPECT_NEAR(bell.response_db(1000 * std::sqrt(2.0), rate), 3.0, 0.02);
	EXPECT_LT(bell.response_db(400, rate), 1.5);
	EXPECT_NEAR(one(EqBand::Kind::Peak, 3000, -12.0, 4.0).response_db(3000, rate), -12.0, 1e-6);
	// A cut and a boost of the same shape undo each other.
	EqProfile both = bell;
	both.bands.push_back({EqBand::Kind::Peak, 1000, -6.0, 1.41});
	for (const double hz : {100.0, 700.0, 1000.0, 1500.0, 9000.0}) EXPECT_NEAR(both.response_db(hz, rate), 0.0, 1e-9) << hz;
	// A low shelf: its gain at the bottom, half of it at its frequency, nothing at the top.
	EqProfile low = one(EqBand::Kind::LowShelf, 105, 5.5, 0.7071);
	EXPECT_NEAR(low.response_db(5, rate), 5.5, 0.02);
	EXPECT_NEAR(low.response_db(105, rate), 2.75, 0.01);
	EXPECT_NEAR(low.response_db(5000, rate), 0.0, 0.01);
	// A high shelf: the other way round.
	EqProfile high = one(EqBand::Kind::HighShelf, 10000, -4.0, 0.7071);
	EXPECT_NEAR(high.response_db(40, rate), 0.0, 0.01);
	EXPECT_NEAR(high.response_db(10000, rate), -2.0, 0.01);
	EXPECT_NEAR(high.response_db(45000, rate), -4.0, 0.05);
	// A low-pass: untouched below, 3 dB down at its frequency (for the Q that makes it flat), then 12 dB for every doubling.
	EqProfile lp = one(EqBand::Kind::LowPass, 1000, 0, 0.7071067811865476);
	EXPECT_NEAR(lp.response_db(20, rate), 0.0, 0.01);
	EXPECT_NEAR(lp.response_db(1000, rate), -3.0103, 0.001);
	EXPECT_NEAR(lp.response_db(8000, rate) - lp.response_db(4000, rate), -12.0, 0.4);
	EqProfile hp = one(EqBand::Kind::HighPass, 1000, 0, 0.7071067811865476);
	EXPECT_NEAR(hp.response_db(20000, rate), 0.0, 0.05);
	EXPECT_NEAR(hp.response_db(1000, rate), -3.0103, 0.001);
	EXPECT_NEAR(hp.response_db(125, rate) - hp.response_db(250, rate), -12.0, 0.1);
	// A notch takes its frequency out and leaves the rest; a band-pass keeps its frequency; an
	// all-pass changes no level anywhere.
	EqProfile notch = one(EqBand::Kind::Notch, 1000, 0, 30);
	EXPECT_LT(notch.response_db(1000, rate), -100.0);
	EXPECT_NEAR(notch.response_db(500, rate), 0.0, 0.05);
	EXPECT_NEAR(one(EqBand::Kind::BandPass, 1000, 0, 2).response_db(1000, rate), 0.0, 1e-6);
	EXPECT_LT(one(EqBand::Kind::BandPass, 1000, 0, 2).response_db(100, rate), -20.0);
	for (const double hz : {50.0, 1000.0, 15000.0}) EXPECT_NEAR(one(EqBand::Kind::AllPass, 1000, 0, 0.7).response_db(hz, rate), 0.0, 1e-9);
	// A filter at or above half the sample rate acts on nothing the audio holds: there is none.
	double c[5];
	EXPECT_FALSE(eq_coefficients({EqBand::Kind::HighShelf, 10000, -4, 0.7}, 16000, c));
	EXPECT_FALSE(eq_coefficients({EqBand::Kind::Peak, 0, 3, 1}, 48000, c));
	EXPECT_FALSE(eq_coefficients({EqBand::Kind::Peak, 1000, 3, 0}, 48000, c));
	EXPECT_TRUE(eq_coefficients({EqBand::Kind::Peak, 1000, 3, 1}, 48000, c));
	EXPECT_EQ(one(EqBand::Kind::HighShelf, 10000, -4, 0.7).response_db(1000, 16000), 0.0);
}

// The filters at work on samples do what their numbers say, for every kind, at several rates.
TEST(Eq, WhatComesOutIsWhatTheCurveSays) {
	EqProfile profile;
	profile.bands = {{EqBand::Kind::LowShelf, 105, 5.5, 0.7}, {EqBand::Kind::Peak, 220, -3.2, 0.9},  {EqBand::Kind::Peak, 1800, 2.1, 2.3},
	                 {EqBand::Kind::Peak, 5400, -6.5, 4.0},   {EqBand::Kind::HighShelf, 10000, -4.0, 0.7}, {EqBand::Kind::HighPass, 18, 0, 0.7071}};
	for (const uint32_t rate : {44100u, 48000u, 96000u, 192000u}) {
		const double lowered = profile.headroom_db(rate);
		EXPECT_LT(lowered, -5.0);
		for (const double hz : {30.0, 105.0, 220.0, 1000.0, 1800.0, 5400.0, 10000.0, 16000.0})
			EXPECT_NEAR(measured_db(profile, hz, rate), profile.response_db(hz, rate) + lowered, 0.002) << hz << " Hz at " << rate;
	}
	// Several channels are filtered each by itself; fed in pieces the result is the same as at once.
	Equaliser whole(profile, 48000, 2), pieces(profile, 48000, 2);
	std::vector<double> a(48000 * 2), b;
	uint32_t seed = 7;
	for (double& v : a) {
		seed = seed * 1664525u + 1013904223u;
		v = (int32_t)seed / 2147483648.0 * 0.5;
	}
	for (size_t i = 0; i < a.size(); i += 2) a[i + 1] = -a[i] * 0.5;   // the right channel: the left, turned over, at half
	b = a;
	whole.process(a.data(), a.size() / 2);
	for (size_t at = 0; at < b.size() / 2;) {
		const size_t n = std::min<size_t>(1 + at % 613, b.size() / 2 - at);
		pieces.process(b.data() + at * 2, n);
		at += n;
	}
	EXPECT_EQ(a, b);
	for (size_t i = 0; i < a.size(); i += 2) ASSERT_NEAR(a[i + 1], -a[i] * 0.5, 1e-12) << i;
	// After a reset it starts from silence again.
	std::vector<double> first(4800, 0.1), again(4800, 0.1);
	Equaliser eq(profile, 48000, 1);
	eq.process(first.data(), first.size());
	eq.reset();
	eq.process(again.data(), again.size());
	EXPECT_EQ(first, again);
}

TEST(Eq, IsPlayedLowerByWhatItRaises) {
	// A bell of +6 dB and nothing said about it: 6 dB lower, so that a full-scale tone at that frequency stays whole.
	EqProfile up = one(EqBand::Kind::Peak, 1000, 6.0, 1.0);
	EXPECT_NEAR(up.highest_db(48000), 6.0, 0.001);
	EXPECT_NEAR(up.headroom_db(48000), -6.0, 0.001);
	// The profile says more than is needed: its word counts. It says less: what the curve needs.
	up.preamp_db = -8.0;
	EXPECT_DOUBLE_EQ(up.headroom_db(48000), -8.0);
	up.preamp_db = -2.0;
	EXPECT_NEAR(up.headroom_db(48000), -6.0, 0.001);
	// Only cuts: nothing to lower.
	EXPECT_EQ(one(EqBand::Kind::Peak, 1000, -6.0, 1.0).headroom_db(48000), 0.0);
	// Two boosts that lie on each other add up.
	EqProfile two = one(EqBand::Kind::Peak, 1000, 4.0, 1.0);
	two.bands.push_back({EqBand::Kind::LowShelf, 3000, 3.0, 0.7});
	EXPECT_NEAR(two.highest_db(48000), two.response_db(1000, 48000), 0.05);
	EXPECT_GT(two.highest_db(48000), 6.5);
	// A narrow bell is found though it lies between the points looked at.
	EXPECT_NEAR(one(EqBand::Kind::Peak, 1234.5, 9.0, 20.0).highest_db(48000), 9.0, 0.001);
	// Through the filters, a full-scale tone at the raised frequency comes out at full scale, not above.
	const EqProfile bell = one(EqBand::Kind::Peak, 1000, 6.0, 1.0);
	Equaliser eq(bell, 48000, 1);
	std::vector<double> wave(96000);
	for (size_t i = 0; i < wave.size(); ++i) wave[i] = std::sin(2 * kPi * 1000.0 * (double)i / 48000.0);
	eq.process(wave.data(), wave.size());
	double peak = 0;
	for (size_t i = 48000; i < wave.size(); ++i) peak = std::max(peak, std::fabs(wave[i]));
	EXPECT_NEAR(peak, 1.0, 0.001);
}

TEST(Eq, ReadsTheProfilesOtherProgramsWrite) {
	const EqProfile p = parse_eq("Preamp: -6.1 dB\r\n"
	                             "Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\r\n"
	                             "Filter 2: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\r\n"
	                             "Filter 3: ON PK Fc 1800 Hz Gain 2.1 dB Q 2.30\r\n"
	                             "Filter 4: OFF PK Fc 3000 Hz Gain 9.0 dB Q 1.00\r\n"
	                             "Filter 5: ON HSC Fc 10000 Hz Gain -4.0 dB Q 0.70\r\n",
	                             "A Headphone");
	EXPECT_EQ(p.name, "A Headphone");
	EXPECT_DOUBLE_EQ(p.preamp_db, -6.1);
	ASSERT_EQ(p.bands.size(), 4u);                                // the one that is switched off is not there
	EXPECT_EQ(p.bands[0].kind, EqBand::Kind::LowShelf);
	EXPECT_DOUBLE_EQ(p.bands[0].hz, 105);
	EXPECT_DOUBLE_EQ(p.bands[0].gain_db, 5.5);
	EXPECT_DOUBLE_EQ(p.bands[0].q, 0.7);
	EXPECT_EQ(p.bands[1].kind, EqBand::Kind::Peak);
	EXPECT_EQ(p.bands[3].kind, EqBand::Kind::HighShelf);
	EXPECT_EQ(p.passed_over, 0);
	// Other ways the same things are written, and what is no filter.
	const EqProfile odd = parse_eq("\xEF\xBB\xBF# made by hand\n"
	                               "preamp: -3,5 dB\n"
	                               "Filter: ON PK Fc 1000,5 Hz Gain -2,5 dB Q 1,41\n"
	                               "filter 2: on hp fc 30 hz\n"
	                               "Filter 3: ON LPQ Fc 18000 Hz Q 0.5\n"
	                               "Filter 4: ON NO Fc 50 Hz\n"
	                               "Filter 5: ON LS 6 dB Fc 100 Hz Gain 3 dB\n"       // a shelf given by its slope: passed over (Eq.ABellGivenByItsWidth)
	                               "Filter 6: ON XX Fc 100 Hz Gain 3 dB Q 1\n"
	                               "Filter 7: ON PK Fc 100 Hz Q 1\n"                  // a bell without a gain
	                               "Filter 8: ON PK Fc 2000 Hz Gain 0 dB Q 1\n"       // does nothing, and is kept: someone may give it a gain
	                               "Channel: L R\n"
	                               "Delay: 3 ms\n"
	                               "\n");
	EXPECT_DOUBLE_EQ(odd.preamp_db, -3.5);
	ASSERT_EQ(odd.bands.size(), 5u);
	EXPECT_TRUE(odd.bands[4].idle());
	EXPECT_FALSE(odd.bands[0].idle());
	EXPECT_FALSE(odd.idle());
	EXPECT_EQ(Equaliser(odd, 48000, 2).bands(), 4u);              // the filters at work are the four that do something
	// A filter that is switched off says nothing, not even how the others write their numbers.
	for (const char* off : {"", "Filter: OFF PK Fc 50 Hz Gain -1,5 dB Q 1,0\n", "Filter 2: off pk fc 1,5 hz gain -1,5 dB q 1,0\n", "Filter: None ON\n"}) {
		const EqProfile thousand = parse_eq(std::string(off) + "Filter: ON PK Fc 1,000 Hz Gain -3 dB Q 1\n");
		ASSERT_EQ(thousand.bands.size(), 1u) << off;
		EXPECT_DOUBLE_EQ(thousand.bands[0].hz, 1000) << off;
	}
	// A profile of nothing but such filters is one, and audio need not go through it.
	const EqProfile flat = parse_eq("Filter 1: ON PK Fc 1000 Hz Gain 0 dB Q 1\nFilter 2: ON LSC Fc 100 Hz Gain 0 dB Q 0.7\n");
	EXPECT_FALSE(flat.empty());
	EXPECT_TRUE(flat.idle());
	EXPECT_EQ(flat.headroom_db(48000), 0.0);
	EXPECT_EQ(flat.response_db(1000, 48000), 0.0);
	EXPECT_TRUE(EqProfile{}.idle());
	EXPECT_DOUBLE_EQ(odd.bands[0].hz, 1000.5);
	EXPECT_DOUBLE_EQ(odd.bands[0].gain_db, -2.5);
	EXPECT_DOUBLE_EQ(odd.bands[0].q, 1.41);
	EXPECT_EQ(odd.bands[1].kind, EqBand::Kind::HighPass);
	EXPECT_NEAR(odd.bands[1].q, 0.7071, 1e-4);                    // none given: the one that is flat
	EXPECT_EQ(odd.bands[2].kind, EqBand::Kind::LowPass);
	EXPECT_EQ(odd.bands[3].kind, EqBand::Kind::Notch);
	EXPECT_EQ(odd.passed_over, 3);
	// A profile never turns up by itself.
	EXPECT_EQ(parse_eq("Preamp: 4 dB\nFilter 1: ON PK Fc 100 Hz Gain -3 dB Q 1\n").preamp_db, 0.0);
	EXPECT_TRUE(parse_eq("").empty());
	EXPECT_TRUE(parse_eq("this is not a profile\nat all\n").empty());

	// Written out and read again, it is the same profile.
	const EqProfile back = parse_eq(format_eq(p));
	EXPECT_DOUBLE_EQ(back.preamp_db, p.preamp_db);
	ASSERT_EQ(back.bands.size(), p.bands.size());
	for (size_t i = 0; i < p.bands.size(); ++i) {
		EXPECT_EQ(back.bands[i].kind, p.bands[i].kind);
		EXPECT_DOUBLE_EQ(back.bands[i].hz, p.bands[i].hz);
		EXPECT_DOUBLE_EQ(back.bands[i].gain_db, p.bands[i].gain_db);
		EXPECT_DOUBLE_EQ(back.bands[i].q, p.bands[i].q);
	}
	for (const double hz : {50.0, 1000.0, 12000.0}) EXPECT_NEAR(parse_eq(format_eq(odd)).response_db(hz, 48000), odd.response_db(hz, 48000), 1e-3) << hz;

	// From files: named after the file, or after the folder where every file has the same name.
	namespace fs = std::filesystem;
	const fs::path dir = test_files::temp_dir() / "eq-files";
	fs::create_directories(dir / "Example HP-1");
	const char* const text = "Preamp: -2 dB\nFilter 1: ON PK Fc 1000 Hz Gain 2 dB Q 1\n";
	std::ofstream(dir / "Example HP-1" / "Example HP-1 ParametricEQ.txt") << text;
	std::ofstream(dir / "Example HP-1" / "ParametricEQ.txt") << text;
	std::ofstream(dir / "living room.txt") << text;
	std::ofstream(dir / "empty.txt") << "nothing here\n";
	EqProfile read;
	std::string error;
	ASSERT_TRUE(read_eq((dir / "Example HP-1" / "Example HP-1 ParametricEQ.txt").generic_string(), read, &error)) << error;
	EXPECT_EQ(read.name, "Example HP-1");
	EXPECT_EQ(read.bands.size(), 1u);
	ASSERT_TRUE(read_eq((dir / "Example HP-1" / "ParametricEQ.txt").generic_string(), read));
	EXPECT_EQ(read.name, "Example HP-1");
	ASSERT_TRUE(read_eq((dir / "living room.txt").generic_string(), read));
	EXPECT_EQ(read.name, "living room");
	EXPECT_FALSE(read_eq((dir / "empty.txt").generic_string(), read, &error));
	EXPECT_NE(error.find("no filters"), std::string::npos);
	EXPECT_FALSE(read_eq((dir / "not there.txt").generic_string(), read, &error));
}

// As a stage between decoder and output: what it says it does, and float samples out.
TEST(Eq, TheStage) {
	AudioFormat pcm;
	pcm.rate = 48000;
	pcm.channels = 2;
	pcm.pcm = PcmFormat::S16;
	pcm.bits = 16;
	auto profile = std::make_shared<EqProfile>(parse_eq("Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\n", "Example HP-1"));
	auto stage = make_equaliser(pcm, profile);
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	EXPECT_EQ(stage->description(), "equalised by Arietta (\"Example HP-1\", 2 filters, 6.1 dB lower so that what it raises cannot clip)");
	// A tone of 1 kHz, where this profile does next to nothing but the lowering.
	std::vector<uint8_t> in(48000 * 4), out;
	for (size_t f = 0; f < 48000; ++f) {
		const auto v = (int16_t)std::lround(8000 * std::sin(2 * kPi * 1000.0 * (double)f / 48000.0));
		std::memcpy(in.data() + f * 4, &v, 2);
		std::memcpy(in.data() + f * 4 + 2, &v, 2);
	}
	stage->process(in.data(), in.size(), out);
	ASSERT_EQ(out.size(), 48000u * 2 * 4);
	float peak = 0;
	for (size_t f = 24000; f < 48000; ++f) {
		float v;
		std::memcpy(&v, out.data() + f * 8, 4);
		peak = std::max(peak, std::fabs(v));
	}
	EXPECT_NEAR(20 * std::log10(peak / (8000 / 32768.0)), -6.1 + profile->response_db(1000, 48000), 0.01);
	// Only cuts: nothing is lowered, and nothing is said about lowering.
	auto cuts = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 220 Hz Gain -3.2 dB Q 0.90\n"));
	EXPECT_EQ(make_equaliser(pcm, cuts)->description(), "equalised by Arietta (1 filter)");
	// No filters, no stage; DSD, no stage.
	EXPECT_EQ(make_equaliser(pcm, std::make_shared<EqProfile>()), nullptr);
	EXPECT_EQ(make_equaliser(pcm, nullptr), nullptr);
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	EXPECT_EQ(make_equaliser(dsd, profile), nullptr);
}

// A bell given by its width in octaves (the form Equalizer APO calls FBQ2496's, which REW writes
// too), and shelves given by a slope. The width is the bandwidth of the cookbook's bell, Q =
// sqrt(2^N) / (2^N - 1). Equalizer APO's reference names the slopes ("LS 6dB", "LSC 10.8 dB")
// but gives no formula for them, so they are counted as passed over and the listener is told,
// not read as something they are not. Until 2026-12-11 both were read as filters of Q 0.7071:
// a narrow cut at 50 Hz took 7.7 dB from 35 and 71 Hz.
TEST(Eq, ABellGivenByItsWidth) {
	const EqProfile p = parse_eq("Filter 1: ON PK Fc 50 Hz Gain -10 dB BW Oct 0.1667\n"
	                             "Filter 2: ON PEQ Fc 1000 Hz Gain 1.0 dB BW Oct 1\n");
	ASSERT_EQ(p.bands.size(), 2u);
	EXPECT_EQ(p.passed_over, 0);
	EXPECT_NEAR(p.bands[0].q, std::sqrt(std::pow(2.0, 0.1667)) / (std::pow(2.0, 0.1667) - 1), 1e-9);
	EXPECT_NEAR(p.bands[1].q, std::sqrt(2.0), 1e-9);
	EXPECT_NEAR(p.response_db(50, 48000), -10.0, 0.05);
	EXPECT_NEAR(p.response_db(35, 48000), 0.0, 0.5);
	EXPECT_NEAR(p.response_db(71, 48000), 0.0, 0.5);

	const EqProfile shelves = parse_eq("Filter 1: ON LS 6dB Fc 50.0 Hz Gain 7.2 dB\n"
	                                   "Filter 2: ON LS 12dB Fc 2000 Hz Gain -5.0 dB\n"
	                                   "Filter 3: ON HS 6dB Fc 12000 Hz Gain 10.0 dB\n"
	                                   "Filter 4: ON HS 12 dB Fc 500 Hz Gain 5.0 dB\n"
	                                   "Filter 5: ON LSC 10.8 dB Fc 300 Hz Gain 5.0 dB\n"
	                                   "Filter 6: ON HSC 6 dB Fc 100 Hz Gain -6.0 dB\n"
	                                   "Filter 7: ON LSC Fc 300 Hz Gain 5.0 dB Q 0.6473\n"
	                                   "Filter 8: ON HSC Fc 100 Hz Gain -6.0 dB Q 0.4272\n");
	EXPECT_EQ(shelves.passed_over, 6);
	ASSERT_EQ(shelves.bands.size(), 2u);
	EXPECT_EQ(shelves.bands[0].kind, EqBand::Kind::LowShelf);
	EXPECT_DOUBLE_EQ(shelves.bands[0].q, 0.6473);
	EXPECT_EQ(shelves.bands[1].kind, EqBand::Kind::HighShelf);
	EXPECT_DOUBLE_EQ(shelves.bands[1].q, 0.4272);
}

#if defined(ARIETTA_TINY_X86)
// After the music stops, a filter that feeds back on itself decays through numbers below the
// smallest normal one, which many processors work out tens to hundreds of times slower. The
// equaliser, the de-emphasis and the loudness meter's K-weighting take them
// for zero: a second of noise, then twelve of digital silence, and the processor's sticky flag for
// "a number below the smallest normal one was worked with" stays clear. The thread's own settings
// are as they were afterwards.
TEST(Eq, NoSlowTinyNumbersAfterTheMusicStops) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 44100;
	f.channels = 2;
	f.pcm = PcmFormat::F32;
	f.bits = 32;
	const auto profile = std::make_shared<EqProfile>(parse_eq(
		"Preamp: -6 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.7\n"
		"Filter 2: ON PK Fc 15 Hz Gain -6 dB Q 0.5\nFilter 3: ON PK Fc 3500 Hz Gain 4 dB Q 3\n", "t"));
	std::vector<std::unique_ptr<Processor>> stages;
	stages.push_back(make_equaliser(f, profile));
	stages.push_back(make_deemphasis(f));
	for (const auto& stage : stages) ASSERT_NE(stage, nullptr);
	LoudnessMeter meter(f.rate, {Channel::FL, Channel::FR});

	std::mt19937 random(7);
	std::uniform_real_distribution<float> noise(-0.5f, 0.5f);
	std::vector<float> second(f.rate * 2);
	std::vector<uint8_t> out;
	const auto feed = [&] {
		for (const auto& stage : stages) {
			out.clear();
			stage->process(reinterpret_cast<const uint8_t*>(second.data()), second.size() * 4, out);
		}
		meter.add(second.data(), f.rate);
	};
	for (float& x : second) x = noise(random);
	feed();
	std::fill(second.begin(), second.end(), 0.0f);
	const unsigned before = _mm_getcsr();
	_mm_setcsr(before & ~0x3Fu);
	for (int s = 0; s < 12; ++s) feed();
	const unsigned after = _mm_getcsr();
	_mm_setcsr(before);
	EXPECT_EQ(after & 0x02u, 0u) << "a number below the smallest normal one was worked with";
	EXPECT_EQ(after & ~0x3Fu, before & ~0x3Fu) << "the thread's own settings were changed";
}
#endif

// Between two of Arietta's own stages a chain carries doubles, so that it rounds to 32-bit float
// once, at its end, and not behind every stage: the leveller, the equaliser, crossfeed and the
// resampler one after the other give what the same sums in doubles give, rounded once. Each stage
// on its own, and the chain, still hand on 32-bit float.
TEST(Stages, AChainRoundsOnceAtItsEnd) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 44100;
	f.channels = 2;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	std::mt19937 random(11);
	std::uniform_int_distribution<int> noise(-20000, 20000);
	std::vector<int16_t> samples(f.rate / 2 * 2);
	for (int16_t& s : samples) s = (int16_t)noise(random);
	const auto profile = std::make_shared<EqProfile>(parse_eq("Preamp: -3 dB\nFilter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\nFilter 2: ON LSC Fc 105 Hz Gain 3 dB Q 0.7\n", "t"));
	const CrossfeedSetting medium = crossfeed_preset("medium");
	const double level = 0.8;

	auto leveller = make_leveller(f);
	ASSERT_NE(leveller, nullptr);
	leveller->set_level(level, false, 0);
	auto eq = make_equaliser(leveller->output_format(), profile);
	auto feed = make_crossfeed(eq->output_format(), medium);
	auto resampler = make_resampler(feed->output_format(), 48000);
	for (const Processor* p : {leveller.get(), eq.get(), feed.get(), resampler.get()}) {
		ASSERT_NE(p, nullptr);
		EXPECT_EQ(p->output_format().pcm, PcmFormat::F32);
	}
	auto chain = make_chain(make_chain(make_chain(std::move(leveller), std::move(eq)), std::move(feed)), std::move(resampler));
	ASSERT_NE(chain, nullptr);
	EXPECT_EQ(chain->output_format().pcm, PcmFormat::F32);
	std::vector<uint8_t> out;
	chain->process(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * 2, out);
	chain->finish(out);
	std::vector<float> heard(out.size() / 4);
	std::memcpy(heard.data(), out.data(), heard.size() * 4);

	std::vector<double> work;
	for (const int16_t s : samples) work.push_back(s / 32768.0 * level);
	Equaliser equaliser(*profile, f.rate, 2);
	equaliser.process(work.data(), work.size() / 2);
	Crossfeed crossfeed(medium, f.rate);
	crossfeed.process(work.data(), work.size() / 2);
	Resampler resample(2, f.rate, 48000);
	std::vector<double> made;
	resample.process(work.data(), work.size() / 2, made);
	resample.finish(made);
	ASSERT_EQ(heard.size(), made.size());
	size_t differ = 0;
	for (size_t i = 0; i < made.size(); ++i) differ += heard[i] != (float)made[i];
	EXPECT_EQ(differ, 0u) << "of " << made.size() << " samples";
}

namespace {

const char* const kTwoFilters = "Preamp: -5 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5 dB Q 0.7\nFilter 2: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n";

struct Heard {
	size_t not_finite = 0;
	double rms = 0;
};

// A second of a tone at -20 dBFS through a profile.
Heard tone_through(const EqProfile& profile) {
	Equaliser eq(profile, 44100, 1);
	std::vector<double> x(44100);
	for (size_t i = 0; i < x.size(); ++i) x[i] = 0.1 * std::sin(2 * kPi * 440 * (double)i / 44100);
	eq.process(x.data(), x.size());
	Heard h;
	for (const double v : x) {
		if (std::isfinite(v)) h.rms += v * v;
		else ++h.not_finite;
	}
	h.rms = std::sqrt(h.rms / (double)x.size());
	return h;
}

}  // namespace

// A line of a profile in which a number is none ("nan", "inf", as programs write what they could not
// work out) or is no number at all is left out and counted, whichever number it is, and the rest is
// heard. One such line made every sample no number, which a card gets as full scale.
TEST(Eq, ANumberThatIsNoneIsNoFilter) {
	const Heard good = tone_through(parse_eq(kTwoFilters));
	ASSERT_EQ(good.not_finite, 0u);
	for (const char* line : {"ON PK Fc 1000 Hz Gain nan dB Q 1.0", "ON PK Fc 1000 Hz Gain -nan dB Q 1.0", "ON PK Fc 1000 Hz Gain inf dB Q 1.0", "ON PK Fc 1000 Hz Gain -inf dB Q 1.0",
	                         "ON PK Fc 1000 Hz Gain -3 dB Q nan", "ON PK Fc 1000 Hz Gain -3 dB Q inf", "ON PK Fc nan Hz Gain -3 dB Q 1.0", "ON PK Fc inf Hz Gain -3 dB Q 1.0",
	                         "ON LSC Fc 100 Hz Gain nan dB Q 0.7", "ON HSC Fc 8000 Hz Gain -inf dB Q 0.7", "ON PK Fc 1000 Hz Gain -3 dB BW Oct nan", "ON PK Fc 1000 Hz Gain -3 dB BW Oct inf",
	                         "ON PK Fc 1000 Hz Gain -3 dB Q ?", "ON LP Fc 1000 Hz Q nan", "ON PK Fc 1000 Hz Gain -3 dB Q 1e999"}) {
		const EqProfile p = parse_eq(std::string(kTwoFilters) + "Filter 3: " + line + "\n");
		const Heard h = tone_through(p);
		EXPECT_EQ(h.not_finite, 0u) << line;
		EXPECT_EQ(p.bands.size(), 2u) << line;
		EXPECT_EQ(p.passed_over, 1) << line;
		EXPECT_NEAR(h.rms, good.rms, 1e-9) << line;
	}
	// How much lower the profile says it is to be played: no filter, so nothing is counted, but it is
	// not believed either.
	for (const char* preamp : {"Preamp: nan dB\n", "Preamp: -inf dB\n", "Preamp: -5000 dB\n"}) {
		const Heard h = tone_through(parse_eq(std::string(preamp) + "Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1\n"));
		EXPECT_EQ(h.not_finite, 0u) << preamp;
		EXPECT_GT(h.rms, 0.01) << preamp;
	}
}

// Nor is a filter that raises or lowers by what none can: beyond a few thousand dB the numbers
// overflow, and below that the room made for it turns the music into silence.
// A file with other filters for each side (Equalizer APO's "Channel:") would put both on both; and one for all is read.
TEST(Eq, FiltersForOneSideAloneAreRefused) {
	const std::string left = "Filter 1: ON PK Fc 100 Hz Gain -3 dB Q 1\n", right = "Filter 1: ON PK Fc 200 Hz Gain -4 dB Q 1\n";
	std::string why;
	EqProfile p;
	const std::string sides = "Channel: L\n" + left + "Channel: R\n" + right;
	EXPECT_FALSE(read_eq(test_files::write_file("sides.txt", test_files::Bytes(sides.begin(), sides.end())), p, &why));
	EXPECT_NE(why.find("for one side alone"), std::string::npos) << why;
	EXPECT_TRUE(parse_eq("Channel: L\n" + left).bands.empty());
	EXPECT_EQ(parse_eq("Channel: all\n" + left + right).bands.size(), 2u);
	EXPECT_EQ(parse_eq("Channel: L R\r\n" + left).bands.size(), 1u);
	// A level for one side is a balance, which one level for both would lose; one of nothing says nothing.
	const std::string balance = "Channel: L\nPreamp: -8 dB\nChannel: ALL\n" + left;
	EXPECT_FALSE(read_eq(test_files::write_file("balance.txt", test_files::Bytes(balance.begin(), balance.end())), p, &why));
	EXPECT_NE(why.find("for one side alone"), std::string::npos) << why;
	EXPECT_TRUE(p.bands.empty());
	EXPECT_EQ(p.preamp_db, 0);
	EXPECT_FALSE(parse_eq("Channel: R\nPreamp: 3 dB\nChannel: ALL\n" + left).refused.empty());
	const EqProfile level = parse_eq("Preamp: -6 dB\nChannel: L\nPreamp: 0 dB\nChannel: ALL\n" + left);
	EXPECT_EQ(level.bands.size(), 1u);
	EXPECT_EQ(level.preamp_db, -6);
	EXPECT_EQ(parse_eq("Channel: all\nPreamp: -8 dB\n" + left).preamp_db, -8);
	// Both named again after a side that nothing was for.
	EXPECT_EQ(parse_eq("Channel: L\nChannel: ALL\n" + left).bands.size(), 1u);
}

// Numbers as programs write them: a comma for the decimals, or between the thousands.
TEST(Eq, ThousandsAndDecimals) {
	const auto hz = [](const std::string& fc, const std::string& gain = "-6.0") {
		const EqProfile p = parse_eq("Filter 1: ON PK Fc " + fc + " Hz Gain " + gain + " dB Q 1.4\n");
		return p.bands.empty() ? 0.0 : p.bands[0].hz;
	};
	EXPECT_DOUBLE_EQ(hz("1,000"), 1000);
	EXPECT_DOUBLE_EQ(hz("4,285"), 4285);
	EXPECT_DOUBLE_EQ(hz("1,234.5"), 1234.5);
	EXPECT_DOUBLE_EQ(hz("1\xC2\xA0""000"), 1000);
	EXPECT_DOUBLE_EQ(hz("1\xE2\x80\xAF""000"), 1000);
	EXPECT_DOUBLE_EQ(hz("1000.5"), 1000.5);
	EXPECT_DOUBLE_EQ(hz("1000,5", "-6,0"), 1000.5);
	EXPECT_DOUBLE_EQ(hz("1000,5"), 1000.5);
	const EqProfile comma = parse_eq("Preamp: -6,1 dB\nFilter 1: ON PK Fc 63,500 Hz Gain -6,0 dB Q 1,41\n");
	ASSERT_EQ(comma.bands.size(), 1u);
	EXPECT_DOUBLE_EQ(comma.bands[0].hz, 63.5);
	EXPECT_DOUBLE_EQ(comma.bands[0].gain_db, -6.0);
	EXPECT_DOUBLE_EQ(comma.bands[0].q, 1.41);
	// What is no line of the profile says nothing of how the others write their numbers: a comment, a line switched off by
	// one, what another program reads.
	for (const char* aside : {"# Preamp: -1,5 dB\n", "#Filter 2: ON PK Fc 80 Hz Gain -1,5 dB Q 1,2\n", "Copy: L=0,5*L Gain 1,5 Q 0,7\n"}) {
		const EqProfile p = parse_eq(std::string(aside) + "Filter: ON PK Fc 1,000 Hz Gain -3 dB Q 1\n");
		ASSERT_EQ(p.bands.size(), 1u) << aside;
		EXPECT_DOUBLE_EQ(p.bands[0].hz, 1000) << aside;
		const EqProfile q = parse_eq("Filter 1: ON PK Fc 63,500 Hz Gain -3,5 dB Q 1\n# Preamp: -1.5 dB, Gain 2.0 Gain 3.0\n");
		ASSERT_EQ(q.bands.size(), 1u);
		EXPECT_DOUBLE_EQ(q.bands[0].hz, 63.5);
	}
	// Read only in part, it is not the number that is there.
	EXPECT_DOUBLE_EQ(hz("1.000.5"), 0.0);
	EXPECT_DOUBLE_EQ(hz("1'000"), 0.0);
}

TEST(Eq, AnAbsurdGainIsNoFilter) {
	const Heard good = tone_through(parse_eq(kTwoFilters));
	for (const char* line : {"ON PK Fc 1000 Hz Gain 99999 dB Q 1.0", "ON PK Fc 1000 Hz Gain 5000 dB Q 1.0", "ON LSC Fc 100 Hz Gain 9000 dB Q 0.7", "ON PK Fc 1000 Hz Gain -99999 dB Q 1.0",
	                         "ON LP Fc 1000 Hz Q 1e300", "ON PK Fc 1000 Hz Gain -3 dB Q 1e-310", "ON LP Fc 1000 Hz BW Oct 1e-300"}) {
		const EqProfile p = parse_eq(std::string(kTwoFilters) + "Filter 3: " + line + "\n");
		const Heard h = tone_through(p);
		EXPECT_EQ(h.not_finite, 0u) << line;
		EXPECT_EQ(p.passed_over, 1) << line;
		EXPECT_NEAR(h.rms, good.rms, 1e-9) << line;
	}
	// What people do use stays: a deep notch, a strong shelf, a filter as narrow as they come.
	const EqProfile used = parse_eq("Filter 1: ON PK Fc 1000 Hz Gain -30 dB Q 1\nFilter 2: ON LSC Fc 60 Hz Gain 20 dB Q 0.7\nFilter 3: ON NO Fc 50 Hz Q 200\nFilter 4: ON PK Fc 40 Hz Gain -40 dB Q 0.05\n");
	EXPECT_EQ(used.bands.size(), 4u);
	EXPECT_EQ(used.passed_over, 0);
}

// The words a card of whole numbers is given behind such a profile, at full volume and below it.
TEST(Eq, WhatACardGetsBehindABrokenProfileIsMusic) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::F32;
	f.bits = 32;
	f.rate = 44100;
	f.channels = 2;
	std::vector<float> in(f.rate * 2);
	for (size_t i = 0; i < f.rate; ++i) in[2 * i] = in[2 * i + 1] = 0.1f * (float)std::sin(2 * kPi * 440 * (double)i / f.rate);
	for (const double volume : {1.0, 0.5}) {
		auto stage = make_equaliser(f, std::make_shared<EqProfile>(parse_eq(std::string(kTwoFilters) + "Filter 3: ON PK Fc 1000 Hz Gain nan dB Q 1.0\n")));
		ASSERT_TRUE(stage);
		std::vector<uint8_t> out;
		stage->process(reinterpret_cast<const uint8_t*>(in.data()), in.size() * 4, out);
		VolumeKernel k;
		k.configure(2, f.rate, VolumeKernel::Container::S32, 32);
		k.set_device_bits(32);
		k.set_gain(volume);
		k.settle();
		std::vector<int32_t> card(out.size() / 4);
		k.process(reinterpret_cast<uint8_t*>(card.data()), card.size() / 2, out.data(), PcmFormat::F32);
		const auto [low, high] = std::minmax_element(card.begin(), card.end());
		EXPECT_LT(*high / 2147483648.0, 0.25) << volume;
		EXPECT_GT(*low / 2147483648.0, -0.25) << volume;
		EXPECT_GT(*high / 2147483648.0, 0.02) << volume << ": no music at all";
	}
}
