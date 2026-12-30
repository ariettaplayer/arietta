// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The copy of what is being heard, for whoever looks at the sound: that it is the sound, that it
// is in step, and that taking it changes nothing.
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <numbers>
#include <random>
#include <regex>
#include <string>
#include <thread>

#include "engine/pcm_to_dsd.h"
#include "engine/player.h"
#include "engine/tap.h"
#include "fake_output.h"
#include "test_files.h"

using namespace arietta;

namespace {

constexpr double kPi = std::numbers::pi;

std::vector<float> tone(double hz, double rate, size_t n, double level = 1.0) {
	std::vector<float> v(n);
	for (size_t i = 0; i < n; ++i) v[i] = (float)(level * std::sin(2 * kPi * hz * (double)i / rate));
	return v;
}
double rms(const std::vector<float>& v, size_t from) {
	double sum = 0;
	for (size_t i = from; i < v.size(); ++i) sum += (double)v[i] * v[i];
	return std::sqrt(sum / (double)(v.size() - from));
}
double db(double x) { return 20 * std::log10(std::max(x, 1e-30)); }

// Feeds in pieces of changing length.
template <typename Run> void ragged(size_t total, unsigned seed, Run run) {
	std::mt19937 rng(seed);
	size_t at = 0;
	while (at < total) {
		const size_t n = std::min(total - at, (size_t)(1 + rng() % 977));
		run(at, n);
		at += n;
	}
}

AudioFormat pcm(uint32_t rate, uint32_t channels, PcmFormat f) {
	AudioFormat fmt;
	fmt.kind = SampleKind::PCM;
	fmt.rate = rate;
	fmt.channels = channels;
	fmt.pcm = f;
	fmt.bits = f == PcmFormat::S16 ? 16 : f == PcmFormat::S32 ? 24 : 32;
	return fmt;
}
AudioFormat dsd(uint32_t rate, uint32_t channels) {
	AudioFormat fmt;
	fmt.kind = SampleKind::DSD;
	fmt.rate = rate;
	fmt.channels = channels;
	fmt.bits = 1;
	return fmt;
}
std::vector<uint8_t> bytes_of(const std::vector<float>& v) {
	std::vector<uint8_t> b(v.size() * 4);
	std::memcpy(b.data(), v.data(), b.size());
	return b;
}

}  // namespace

// Every output of the app plays inside this one, so whatever an output can be asked or told has to be handed on: what is
// not answers for an output that has nothing to say. (Found 2026-12-28: `another_form` was not, and in the app alone a player on
// the network was given up after three of the forms there are for it. The tests played to it without the tap.)
TEST(TapOutput, HandsOnEverythingAnOutputHas) {
	const std::filesystem::path engine = std::filesystem::path(__FILE__).parent_path().parent_path() / "src" / "engine";
	const auto text_of = [&](const char* name) {
		std::ifstream file(engine / name);
		return std::string(std::istreambuf_iterator<char>(file), {});
	};
	const std::string output = text_of("output.h"), tap = text_of("tap.h");
	if (output.empty() || tap.empty()) GTEST_SKIP() << "the sources are not here";
	const std::regex call("\n\tvirtual [^\n(]*?(\\w+)\\(");
	int calls = 0;
	const size_t from = output.find("class Output {");
	ASSERT_NE(from, std::string::npos);
	for (std::sregex_iterator one(output.begin() + (long)from, output.end(), call), end; one != end; ++one) {
		const std::string name = (*one)[1];
		if (name == "Output") continue;                          // (its destructor)
		++calls;
		EXPECT_TRUE(std::regex_search(tap, std::regex("\\b" + name + "\\([^)]*\\)[^;{]*override"))) << name << " is not handed on";
	}
	EXPECT_GT(calls, 30);
}

TEST(Halver, KeepsWhatIsBelowAndLetsNothingFoldDown) {
	const double rate = 88200, keep = 20000;
	const size_t n = 88200;
	Halver probe(rate, keep);
	const size_t settle = probe.taps();
	for (double hz : {100.0, 1000.0, 10000.0, 19900.0}) {
		Halver h(rate, keep);
		std::vector<float> out;
		const auto in = tone(hz, rate, n, 0.5);
		h.run(in.data(), n, out);
		ASSERT_EQ(out.size(), n / 2);
		EXPECT_NEAR(db(rms(out, settle) / (0.5 / std::sqrt(2.0))), 0.0, 0.01) << hz;
	}
	// From where sound would fold to below 20 kHz, nothing comes through.
	for (double hz : {24200.0, 30000.0, 40000.0, 44000.0}) {
		Halver h(rate, keep);
		std::vector<float> out;
		const auto in = tone(hz, rate, n, 0.5);
		h.run(in.data(), n, out);
		EXPECT_LT(db(rms(out, settle) / (0.5 / std::sqrt(2.0))), -85.0) << hz;
	}
}

TEST(Halver, GivesTheSameHoweverTheInputIsCutUpAndSaysHowLateItIs) {
	const double rate = 96000;
	const size_t n = 20000;
	const auto in = tone(1000, rate, n, 0.8);
	Halver whole(rate, 21000), pieces(rate, 21000);
	std::vector<float> a, b;
	whole.run(in.data(), n, a);
	ragged(n, 5, [&](size_t at, size_t count) { pieces.run(in.data() + at, count, b); });
	ASSERT_EQ(a.size(), b.size());
	for (size_t i = 0; i < a.size(); ++i) ASSERT_EQ(a[i], b[i]) << i;
	// Sample m of what comes out is the sound at m / (rate / 2) less the delay.
	const double delay = whole.delay_seconds();
	for (size_t m = whole.taps(); m < a.size(); m += 97)
		ASSERT_NEAR(a[m], 0.8 * std::sin(2 * kPi * 1000 * ((double)m / (rate / 2) - delay)), 1e-4) << m;
}

TEST(TapFeed, TheRateItLooksWith) {
	EXPECT_EQ(TapFeed::rate_for(pcm(44100, 2, PcmFormat::S16)), 44100);
	EXPECT_EQ(TapFeed::rate_for(pcm(48000, 2, PcmFormat::S16)), 48000);
	EXPECT_EQ(TapFeed::rate_for(pcm(88200, 2, PcmFormat::S32)), 44100);
	EXPECT_EQ(TapFeed::rate_for(pcm(96000, 2, PcmFormat::S32)), 48000);
	EXPECT_EQ(TapFeed::rate_for(pcm(176400, 2, PcmFormat::S32)), 44100);
	EXPECT_EQ(TapFeed::rate_for(pcm(352800, 2, PcmFormat::S32)), 44100);
	EXPECT_EQ(TapFeed::rate_for(pcm(768000, 2, PcmFormat::F32)), 48000);
	EXPECT_EQ(TapFeed::rate_for(pcm(64000, 2, PcmFormat::S16)), 32000);
	EXPECT_EQ(TapFeed::rate_for(pcm(32000, 2, PcmFormat::S16)), 32000);
	EXPECT_EQ(TapFeed::rate_for(pcm(22050, 1, PcmFormat::S16)), 22050);
	EXPECT_EQ(TapFeed::rate_for(dsd(2822400, 2)), 44100);
	EXPECT_EQ(TapFeed::rate_for(dsd(5644800, 2)), 44100);
	EXPECT_EQ(TapFeed::rate_for(dsd(22579200, 6)), 44100);
	EXPECT_EQ(TapFeed::rate_for(dsd(3072000, 2)), 48000);
	EXPECT_EQ(TapFeed::rate_for(pcm(0, 2, PcmFormat::S16)), 0);
	EXPECT_EQ(TapFeed::rate_for(pcm(44100, 0, PcmFormat::S16)), 0);
}

// The copy with what lies above 20 kHz: from 64 kHz up, and of DSD.
TEST(TapFeed, TheWideCopyHasWhatLiesAboveTwentyKilohertz) {
	for (uint32_t rate : {22050u, 32000u, 44100u, 48000u, 50000u}) EXPECT_EQ(TapFeed::wide_rate_for(pcm(rate, 2, PcmFormat::S32)), 0) << rate;
	EXPECT_EQ(TapFeed::wide_rate_for(pcm(64000, 2, PcmFormat::S32)), 64000);
	for (uint32_t rate : {88200u, 176400u, 352800u, 705600u}) EXPECT_EQ(TapFeed::wide_rate_for(pcm(rate, 2, PcmFormat::S32)), 88200) << rate;
	for (uint32_t rate : {96000u, 192000u, 384000u, 768000u}) EXPECT_EQ(TapFeed::wide_rate_for(pcm(rate, 2, PcmFormat::S32)), 96000) << rate;
	for (uint32_t rate : {2822400u, 5644800u, 22579200u}) EXPECT_EQ(TapFeed::wide_rate_for(dsd(rate, 2)), 88200) << rate;
	EXPECT_EQ(TapFeed::wide_rate_for(dsd(3072000, 2)), 96000);
	EXPECT_EQ(TapFeed::wide_rate_for(pcm(0, 2, PcmFormat::S32)), 0);

	// 39 kHz on the left, 1 kHz on the right, whole in the wide copy and at their time; in the first one only the second.
	for (uint32_t rate : {88200u, 96000u, 192000u, 352800u}) {
		SCOPED_TRACE(rate);
		TapFeed feed(pcm(rate, 2, PcmFormat::F32));
		const size_t n = rate / 2;
		std::vector<float> in(2 * n);
		for (size_t i = 0; i < n; ++i) {
			in[2 * i] = (float)(0.5 * std::sin(2 * kPi * 39000 * (double)i / rate));
			in[2 * i + 1] = (float)(0.5 * std::sin(2 * kPi * 1000 * (double)i / rate));
		}
		const std::vector<uint8_t> bytes = bytes_of(in);
		std::vector<float> l, r, wl, wr;
		ragged(n, 11, [&](size_t at, size_t count) { feed.run(bytes.data() + at * 8, count * 8, l, r, &wl, &wr); });
		ASSERT_EQ(wl.size(), (size_t)((double)n * feed.wide_rate() / rate));
		ASSERT_EQ(wl.size(), wr.size());
		ASSERT_NEAR((double)l.size(), (double)n * feed.rate() / rate, 1);
		double worst = 0, low = 0;
		for (size_t m = 2000; m < wl.size(); ++m) {
			const double t = (double)m / feed.wide_rate() - feed.wide_delay_seconds();
			worst = std::max({worst, std::abs(wl[m] - 0.5 * std::sin(2 * kPi * 39000 * t)), std::abs(wr[m] - 0.5 * std::sin(2 * kPi * 1000 * t))});
		}
		for (size_t m = 2000; m < l.size(); ++m) {
			const double t = (double)m / feed.rate() - feed.delay_seconds();
			low = std::max({low, (double)std::abs(l[m]), std::abs(r[m] - 0.5 * std::sin(2 * kPi * 1000 * t))});
		}
		EXPECT_LT(worst, 1e-3);
		EXPECT_LT(low, 1e-3);
	}
}

// Both copies are read at the moment that is heard; where there is no wide one, it is the first again.
TEST(Tap, BothCopiesAreAtTheSameMoment) {
	for (const AudioFormat& fmt : {pcm(48000, 2, PcmFormat::F32), pcm(192000, 2, PcmFormat::F32)}) {
		SCOPED_TRACE(fmt.rate);
		Tap tap;
		tap.want(true);
		double played = 0.5;
		tap.begin(&tap, fmt, [&] { return played; });
		std::vector<float> in(2 * fmt.rate);
		for (size_t i = 0; i < fmt.rate; ++i) in[2 * i] = (float)(0.5 * std::sin(2 * kPi * 440 * (double)i / fmt.rate));
		tap.put(&tap, bytes_of(in).data(), in.size() * 4, 0);
		const TapMoment m = tap.moment(1);
		EXPECT_EQ(m.rate, 48000);
		EXPECT_EQ(m.wide_rate, fmt.rate == 48000 ? 48000 : 96000);
		const auto at = [&](bool wide) {
			const double rate = wide ? m.wide_rate : m.rate, place = wide ? m.wide_heard : m.heard;
			const auto k = (int64_t)std::floor(place);
			float l[2], r[2];
			EXPECT_TRUE(wide ? tap.read_wide(m.stretch, k, 2, l, r) : tap.read(m.stretch, k, 2, l, r)) << rate;
			return l[0] + (l[1] - l[0]) * (place - (double)k);
		};
		EXPECT_NEAR(at(false), 0.5 * std::sin(2 * kPi * 440 * played), 1e-3);
		EXPECT_NEAR(at(true), 0.5 * std::sin(2 * kPi * 440 * played), 1e-3);
		tap.end(&tap);
	}
}

TEST(TapFeed, PcmAsItIsWhereItNeedsNoBringingDown) {
	// 16 bits at 44.1 kHz: the samples themselves.
	TapFeed feed(pcm(44100, 2, PcmFormat::S16));
	EXPECT_EQ(feed.rate(), 44100);
	EXPECT_EQ(feed.delay_seconds(), 0);
	const int16_t in[] = {0, 32767, -32768, 16384, 1, -1};
	std::vector<uint8_t> bytes;
	for (int16_t v : in) {
		bytes.push_back((uint8_t)(v & 0xff));
		bytes.push_back((uint8_t)((v >> 8) & 0xff));
	}
	std::vector<float> l, r;
	feed.run(bytes.data(), bytes.size(), l, r);
	ASSERT_EQ(l.size(), 3u);
	ASSERT_EQ(r.size(), 3u);
	EXPECT_EQ(l[0], 0.0f);
	EXPECT_EQ(r[0], 32767.0f / 32768.0f);
	EXPECT_EQ(l[1], -1.0f);
	EXPECT_EQ(r[1], 0.5f);
	EXPECT_EQ(l[2], 1.0f / 32768.0f);
	EXPECT_EQ(r[2], -1.0f / 32768.0f);

	// One channel is heard from both sides.
	TapFeed mono(pcm(48000, 1, PcmFormat::F32));
	const std::vector<float> one = {0.25f, -0.5f};
	l.clear();
	r.clear();
	mono.run(bytes_of(one).data(), 8, l, r);
	EXPECT_EQ(l, one);
	EXPECT_EQ(r, one);
}

TEST(TapFeed, BadFloatingSamplesCannotPoisonTheMeters) {
	const auto check = [](auto value, PcmFormat format) {
		using Numbers = std::numeric_limits<decltype(value)>;
		const decltype(value) in[] = {Numbers::infinity(), value, -value, Numbers::quiet_NaN(), Numbers::max(), value};
		TapFeed feed(pcm(48000, 2, format));
		std::vector<float> l, r;
		feed.run(reinterpret_cast<const uint8_t*>(in), sizeof(in), l, r);
		EXPECT_EQ(l, (std::vector<float>{0, -0.5f, 0}));
		EXPECT_EQ(r, (std::vector<float>{0.5f, 0, 0.5f}));
	};
	check(0.5f, PcmFormat::F32);
	check(0.5, PcmFormat::F64);
}

TEST(TapFeed, PcmAtAHighRateIsBroughtDown) {
	const AudioFormat fmt = pcm(192000, 2, PcmFormat::S32);
	TapFeed feed(fmt);
	ASSERT_EQ(feed.rate(), 48000);
	const size_t n = 96000;
	std::vector<uint8_t> bytes(n * 8);
	for (size_t i = 0; i < n; ++i) {
		const double t = (double)i / 192000;
		const int32_t left = (int32_t)std::lround(0.5 * std::sin(2 * kPi * 1000 * t) * 2147483647.0);
		const int32_t right = (int32_t)std::lround(0.25 * std::sin(2 * kPi * 3000 * t) * 2147483647.0);
		for (int k = 0; k < 4; ++k) {
			bytes[i * 8 + (size_t)k] = (uint8_t)((uint32_t)left >> (8 * k));
			bytes[i * 8 + 4 + (size_t)k] = (uint8_t)((uint32_t)right >> (8 * k));
		}
	}
	std::vector<float> l, r;
	ragged(n, 9, [&](size_t at, size_t count) { feed.run(bytes.data() + at * 8, count * 8, l, r); });
	ASSERT_EQ(l.size(), n / 4);
	ASSERT_EQ(r.size(), n / 4);
	const double delay = feed.delay_seconds();
	EXPECT_GT(delay, 0);
	for (size_t m = 2000; m < l.size(); m += 13) {
		const double t = (double)m / 48000 - delay;
		ASSERT_NEAR(l[m], 0.5 * std::sin(2 * kPi * 1000 * t), 1e-4) << m;
		ASSERT_NEAR(r[m], 0.25 * std::sin(2 * kPi * 3000 * t), 1e-4) << m;
	}
}

TEST(TapFeed, MoreChannelsBecomeLeftAndRight) {
	// 5.1: front left, front right, centre, bass effects, two surrounds.
	const AudioFormat fmt = pcm(48000, 6, PcmFormat::F32);
	const auto one_channel = [&](uint32_t which) {
		TapFeed feed(fmt);
		std::vector<float> in(6 * 100, 0.0f);
		for (size_t i = 0; i < 100; ++i) in[i * 6 + which] = 0.5f;
		std::vector<float> l, r;
		feed.run(bytes_of(in).data(), in.size() * 4, l, r);
		return std::pair<float, float>{l.at(50), r.at(50)};
	};
	EXPECT_NEAR(one_channel(0).first, 0.5, 1e-6);            // the left one, left as it is
	EXPECT_NEAR(one_channel(0).second, 0.0, 1e-6);
	EXPECT_NEAR(one_channel(1).second, 0.5, 1e-6);
	EXPECT_NEAR(one_channel(2).first, 0.5 * std::sqrt(0.5), 1e-6);    // the middle on both sides, 3 dB down
	EXPECT_NEAR(one_channel(2).second, 0.5 * std::sqrt(0.5), 1e-6);
	EXPECT_NEAR(one_channel(3).first, 0.0, 1e-6);            // bass effects are left out, as in the mix for the ears
	EXPECT_GT(one_channel(4).first, 0.3);                    // a surround on its own side
	EXPECT_NEAR(one_channel(4).second, 0.0, 1e-6);
}

TEST(TapFeed, DsdIsLookedAtAsTheSoundItCarries) {
	// DSD made by the converter the player has: a tone on the left, silence on the right.
	PcmToDsd make(2, 44100, 2822400);
	ASSERT_TRUE(make.valid());
	const size_t n = 44100;
	std::vector<double> in(n * 2, 0.0);
	for (size_t i = 0; i < n; ++i) in[i * 2] = 0.8 * std::sin(2 * kPi * 1000 * (double)i / 44100);
	std::vector<uint8_t> bits;
	make.process(in.data(), n, bits);
	make.finish(bits);
	ASSERT_EQ(bits.size(), (size_t)2822400 / 8 * 2);

	TapFeed feed(dsd(2822400, 2));
	ASSERT_EQ(feed.rate(), 44100);
	std::vector<float> l, r;
	ragged(bits.size() / 2, 3, [&](size_t at, size_t count) { feed.run(bits.data() + at * 2, count * 2, l, r); });
	ASSERT_EQ(l.size(), n);
	// DSD is looked at 6 dB up (tap.h): full scale of the PCM, half of what the bits can carry,
	// is full scale again, so 0.8 comes back as 0.8, at the right time, with nothing else beside it
	// that could be seen.
	const double delay = feed.delay_seconds();
	double worst = 0, right = 0;
	for (size_t m = 4000; m + 4000 < n; ++m) {
		worst = std::max(worst, std::abs(l[m] - 0.8 * std::sin(2 * kPi * 1000 * ((double)m / 44100 - delay))));
		right = std::max(right, (double)std::abs(r[m]));
	}
	EXPECT_LT(db(worst), -60.0);
	EXPECT_LT(db(right), -80.0);

	// DSD silence is silence, to the last digit, once the filters hold nothing else.
	TapFeed quiet(dsd(2822400, 2));
	const std::vector<uint8_t> silence(44100 * 2, 0x69);
	l.clear();
	r.clear();
	quiet.run(silence.data(), silence.size(), l, r);
	for (size_t m = 2000; m < l.size(); ++m) ASSERT_LT(std::abs(l[m]), 1e-6f) << m;
}

namespace {

// A stream in which every sample says where it is: left n / 1e6, right the same below zero.
std::vector<uint8_t> ramp(size_t from, size_t frames) {
	std::vector<float> v(frames * 2);
	for (size_t i = 0; i < frames; ++i) {
		v[i * 2] = (float)(from + i) * 1e-6f;
		v[i * 2 + 1] = -(float)(from + i) * 1e-6f;
	}
	return bytes_of(v);
}

struct TapRig {
	std::shared_ptr<fake::State> state = std::make_shared<fake::State>();
	std::shared_ptr<Tap> tap = std::make_shared<Tap>();
	TapOutput out{std::make_unique<fake::Output>(state), tap};
	std::atomic<bool> abort{false};
	const AudioFormat fmt = pcm(48000, 2, PcmFormat::F32);
	size_t written = 0;

	TapRig() { state->manual = true; }
	void write(size_t frames) {
		const auto bytes = ramp(written, frames);
		ASSERT_TRUE(out.write(bytes.data(), bytes.size(), abort));
		written += frames;
	}
	void play(size_t frames) { ASSERT_EQ(state->play(frames * 8), frames * 8); }
	float left_at(uint64_t stretch, int64_t at) {
		float l = 0, r = 0;
		tap->read(stretch, at, 1, &l, &r);
		EXPECT_EQ(r, -l);
		return l;
	}
};

}  // namespace

TEST(Tap, SaysWhereTheListenerIsAndShowsBothSidesOfThatMoment) {
	TapRig rig;
	rig.tap->want(true);
	std::string why;
	ASSERT_TRUE(rig.out.open(rig.fmt, &why));
	EXPECT_EQ(rig.tap->moment(10.0).stretch, 0u);          // nothing written yet: nothing to look at
	rig.write(48000);
	rig.play(12000);

	TapMoment m = rig.tap->moment(10.0);
	ASSERT_NE(m.stretch, 0u);
	EXPECT_EQ(m.rate, 48000);
	EXPECT_EQ(m.have, 48000);
	EXPECT_FALSE(m.paused);
	EXPECT_FALSE(m.dsd);
	EXPECT_NEAR(m.heard, 12000, 1e-6);
	// What was heard, what is heard, and what will be.
	EXPECT_EQ(rig.left_at(m.stretch, 11000), 11000e-6f);
	EXPECT_EQ(rig.left_at(m.stretch, 12000), 12000e-6f);
	EXPECT_EQ(rig.left_at(m.stretch, 40000), 40000e-6f);
	// Before the beginning and behind what there is: silence.
	EXPECT_EQ(rig.left_at(m.stretch, -5), 0.0f);
	EXPECT_EQ(rig.left_at(m.stretch, 48000), 0.0f);

	// Between two reports of the output the place moves on with the clock ...
	rig.play(960);                                          // 20 ms more, said at once
	EXPECT_NEAR(rig.tap->moment(10.02).heard, 12960, 1e-6);
	EXPECT_NEAR(rig.tap->moment(10.03).heard, 12960 + 480, 1e-6);
	// ... but not away from an output that stands still.
	EXPECT_LT(rig.tap->moment(10.4).heard, 12960 + 0.04 * 48000);
	// A pause holds it where the output is.
	rig.out.set_paused(true);
	m = rig.tap->moment(10.5);
	EXPECT_TRUE(m.paused);
	EXPECT_NEAR(m.heard, 12960, 1e-6);
	EXPECT_NEAR(rig.tap->moment(12.0).heard, 12960, 1e-6);
	rig.out.set_paused(false);
	EXPECT_NEAR(rig.tap->moment(12.1).heard, 12960, 1e-6);
}

TEST(Tap, AJumpBeginsAnotherStretch) {
	TapRig rig;
	rig.tap->want(true);
	std::string why;
	ASSERT_TRUE(rig.out.open(rig.fmt, &why));
	rig.write(48000);
	rig.play(4800);
	const TapMoment before = rig.tap->moment(1.0);
	ASSERT_NE(before.stretch, 0u);

	rig.out.discard();
	EXPECT_EQ(rig.tap->moment(1.1).stretch, 0u);           // nothing is heard until something new is written
	float l = 1, r = 1;
	EXPECT_FALSE(rig.tap->read(before.stretch, 4800, 1, &l, &r));
	EXPECT_EQ(l, 0.0f);

	rig.written = 200000;                                   // the music from another place
	rig.write(9600);
	const TapMoment after = rig.tap->moment(1.2);
	ASSERT_NE(after.stretch, 0u);
	EXPECT_NE(after.stretch, before.stretch);
	EXPECT_EQ(after.have, 9600);
	EXPECT_NEAR(after.heard, 0, 1e-6);                      // the first of the new audio is what is heard next
	EXPECT_EQ(rig.left_at(after.stretch, 0), 200000e-6f);
	EXPECT_EQ(rig.left_at(after.stretch, -1), 0.0f);        // not what was dropped
	rig.play(960);
	EXPECT_NEAR(rig.tap->moment(1.22).heard, 960, 1e-6);

	rig.out.close();
	EXPECT_EQ(rig.tap->moment(1.4).stretch, 0u);
}

TEST(Tap, ComputesNothingWhileNobodyLooksAndShowsWhatIsHeardWhenALookBegins) {
	TapRig rig;
	std::string why;
	ASSERT_TRUE(rig.out.open(rig.fmt, &why));
	rig.write(96000);                                       // two seconds written ...
	rig.play(52800);                                        // ... of which 1.1 heard
	EXPECT_EQ(rig.tap->moment(1.0).stretch, 0u);
	float l = 1, r = 1;
	EXPECT_FALSE(rig.tap->read(1, 0, 1, &l, &r));

	// Somebody begins to look in the middle of a stream: what is heard is there at once, and
	// a second before it (kLookBack), from the bytes kept meanwhile.
	rig.tap->want(true);
	TapMoment m = rig.tap->moment(1.1);
	ASSERT_NE(m.stretch, 0u);
	EXPECT_EQ(m.have, 96000 - 4800);
	EXPECT_NEAR(m.heard, 48000, 1e-6);
	EXPECT_FLOAT_EQ(rig.left_at(m.stretch, (int64_t)m.heard), 52800e-6f);
	EXPECT_FLOAT_EQ(rig.left_at(m.stretch, 0), 4800e-6f);
	EXPECT_EQ(rig.left_at(m.stretch, -1), 0.0f);
	rig.write(48000);                                       // and on without a seam
	EXPECT_FLOAT_EQ(rig.left_at(m.stretch, 96000 - 4800), 96000e-6f);
	rig.play(48000);
	m = rig.tap->moment(1.2);
	EXPECT_NEAR(m.heard, 96000, 1e-6);
	EXPECT_FLOAT_EQ(rig.left_at(m.stretch, 96000), 100800e-6f);

	rig.tap->want(false);
	EXPECT_EQ(rig.tap->moment(1.3).stretch, 0u);
	EXPECT_FALSE(rig.tap->read(m.stretch, 4800, 1, &l, &r));

	// After a jump what was kept is forgotten: a look then begins with what comes next.
	rig.out.discard();
	rig.tap->want(true);
	EXPECT_EQ(rig.tap->moment(1.4).stretch, 0u);
}

// The app keeps one tap and gives it to every output it makes: when the listener chooses
// another output, the old one may still be closing while the new one plays.
TEST(Tap, OneTapHandedFromAnOutputToTheNext) {
	TapRig old_one;
	old_one.tap->want(true);
	std::string why;
	ASSERT_TRUE(old_one.out.open(old_one.fmt, &why));
	old_one.write(4800);
	// The next output, on the same tap.
	auto state = std::make_shared<fake::State>();
	state->manual = true;
	auto next = std::make_unique<TapOutput>(std::make_unique<fake::Output>(state), old_one.tap);
	ASSERT_TRUE(next->open(old_one.fmt, &why));
	const auto bytes = ramp(700000, 9600);
	ASSERT_TRUE(next->write(bytes.data(), bytes.size(), old_one.abort));
	const TapMoment m = old_one.tap->moment(1.0);
	ASSERT_NE(m.stretch, 0u);
	EXPECT_EQ(m.have, 9600);
	// What the old one still does is nobody's business.
	old_one.write(4800);
	old_one.out.discard();
	old_one.out.set_paused(true);
	old_one.out.close();
	const TapMoment after = old_one.tap->moment(1.1);
	EXPECT_EQ(after.stretch, m.stretch);
	EXPECT_EQ(after.have, 9600);
	EXPECT_FALSE(after.paused);
	EXPECT_EQ(old_one.left_at(after.stretch, 0), 700000e-6f);
	next.reset();
	EXPECT_EQ(old_one.tap->moment(1.2).stretch, 0u);
}

TEST(Tap, IsLongEnoughForAPlayerThatIsFarBehind) {
	// Forty seconds written, nothing played: the last thirty-two are there.
	TapRig rig;
	rig.tap->want(true);
	std::string why;
	ASSERT_TRUE(rig.out.open(rig.fmt, &why));
	for (int i = 0; i < 40; ++i) rig.write(48000);
	const TapMoment m = rig.tap->moment(1.0);
	EXPECT_EQ(m.have, 40 * 48000);
	EXPECT_EQ(rig.left_at(m.stretch, 40 * 48000 - 1), (float)(40 * 48000 - 1) * 1e-6f);
	EXPECT_EQ(rig.left_at(m.stretch, 8 * 48000), (float)(8 * 48000) * 1e-6f);
	EXPECT_EQ(rig.left_at(m.stretch, 8 * 48000 - 1), 0.0f);     // forgotten
	// Reads across the wrap and both edges of the available data.
	for (int second : {8, 32, 40}) {
		float l[8], r[8];
		const int start = second * 48000 - 4;
		ASSERT_TRUE(rig.tap->read(m.stretch, start, 8, l, r));
		for (int i = 0; i < 8; ++i) {
			const int at = start + i;
			const float sample = at >= 8 * 48000 && at < 40 * 48000 ? float(at) * 1e-6f : 0.f;
			EXPECT_EQ(l[i], sample);
			EXPECT_EQ(r[i], -sample);
		}
	}
}

// Through the player: the copy is what the output is given, across a change of track without a
// break, and anew after a jump; and the output gets what it gets without a tap.
TEST(Tap, ThroughThePlayerItIsWhatTheOutputIsGiven) {
	using test_files::Bytes;
	const unsigned rate = 8000;
	const auto track = [&](const std::string& name, double seconds, unsigned seed) {
		std::mt19937 rng(seed);
		Bytes audio((size_t)(seconds * rate) * 2);
		for (auto& b : audio) b = (uint8_t)rng();
		return std::pair<TrackRef, Bytes>{{test_files::write_file(name, test_files::wav(1, rate, 16, audio))}, audio};
	};
	const auto a = track("tap-a.wav", 1.0, 71), b = track("tap-b.wav", 2.0, 72);
	const auto sample = [](const Bytes& audio, size_t i) { return (float)(int16_t)(uint16_t)(audio[i * 2] | (audio[i * 2 + 1] << 8)) / 32768.0f; };

	auto state = std::make_shared<fake::State>();
	state->manual = true;
	auto tap = std::make_shared<Tap>();
	tap->want(true);
	Player player{std::make_unique<TapOutput>(std::make_unique<fake::Output>(state), tap)};
	std::atomic<bool> done{false};
	std::thread thread([&] {
		player.run(std::vector<TrackRef>{a.first, b.first});
		done = true;
	});
	const auto wait_for = [](const std::function<bool()>& what) {
		for (int i = 0; i < 5000; ++i) {
			if (what()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return what();
	};
	ASSERT_TRUE(wait_for([&] { return state->written_bytes() >= 3 * rate * 2; }));
	ASSERT_EQ(state->play(7900 * 2), 7900u * 2);
	TapMoment m = tap->moment(0.0);
	ASSERT_NE(m.stretch, 0u);
	EXPECT_EQ(m.rate, rate);
	EXPECT_NEAR(m.heard, 7900, 1e-6);
	EXPECT_EQ(m.have, 3 * rate);
	// A window over the change of track: the end of the first, the beginning of the second.
	std::vector<float> l(200), r(200);
	ASSERT_TRUE(tap->read(m.stretch, 7900, 200, l.data(), r.data()));
	for (size_t i = 0; i < 200; ++i) {
		const float is = i < 100 ? sample(a.second, 7900 + i) : sample(b.second, i - 100);
		ASSERT_EQ(l[i], is) << i;
		ASSERT_EQ(r[i], is) << i;
	}

	// A jump: half a second into the second track (the first has been heard out meanwhile).
	ASSERT_EQ(state->play(200 * 2), 200u * 2);
	player.seek_to(0.5);
	ASSERT_TRUE(wait_for([&] { return state->discard_count() == 1; }));
	ASSERT_TRUE(wait_for([&] { return state->queued_bytes() >= 1000 * 2; }));
	const TapMoment after = tap->moment(0.1);
	ASSERT_NE(after.stretch, 0u);
	EXPECT_NE(after.stretch, m.stretch);
	EXPECT_NEAR(after.heard, 0, 1e-6);
	ASSERT_TRUE(tap->read(after.stretch, 0, 200, l.data(), r.data()));
	for (size_t i = 0; i < 200; ++i) ASSERT_EQ(l[i], sample(b.second, 4000 + i)) << i;

	ASSERT_TRUE(wait_for([&] {
		state->play(SIZE_MAX);
		return done.load();
	}));
	thread.join();
	EXPECT_EQ(tap->moment(0.2).stretch, 0u);
	// The output got the files' own bytes.
	const auto streams = state->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	Bytes expected = a.second;
	expected.insert(expected.end(), b.second.begin(), b.second.begin() + 100 * 2);
	expected.insert(expected.end(), b.second.begin() + 4000 * 2, b.second.end());
	EXPECT_EQ(streams[0].heard, expected);
}

namespace {

// An output that notes what it is told, for what the wrapper must pass on.
class Noting final : public arietta::Output {
public:
	int bits = -99;
	bool open(const AudioFormat& fmt, std::string*) override { fmt_ = fmt; return true; }
	bool accepts_double_pcm() const override { return true; }
	void set_float_bits(int b) override { bits = b; Output::set_float_bits(b); }
	void close() override {}
	bool is_open() const override { return true; }
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t*, size_t, const std::atomic<bool>&) override { return true; }
	void finish() override {}
	bool finished() const override { return true; }
	void discard() override {}
	void set_paused(bool) override {}
	double bytes_per_second() const override { return 1; }
	uint64_t written_bytes() const override { return 0; }
	uint64_t played_bytes() const override { return 0; }
	bool failed() const override { return false; }
	std::string last_error() const override { return {}; }
	bool needs_layout_update() const override { return true; }
	bool takes_dsd_again() const override { return true; }
	std::string moved() const override { return "elsewhere"; }
	double steady_after() const override { return 77; }
	OutputPath path() const override { return {}; }
	AudioFormat fmt_;
};

}  // namespace

// Doubles (what the stages hand to an output that rounds by itself) are looked at as they came.
TEST(TapFeed, DoublesAreReadAsTheyCame) {
	TapFeed feed(pcm(48000, 2, PcmFormat::F64));
	const std::vector<double> in = {0.25, -0.5, 1.0 / 3, -0.125};
	std::vector<uint8_t> bytes(in.size() * 8);
	std::memcpy(bytes.data(), in.data(), bytes.size());
	std::vector<float> l, r;
	feed.run(bytes.data(), bytes.size(), l, r);
	ASSERT_EQ(l.size(), 2u);
	EXPECT_EQ(l[0], 0.25f);
	EXPECT_EQ(r[0], -0.5f);
	EXPECT_EQ(l[1], (float)(1.0 / 3));
	EXPECT_EQ(r[1], -0.125f);
}

// The wrapper is the output it wraps in everything the player asks of an output: until it passed
// the depth that floats are brought to on, an output behind the tap rounded to its own.
TEST(TapOutput, IsTheOutputItWrapsInWhatThePlayerAsks) {
	auto inner = std::make_unique<Noting>();
	Noting* noting = inner.get();
	TapOutput out(std::move(inner), std::make_shared<Tap>());
	out.set_float_bits(16);
	EXPECT_EQ(noting->bits, 16);
	EXPECT_TRUE(out.accepts_double_pcm());
	EXPECT_TRUE(out.needs_layout_update());
	EXPECT_TRUE(out.takes_dsd_again());
	EXPECT_EQ(out.moved(), "elsewhere");
	EXPECT_EQ(out.steady_after(), 77);
}
