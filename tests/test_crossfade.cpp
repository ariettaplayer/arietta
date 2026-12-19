// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The crossfade stage on its own: what is held goes out as it is unless something is laid over
// it; laid over, the two gains add up to one; integers are dithered, floats exact.
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <numbers>
#include <random>

#include "engine/crossfade.h"

using namespace arietta;

namespace {

AudioFormat pcm(PcmFormat kind, unsigned bits, unsigned channels = 2, unsigned rate = 8000) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = kind;
	f.bits = bits;
	f.channels = channels;
	f.rate = rate;
	return f;
}

std::vector<uint8_t> floats(const std::vector<float>& v) {
	std::vector<uint8_t> out(v.size() * 4);
	std::memcpy(out.data(), v.data(), out.size());
	return out;
}

std::vector<float> as_floats(const std::vector<uint8_t>& v) {
	std::vector<float> out(v.size() / 4);
	std::memcpy(out.data(), v.data(), v.size());
	return out;
}

double gain_in(size_t frame, size_t frames) { return 0.5 - 0.5 * std::cos(std::numbers::pi * ((double)frame + 0.5) / (double)frames); }

}  // namespace

TEST(Crossfade, WhatIsHeldGoesOutAsItIsWithoutANextTrack) {
	Crossfader x;
	EXPECT_TRUE(x.idle());
	const std::vector<uint8_t> a{1, 2, 3, 4, 5, 6, 7, 8};
	x.hold(a.data(), a.size());
	EXPECT_FALSE(x.idle());
	std::vector<uint8_t> out;
	x.give_up_front(5, 4, out);                       // whole frames only
	EXPECT_EQ(out, (std::vector<uint8_t>{1, 2, 3, 4}));
	x.release(out);
	EXPECT_EQ(out, a);
	EXPECT_TRUE(x.idle());
}

TEST(Crossfade, KeepsDoublesUntilDeviceConversion) {
	const AudioFormat f = pcm(PcmFormat::F64, 64, 1);
	const size_t frames = 1000;
	std::vector<double> a(frames, 0.75 + 1e-10), b(frames, -0.25);
	Crossfader x;
	x.hold(reinterpret_cast<const uint8_t*>(a.data()), frames * sizeof(double));
	ASSERT_EQ(x.begin(f, 0), frames * sizeof(double));
	std::vector<uint8_t> out;
	x.mix(reinterpret_cast<const uint8_t*>(b.data()), frames * sizeof(double), out);
	ASSERT_EQ(out.size(), frames * sizeof(double));
	for (size_t i = 0; i < frames; ++i) {
		double v;
		std::memcpy(&v, out.data() + i * sizeof(double), sizeof(double));
		const double in = gain_in(i, frames);
		ASSERT_NEAR(v, a[i] * (1 - in) + b[i] * in, 1e-14) << i;
	}
}

TEST(Crossfade, TheGainsAddUpToOneAndFloatsAreExact) {
	const AudioFormat f = pcm(PcmFormat::F32, 24, 1);
	const size_t frames = 1000;
	std::vector<float> a(frames, 0.75f), b(frames + 500, -0.25f);
	Crossfader x;
	x.hold(floats(a).data(), frames * 4);
	EXPECT_EQ(x.begin(f, 0), frames * 4);
	EXPECT_TRUE(x.mixing());
	// In pieces of odd sizes, as the stages hand them out.
	const std::vector<uint8_t> next = floats(b);
	std::vector<uint8_t> out;
	for (size_t at = 0; at < next.size();) {
		const size_t take = std::min<size_t>(4 * 37, next.size() - at);
		x.mix(next.data() + at, take, out);
		at += take;
	}
	EXPECT_FALSE(x.mixing());
	const std::vector<float> got = as_floats(out);
	ASSERT_EQ(got.size(), b.size());                    // as long as the next track: the fade is laid over its beginning
	for (size_t i = 0; i < frames; ++i) {
		const double in = gain_in(i, frames);
		ASSERT_NEAR(got[i], 0.75 * (1 - in) + -0.25 * in, 1e-6) << i;
	}
	EXPECT_NEAR(got[0], 0.75, 1e-5);                    // it begins as the end of the one before ...
	EXPECT_NEAR(got[frames - 1], -0.25, 1e-5);          // ... and ends as the next
	for (size_t i = frames; i < got.size(); ++i) ASSERT_EQ(got[i], -0.25f);   // then the next as it is
}

TEST(Crossfade, WhatTheStagesStillHeldOfTheTrackBeforeIsPartOfIt) {
	// The stages give out the end of the track before when the next goes in: those frames belong
	// to what fades out, and the next is laid over from the first held frame on.
	const AudioFormat f = pcm(PcmFormat::F32, 24, 1);
	Crossfader x;
	const std::vector<float> a(100, 1.0f), rest(20, 1.0f), b(400, 0.0f);
	x.hold(floats(a).data(), a.size() * 4);
	EXPECT_EQ(x.begin(f, rest.size() * 4), 120u * 4);
	std::vector<uint8_t> in = floats(rest), more = floats(b), out;
	in.insert(in.end(), more.begin(), more.end());
	x.mix(in.data(), in.size(), out);
	const std::vector<float> got = as_floats(out);
	ASSERT_EQ(got.size(), 400u);
	for (size_t i = 0; i < 120; ++i) ASSERT_NEAR(got[i], 1.0 - gain_in(i, 120), 1e-6) << i;
	for (size_t i = 120; i < 400; ++i) ASSERT_EQ(got[i], 0.0f);
}

TEST(Crossfade, IntegersAreDitheredAndNeverGoOverFullScale) {
	// 16 bits at full scale both ways: the sum stays within the range, and the error of each
	// sample is the dither's (within one and a half steps).
	const AudioFormat f = pcm(PcmFormat::S16, 16, 2);
	const size_t frames = 4000;
	std::vector<uint8_t> a(frames * 4), b(frames * 4);
	std::mt19937 rng(7);
	std::vector<int16_t> av(frames * 2), bv(frames * 2);
	for (size_t i = 0; i < frames * 2; ++i) {
		av[i] = i % 7 == 0 ? (int16_t)32767 : (int16_t)(int)(rng() % 65536 - 32768);
		bv[i] = i % 5 == 0 ? (int16_t)-32768 : (int16_t)(int)(rng() % 65536 - 32768);
		a[2 * i] = (uint8_t)av[i];
		a[2 * i + 1] = (uint8_t)((uint16_t)av[i] >> 8);
		b[2 * i] = (uint8_t)bv[i];
		b[2 * i + 1] = (uint8_t)((uint16_t)bv[i] >> 8);
	}
	Crossfader x;
	x.hold(a.data(), a.size());
	x.begin(f, 0);
	std::vector<uint8_t> out;
	x.mix(b.data(), b.size(), out);
	ASSERT_EQ(out.size(), b.size());
	for (size_t i = 0; i < frames * 2; ++i) {
		const int16_t got = (int16_t)((uint16_t)out[2 * i] | (uint16_t)out[2 * i + 1] << 8);
		const double in = gain_in(i / 2, frames);
		const double want = (av[i] * (1 - in) + bv[i] * in);
		ASSERT_LE(std::abs(got - want), 1.5 + 1e-9) << i;
	}

	// 24 bits in 32: dithered at 24 bits, the low byte left empty.
	const AudioFormat g = pcm(PcmFormat::S32, 24, 1);
	std::vector<uint8_t> c(400 * 4), d(400 * 4), out2;
	for (size_t i = 0; i < 400; ++i) {
		const int32_t v = (int32_t)((uint32_t)(int32_t)(i * 1000 - 200000) << 8), w = (int32_t)((uint32_t)(int32_t)(300000 - (int32_t)i * 900) << 8);
		std::memcpy(c.data() + 4 * i, &v, 4);
		std::memcpy(d.data() + 4 * i, &w, 4);
	}
	Crossfader y;
	y.hold(c.data(), c.size());
	y.begin(g, 0);
	y.mix(d.data(), d.size(), out2);
	for (size_t i = 0; i < 400; ++i) {
		int32_t v;
		std::memcpy(&v, out2.data() + 4 * i, 4);
		EXPECT_EQ(v & 0xFF, 0) << i;
		const double in = gain_in(i, 400);
		const double want = ((double)(int32_t)(i * 1000 - 200000) * (1 - in) + (300000.0 - (double)i * 900) * in);
		ASSERT_LE(std::abs((v >> 8) - want), 1.5 + 1e-9) << i;
	}
}

TEST(Crossfade, ANextTrackThatEndsFirstLeavesTheFadeOutToEndAlone) {
	const AudioFormat f = pcm(PcmFormat::F32, 24, 1);
	Crossfader x;
	const std::vector<float> a(200, 0.5f), b(50, 0.0f);
	x.hold(floats(a).data(), a.size() * 4);
	x.begin(f, 0);
	std::vector<uint8_t> out;
	x.mix(floats(b).data(), b.size() * 4, out);
	EXPECT_TRUE(x.mixing());
	x.release(out);
	EXPECT_TRUE(x.idle());
	const std::vector<float> got = as_floats(out);
	ASSERT_EQ(got.size(), 200u);
	for (size_t i = 0; i < 200; ++i) ASSERT_NEAR(got[i], 0.5 * (1 - gain_in(i, 200)), 1e-6) << i;
}

TEST(Crossfade, OnlyPcm) {
	EXPECT_TRUE(can_crossfade(pcm(PcmFormat::S16, 16)));
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	EXPECT_FALSE(can_crossfade(dsd));
	AudioFormat coded = pcm(PcmFormat::S16, 16);
	coded.kind = SampleKind::Coded;
	EXPECT_FALSE(can_crossfade(coded));
}
