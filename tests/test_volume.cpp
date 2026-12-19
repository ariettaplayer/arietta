// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The volume stage: untouched at full volume, exact levels below it, detail kept under the last
// bit, no steps when the volume changes.
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "engine/output_ring.h"
#include "engine/volume.h"

using namespace arietta;
using Container = VolumeKernel::Container;

namespace {

constexpr uint32_t kRate = 48000;
constexpr double kPi = 3.14159265358979323846;

// A tone in 32-bit samples (two channels alike), full scale = 1.0.
std::vector<uint8_t> tone32(double amplitude, double hz, size_t frames) {
	std::vector<uint8_t> out(frames * 8);
	for (size_t i = 0; i < frames; ++i) {
		const auto v = (int32_t)std::lrint(amplitude * std::sin(2 * kPi * hz * (double)i / kRate) * 2147483648.0);
		std::memcpy(out.data() + i * 8, &v, 4);
		std::memcpy(out.data() + i * 8 + 4, &v, 4);
	}
	return out;
}

int32_t at32(const std::vector<uint8_t>& b, size_t sample) {
	int32_t v;
	std::memcpy(&v, b.data() + sample * 4, 4);
	return v;
}

// Level of a tone in dB below full scale, from the left channel of 32-bit samples.
double level_db(const std::vector<uint8_t>& b, double hz, size_t first_frame = 0) {
	const size_t frames = b.size() / 8;
	double s = 0, c = 0;
	size_t n = 0;
	for (size_t i = first_frame; i < frames; ++i, ++n) {
		const double x = at32(b, i * 2) / 2147483648.0;
		s += x * std::sin(2 * kPi * hz * (double)i / kRate);
		c += x * std::cos(2 * kPi * hz * (double)i / kRate);
	}
	return 20 * std::log10(2 * std::hypot(s, c) / (double)n);
}

// The stage, fed in pieces of the size a sound device asks for.
void run(VolumeKernel& k, std::vector<uint8_t>& b, size_t frame_bytes, size_t piece = 480) {
	for (size_t at = 0; at < b.size(); at += piece * frame_bytes) k.process(b.data() + at, std::min(piece, (b.size() - at) / frame_bytes));
}

}  // namespace

TEST(Volume, QueuedPeaksKeepTheirHeadroomAcrossWrapAndGainChanges) {
	AudioFormat f;
	f.pcm = PcmFormat::F64;
	f.channels = 2;
	f.bits = 64;
	OutputRing ring;
	ring.configure(8, f, true, 7);
	ASSERT_EQ(ring.size(), 7u * 8);
	const std::vector<double> in = {1.25, -1.25, 0.75, -0.75, 0.5, -0.5, 1.5, -1.5};
	const uint64_t start = 6 * 8;
	ASSERT_EQ(ring.write(start, reinterpret_cast<const uint8_t*>(in.data()), 4 * 8), in.size() * sizeof(double));
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 32);
	k.set_device_bits(32);
	std::vector<uint8_t> out(4 * 8);
	ring.read(start, out.data(), 4, &k);
	EXPECT_EQ(at32(out, 0), INT32_MAX);
	EXPECT_EQ(at32(out, 1), INT32_MIN);
	// The same queued audio after a pause. Only the rendered copy was clipped.
	k.set_gain(0.5);
	k.settle();
	ring.read(start, out.data(), 4, &k);
	for (size_t i = 0; i < in.size(); ++i) EXPECT_EQ(at32(out, i), int32_t(in[i] * 1073741824.0));
}

TEST(Volume, FloatToPackedIntegerAppliesGainBeforeDither) {
	AudioFormat f;
	f.pcm = PcmFormat::F32;
	f.channels = 1;
	f.bits = 32;
	OutputRing ring;
	ring.configure(3, f, true, 5);
	const float in[] = {1.25f, -1.25f, 0.25f, -0.25f};
	ASSERT_EQ(ring.write(12, reinterpret_cast<const uint8_t*>(in), 12), sizeof(in));
	VolumeKernel k;
	k.configure(1, kRate, Container::S24_3, 32);
	k.set_device_bits(24);
	k.set_gain(0.5);
	k.settle();
	uint8_t out[12];
	ring.read(12, out, 4, &k);
	for (size_t i = 0; i < 4; ++i) {
		const auto* p = out + 3 * i;
		const int32_t v = int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24);
		EXPECT_NEAR(v / 2147483648.0, in[i] * 0.5, 0.00001);
	}
}

TEST(Volume, FullVolumeTouchesNothing) {
	std::mt19937 rng(1);
	for (Container c : {Container::S16, Container::S24_3, Container::S32, Container::F32}) {
		const size_t width = c == Container::S16 ? 2 : c == Container::S24_3 ? 3 : 4;
		std::vector<uint8_t> audio(480 * 2 * width);
		for (auto& v : audio) v = (uint8_t)rng();
		const std::vector<uint8_t> before = audio;
		VolumeKernel k;
		k.configure(2, kRate, c, c == Container::S16 ? 16 : 24);
		k.set_device_bits(c == Container::S16 ? 16 : 24);
		EXPECT_FALSE(k.process(audio.data(), 480));
		EXPECT_EQ(audio, before);
		EXPECT_EQ(k.working_bits(), 0u);
	}
}

// 32-bit integer audio through a way that carries 24 bits exactly (PipeWire's float mixer) to a
// card that takes 32: at full volume nothing is done to it (the owner's decision of 2026-12-11:
// what float keeps of it, it keeps); turned down, it is brought to the 24-bit grid as before. A
// device of 16 bits still gets its reduction at full volume. Until then the cap of 24 counted as
// the device's bits, and such audio was dithered to 24 bits at full volume.
TEST(Volume, ThirtyTwoBitsAtFullVolumeThroughAWayOf24AreLeftAlone) {
	std::mt19937 rng(3);
	std::vector<uint8_t> audio(480 * 2 * 4);
	for (auto& v : audio) v = (uint8_t)rng();
	const std::vector<uint8_t> before = audio;
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 32);
	k.set_carry_bits(24);
	k.set_device_bits(32);
	EXPECT_FALSE(k.reducing());
	EXPECT_FALSE(k.process(audio.data(), 480));
	EXPECT_EQ(audio, before);
	EXPECT_EQ(k.working_bits(), 0u);
	// The device's bits not known yet: nothing is reduced on a guess.
	VolumeKernel unknown;
	unknown.configure(2, kRate, Container::S32, 32);
	unknown.set_carry_bits(24);
	EXPECT_FALSE(unknown.process(audio.data(), 480));
	EXPECT_EQ(audio, before);
	// Turned down: on the 24-bit grid.
	k.set_gain(0.5);
	k.settle();
	EXPECT_TRUE(k.process(audio.data(), 480));
	EXPECT_EQ(k.working_bits(), 24u);
	bool only_24_bits = true;
	for (size_t i = 0; i < audio.size() / 4; ++i) only_24_bits = only_24_bits && (at32(audio, i) & 0xFF) == 0;
	EXPECT_TRUE(only_24_bits);
	// A device of 16 bits: reduced at full volume, as before.
	VolumeKernel small;
	small.configure(2, kRate, Container::S32, 32);
	small.set_carry_bits(24);
	small.set_device_bits(16);
	EXPECT_TRUE(small.reducing());
	std::vector<uint8_t> more = before;
	EXPECT_TRUE(small.process(more.data(), 480));
	EXPECT_EQ(small.working_bits(), 16u);
}

TEST(Volume, TheLevelIsExact) {
	// A tone 20 dB below full scale at half volume: 26.02 dB below, in 24 bits for a 24-bit device.
	std::vector<uint8_t> audio = tone32(0.1, 1000, kRate);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(24);
	k.set_gain(0.5);
	k.settle();
	run(k, audio, 8);
	EXPECT_NEAR(level_db(audio, 1000), -26.0206, 0.01);
	EXPECT_EQ(k.working_bits(), 24u);
	bool only_24_bits = true;
	for (size_t i = 0; i < audio.size() / 4; ++i) only_24_bits = only_24_bits && (at32(audio, i) & 0xFF) == 0;
	EXPECT_TRUE(only_24_bits);
}

TEST(Volume, WhatFallsBelowTheLastBitIsKept) {
	// 16-bit audio on a 16-bit device, turned down 46 dB: a tone at -60 dB lands at -106 dB, far
	// below the last of 16 bits (-96 dB). Without dither it would be gone; with it, it is there.
	std::vector<uint8_t> audio(kRate * 4 * 2 * 2);
	for (size_t i = 0; i < audio.size() / 4; ++i) {
		const auto v = (int16_t)std::lrint(0.001 * std::sin(2 * kPi * 1000 * (double)i / kRate) * 32768.0);
		std::memcpy(audio.data() + i * 4, &v, 2);
		std::memcpy(audio.data() + i * 4 + 2, &v, 2);
	}
	VolumeKernel k;
	k.configure(2, kRate, Container::S16, 16);
	k.set_device_bits(16);
	k.set_gain(std::pow(10.0, -46.0 / 20));
	k.settle();
	run(k, audio, 4);
	double s = 0, c = 0;
	const size_t frames = audio.size() / 4;
	for (size_t i = 0; i < frames; ++i) {
		int16_t v;
		std::memcpy(&v, audio.data() + i * 4, 2);
		s += v / 32768.0 * std::sin(2 * kPi * 1000 * (double)i / kRate);
		c += v / 32768.0 * std::cos(2 * kPi * 1000 * (double)i / kRate);
	}
	EXPECT_NEAR(20 * std::log10(2 * std::hypot(s, c) / (double)frames), -106.0, 1.0);
}

TEST(Volume, AChangeGlidesAndArrives) {
	// A steady value, then the volume is turned down to a tenth: no step, and there within 50 ms.
	const size_t frames = kRate / 5;
	std::vector<uint8_t> audio(frames * 8);
	const int32_t steady = 1 << 30;                                // half of full scale
	for (size_t i = 0; i < frames * 2; ++i) std::memcpy(audio.data() + i * 4, &steady, 4);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(32);
	EXPECT_FALSE(k.process(audio.data(), 480));                    // full volume: untouched
	k.set_gain(0.1);
	for (size_t at = 480; at < frames; at += 480) k.process(audio.data() + at * 8, std::min<size_t>(480, frames - at));
	int64_t largest_step = 0;
	for (size_t i = 1; i < frames; ++i) largest_step = std::max<int64_t>(largest_step, std::llabs((int64_t)at32(audio, i * 2) - at32(audio, (i - 1) * 2)));
	EXPECT_LT(largest_step, (int64_t)steady / 200);                // the glide moves less than half a percent per sample
	EXPECT_EQ(at32(audio, 479 * 2), steady);
	const size_t later = 480 + kRate / 20;
	EXPECT_NEAR(at32(audio, later * 2) / (double)steady, 0.1, 1e-4);
	EXPECT_NEAR(at32(audio, (frames - 1) * 2) / (double)steady, 0.1, 1e-6);
}

TEST(Volume, AfterAPauseItIsThereAtOnce) {
	std::vector<uint8_t> audio(480 * 8);
	const int32_t steady = 1 << 30;
	for (size_t i = 0; i < 960; ++i) std::memcpy(audio.data() + i * 4, &steady, 4);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(32);
	k.set_gain(0.25);
	k.settle();
	k.process(audio.data(), 480);
	EXPECT_EQ(at32(audio, 0), steady / 4);
}

TEST(Volume, ReducesTheBitsWhenTheDeviceTakesFewer) {
	// 24-bit audio, full volume, a device of 16 bits: the stage brings it to 16 bits with dither,
	// and a tone at -100 dB (a third of a 16-bit step) comes through at its level.
	std::vector<uint8_t> audio = tone32(1e-5, 1000, kRate * 4);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(16);
	run(k, audio, 8);
	EXPECT_EQ(k.working_bits(), 16u);
	bool only_16_bits = true;
	for (size_t i = 0; i < audio.size() / 4; ++i) only_16_bits = only_16_bits && (at32(audio, i) & 0xFFFF) == 0;
	EXPECT_TRUE(only_16_bits);
	EXPECT_NEAR(level_db(audio, 1000), -100.0, 1.0);
}

TEST(Volume, ThirtyTwoBitsAreRoundedWithoutDither) {
	std::vector<uint8_t> audio(8 * 4);
	const int32_t values[8] = {0, 1000, -1000, 123456789, -123456789, 2147483646, -2147483647 - 1, 2};
	std::memcpy(audio.data(), values, sizeof values);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 32);
	k.set_device_bits(32);
	k.set_gain(0.5);
	k.settle();
	k.process(audio.data(), 4);
	EXPECT_EQ(k.working_bits(), 32u);
	const int32_t halves[8] = {0, 500, -500, 61728394, -61728394, 1073741823, -1073741824, 1};
	for (size_t i = 0; i < 8; ++i) EXPECT_EQ(at32(audio, i), halves[i]) << i;
}

TEST(Volume, NothingIsDigitalSilence) {
	std::vector<uint8_t> audio = tone32(0.5, 1000, 4800);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(24);
	k.set_gain(0);
	k.settle();
	run(k, audio, 8);
	for (uint8_t b : audio) ASSERT_EQ(b, 0);
}

TEST(Volume, FloatAndThreeByteSamples) {
	// Float: half volume, and every value lies on the 24-bit grid, so the sound system's own
	// conversion to the device has nothing left to round.
	std::vector<uint8_t> audio(4800 * 8);
	for (size_t i = 0; i < 9600; ++i) {
		const auto v = (float)(0.3 * std::sin(2 * kPi * 440 * (double)(i / 2) / kRate));
		std::memcpy(audio.data() + i * 4, &v, 4);
	}
	const std::vector<uint8_t> before = audio;
	VolumeKernel k;
	k.configure(2, kRate, Container::F32, 32);
	k.set_device_bits(32);
	k.set_gain(0.5);
	k.settle();
	run(k, audio, 8);
	EXPECT_EQ(k.working_bits(), 24u);
	for (size_t i = 0; i < 9600; ++i) {
		float in, out;
		std::memcpy(&in, before.data() + i * 4, 4);
		std::memcpy(&out, audio.data() + i * 4, 4);
		const double steps = (double)out * 8388608.0;
		ASSERT_EQ(steps, std::nearbyint(steps)) << i;
		ASSERT_NEAR(out, in * 0.5, 2.0 / 8388608.0) << i;
	}
	// Three bytes per sample (S24_3LE): a quarter of a steady value.
	std::vector<uint8_t> packed(480 * 2 * 3);
	for (size_t i = 0; i < 960; ++i) {
		packed[i * 3] = 0;
		packed[i * 3 + 1] = 0;
		packed[i * 3 + 2] = 0x40;                                  // 0x400000: half of full scale
	}
	VolumeKernel k3;
	k3.configure(2, kRate, Container::S24_3, 24);
	k3.set_device_bits(24);
	k3.set_gain(0.25);
	k3.settle();
	k3.process(packed.data(), 480);
	double mean = 0;
	for (size_t i = 0; i < 960; ++i) mean += (double)((int32_t)((uint32_t)packed[i * 3] << 8 | (uint32_t)packed[i * 3 + 1] << 16 | (uint32_t)packed[i * 3 + 2] << 24) >> 8);
	EXPECT_NEAR(mean / 960 / 8388608.0, 0.125, 1e-6);
}

// Fades for the moments the listener cuts the sound. A steady value shows them best: any step would stand out.
TEST(Volume, FadesOutToDigitalSilenceWithoutAStep) {
	const size_t frames = kRate / 10;
	std::vector<uint8_t> audio(frames * 8);
	const int32_t steady = 1 << 30;
	for (size_t i = 0; i < frames * 2; ++i) std::memcpy(audio.data() + i * 4, &steady, 4);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(32);
	EXPECT_FALSE(k.process(audio.data(), 480));                    // nothing under way: untouched
	EXPECT_FALSE(k.silent());
	k.fade_out();
	for (size_t at = 480; at < frames; at += 480) k.process(audio.data() + at * 8, 480);
	EXPECT_TRUE(k.silent());
	EXPECT_EQ(k.working_bits(), 0u);                               // a fade is not a change of the path: the line a listener reads stays as it is
	int64_t largest_step = 0;
	for (size_t i = 1; i < frames; ++i) largest_step = std::max<int64_t>(largest_step, std::llabs((int64_t)at32(audio, i * 2) - at32(audio, (i - 1) * 2)));
	EXPECT_LT(largest_step, (int64_t)steady / 300);                // 15 ms are 720 samples; half a cosine moves at most pi/2 / 720 of the way per sample
	EXPECT_EQ(at32(audio, 479 * 2), steady);
	EXPECT_NEAR(at32(audio, (480 + 360) * 2) / (double)steady, 0.5, 0.01);   // half way after half the time
	for (size_t i = 480 + 721; i < frames; ++i) ASSERT_EQ(at32(audio, i * 2), 0) << i;   // and then nothing at all, not even dither
}

TEST(Volume, FadesInAndThenLeavesEverySampleAlone) {
	std::mt19937 rng(7);
	const size_t frames = 4800;
	std::vector<uint8_t> audio(frames * 8);
	for (size_t i = 0; i < frames * 2; ++i) {
		const int32_t v = (int32_t)(rng() & 0x3FFFFF00);            // 24-bit samples, never near zero for long
		std::memcpy(audio.data() + i * 4, &v, 4);
	}
	const std::vector<uint8_t> before = audio;
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(24);
	k.fade_in();
	// in pieces that do not line up with the end of the fade
	for (size_t at = 0; at < frames; at += 500) k.process(audio.data() + at * 8, std::min<size_t>(500, frames - at));
	EXPECT_LT(std::llabs(at32(audio, 0)), std::llabs(at32(before, 0)) / 10000 + 4096);   // it starts at next to nothing
	EXPECT_LT(std::llabs(at32(audio, 100 * 2)), std::llabs(at32(before, 100 * 2)));
	// 15 ms are 720 frames: from the next one on, the bytes are the ones that came in
	EXPECT_TRUE(std::equal(audio.begin() + 721 * 8, audio.end(), before.begin() + 721 * 8));
	EXPECT_FALSE(k.process(audio.data(), 480));                    // and the stage is out of the way again
	EXPECT_EQ(k.working_bits(), 0u);
}

TEST(Volume, AFadeCanBeCalledOff) {
	std::vector<uint8_t> audio(480 * 8);
	const int32_t steady = 1 << 30;
	for (size_t i = 0; i < 960; ++i) std::memcpy(audio.data() + i * 4, &steady, 4);
	VolumeKernel k;
	k.configure(2, kRate, Container::S32, 24);
	k.set_device_bits(32);
	k.fade_out();
	std::vector<uint8_t> gone(4800 * 8, 0x11);
	k.process(gone.data(), 4800);                                  // faded out and silent
	EXPECT_TRUE(k.silent());
	k.fade_reset();                                                // what comes next is a beginning: full level, untouched
	EXPECT_FALSE(k.process(audio.data(), 480));
	EXPECT_FALSE(k.silent());
	EXPECT_EQ(at32(audio, 0), steady);
}

// Turned down to 16 bits at 44.1 or 48 kHz, the stage's dither is noise-shaped while the setting
// says so (the path line names it); at 24 bits or another rate it never is.
TEST(Volume, ItsDitherIsShapedWhereItCanBe) {
	const bool was = noise_shaping();
	set_noise_shaping(true);
	VolumeKernel k;
	k.configure(2, 44100, Container::S16, 16);
	k.set_device_bits(16);
	EXPECT_FALSE(k.working_shaped());          // full volume: not at work
	k.set_gain(0.5);
	EXPECT_EQ(k.working_bits(), 16u);
	EXPECT_TRUE(k.working_shaped());
	set_noise_shaping(false);
	EXPECT_FALSE(k.working_shaped());
	set_noise_shaping(true);
	k.configure(2, 96000, Container::S16, 16);
	k.set_device_bits(16);
	k.set_gain(0.5);
	EXPECT_FALSE(k.working_shaped());
	k.configure(2, 48000, Container::S32, 24);
	k.set_device_bits(24);
	k.set_gain(0.5);
	EXPECT_FALSE(k.working_shaped());
	set_noise_shaping(was);
}
