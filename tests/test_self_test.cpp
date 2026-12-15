// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The bit-perfect self-test's judgement (self_test.h), on recordings made up for it: every kind of
// thing that can become of a pattern on the way, each said in words with its numbers.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>

#include "engine/dither.h"
#include "engine/self_test.h"
#include "test_files.h"

using namespace arietta;

namespace {

AudioFormat pcm(unsigned bits, uint32_t rate, uint32_t channels = 2) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.bits = bits;
	f.pcm = bits == 16 ? PcmFormat::S16 : PcmFormat::S32;
	f.rate = rate;
	f.channels = channels;
	return f;
}

// The pattern as it would come back untouched: `before` frames of silence ahead of it (the
// recording begins before the music), the whole of it, `after` frames of silence behind.
Recording untouched(const Pattern& p, size_t before = 1234, size_t after = 2000) {
	Recording r;
	r.rate = p.format.rate;
	r.channels = p.format.channels;
	r.samples.assign(before * r.channels, 0);
	const int shift = 32 - int(p.format.bits);
	for (int32_t x : p.samples) r.samples.push_back(int32_t(uint32_t(x) << shift));
	r.samples.resize(r.samples.size() + after * r.channels, 0);
	return r;
}

// The same with every sample made anew from what was sent (full scale 1.0): frame, channel, value.
Recording changed(const Pattern& p, const std::function<double(size_t, uint32_t, const std::vector<double>&)>& made, size_t before = 1234) {
	Recording r = untouched(p, before);
	const uint32_t C = p.format.channels;
	const double scale = std::ldexp(1.0, -int(p.format.bits - 1));
	std::vector<double> frame(C);
	for (size_t n = 0; n < p.total_frames(); ++n) {
		for (uint32_t c = 0; c < C; ++c) frame[c] = p.samples[n * C + c] * scale;
		for (uint32_t c = 0; c < C; ++c) {
			const double v = std::clamp(made(n, c, frame), -1.0, 1.0 - 0x1p-31);
			r.samples[(before + n) * C + c] = int32_t(std::llround(v * 0x1p31));
		}
	}
	return r;
}

bool says(const Verdict& v, const std::string& words) {
	for (const std::string& f : v.findings)
		if (f.find(words) != std::string::npos) return true;
	return false;
}

std::string all(const Verdict& v) {
	std::string out = v.summary;
	for (const std::string& f : v.findings) out += "\n  " + f;
	return out;
}

}  // namespace

TEST(SelfTest, ThePattern) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	EXPECT_EQ(p.format.bits, 24u);
	EXPECT_EQ(p.format.pcm, PcmFormat::S32);
	EXPECT_EQ(p.frames, 48000u);
	EXPECT_EQ(p.lead, 24000u);
	EXPECT_EQ(p.peak, std::lround(8388607 * 0.01));
	int32_t top = 0;
	uint32_t ored = 0;
	for (size_t n = 0; n < p.frames; ++n)
		for (uint32_t c = 0; c < 2; ++c) {
			top = std::max(top, std::abs(p.at(n, c)));
			ored |= uint32_t(std::abs(p.at(n, c)));
		}
	EXPECT_EQ(top, p.peak);
	EXPECT_EQ(ored & 1u, 1u);   // the lowest bit is at work
	for (size_t n = 0; n < p.lead; ++n) EXPECT_EQ(p.samples[n * 2], 0);
	// The channels are not alike, and the same pattern comes out every time.
	size_t same = 0;
	for (size_t n = 0; n < p.frames; ++n) same += p.at(n, 0) == p.at(n, 1);
	EXPECT_LT(same, p.frames / 100);
	EXPECT_EQ(make_pattern(pcm(24, 48000), -40, 1.0).samples, p.samples);
	const Pattern loud = make_pattern(pcm(16, 44100), 0, 0.5);
	EXPECT_EQ(loud.peak, 32767);
}

// The pattern goes into the temporary folder, which other users of the computer can write in: a
// file that is there under its name (or a link that leads elsewhere) is never written over, and the
// pattern is not written. It opened the name with truncation.
TEST(SelfTest, ThePatternNeverWritesOverAFileThatIsThere) {
	namespace fs = std::filesystem;
	const fs::path dir = test_files::temp_dir() / "self-test-there";
	fs::remove_all(dir);
	fs::create_directories(dir);
	const auto contents = [](const fs::path& path) {
		std::ifstream in(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	const Pattern p = make_pattern(pcm(24, 48000), -40, 0.1);
	const fs::path there = dir / "there.wav";
	std::ofstream(there) << "somebody's file";
	std::string error;
	EXPECT_FALSE(write_pattern_wav(p, there.generic_string(), &error));
	EXPECT_NE(error, "");
	EXPECT_EQ(contents(there), "somebody's file");
#ifndef _WIN32
	const fs::path link = dir / "link.wav", target = dir / "target.txt";
	std::ofstream(target) << "where the link leads";
	fs::create_symlink(target, link);
	EXPECT_FALSE(write_pattern_wav(p, link.generic_string(), &error));
	EXPECT_EQ(contents(target), "where the link leads");
#endif
	const fs::path fresh = dir / "fresh.wav";
	ASSERT_TRUE(write_pattern_wav(p, fresh.generic_string(), &error)) << error;
	EXPECT_GT(fs::file_size(fresh), 44u);
}

TEST(SelfTest, EverySampleAsSentIsBitPerfect) {
	for (unsigned bits : {16u, 24u}) {
		const Pattern p = make_pattern(pcm(bits, 44100), -40, 1.0);
		const Verdict v = judge_recording(p, untouched(p));
		EXPECT_TRUE(v.exact) << all(v);
		EXPECT_TRUE(v.findings.empty()) << all(v);
		EXPECT_EQ(v.samples, p.frames * 2);
		EXPECT_EQ(v.differing, 0u);
		EXPECT_EQ(v.bits_back, bits);
		EXPECT_EQ(v.summary.rfind("bit-perfect", 0), 0u) << v.summary;
	}
	// Six channels, and a recording that begins right at the pattern.
	const Pattern six = make_pattern(pcm(24, 48000, 6), -40, 1.0);
	EXPECT_TRUE(judge_recording(six, untouched(six, 0, 0)).exact);
}

// A capture device that records 16 bits of a 24-bit pattern (a plain USB digital input): what it
// cannot record is not the output's fault. Until 2026-12-11 every 24-bit try through it was "not
// bit-perfect (cut to 16 bits)", and where the player called the way bit-perfect the listener
// was told it was worth a report (outputs' second pass of the audit of 2026-12-11).
TEST(SelfTest, ACaptureOfFewerBitsIsNotTheOutputsFault) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	Recording r = untouched(p);
	for (int32_t& x : r.samples) x = int32_t(uint32_t(x) & 0xFFFF0000u);
	r.bits = 16;
	const Verdict v = judge_recording(p, r);
	EXPECT_FALSE(v.exact) << all(v);
	EXPECT_TRUE(v.capture_narrower);
	EXPECT_EQ(v.differing, 0u) << all(v);
	EXPECT_NE(v.summary.find("capture device"), std::string::npos) << v.summary;
	for (const std::string& f : v.findings) {
		EXPECT_EQ(f.find("reduced"), std::string::npos) << f;
		EXPECT_EQ(f.find("dither"), std::string::npos) << f;
		EXPECT_EQ(f.find("cut to"), std::string::npos) << f;
	}
	// A sample changed in what the capture does record is still not as sent.
	r.samples[(1234 + p.lead + 100) * 2] += int32_t(1) << 20;
	const Verdict w = judge_recording(p, r);
	EXPECT_FALSE(w.exact);
	EXPECT_GT(w.differing, 0u);
	EXPECT_EQ(w.summary.rfind("not bit-perfect", 0), 0u) << w.summary;
	// As wide as the pattern, it is judged as ever.
	EXPECT_TRUE(judge_recording(p, untouched(p)).exact);
}

TEST(SelfTest, AGainWithDither) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	const double gain = std::pow(10.0, -6.0 / 20);
	std::mt19937 noise(7);
	std::uniform_real_distribution<double> half(-0.5, 0.5);
	const Verdict dithered = judge_recording(p, changed(p, [&](size_t, uint32_t c, const std::vector<double>& f) {
		// TPDF at 24 bits, as the volume stage does.
		const double steps = f[c] * gain * 8388608.0 + half(noise) + half(noise);
		return std::round(steps) / 8388608.0;
	}));
	EXPECT_FALSE(dithered.exact);
	EXPECT_TRUE(says(dithered, "a gain of -6.00 dB on every channel")) << all(dithered);
	EXPECT_NEAR(dithered.gain_db, -6.0, 0.001);
	EXPECT_TRUE(says(dithered, "after the gain, dither at 24 bits")) << all(dithered);
	EXPECT_NE(dithered.summary.find("-6.00 dB"), std::string::npos) << dithered.summary;
	// Rounded, without dither.
	const Verdict rounded = judge_recording(p, changed(p, [&](size_t, uint32_t c, const std::vector<double>& f) { return std::round(f[c] * gain * 8388608.0) / 8388608.0; }));
	EXPECT_TRUE(says(rounded, "after the gain, rounded to 24 bits, without dither")) << all(rounded);
}

TEST(SelfTest, LowBitsCutRoundedOrDithered) {
	const Pattern p = make_pattern(pcm(24, 44100), -20, 1.0);
	const Verdict cut = judge_recording(p, changed(p, [](size_t, uint32_t c, const std::vector<double>& f) { return std::floor(f[c] * 32768.0) / 32768.0; }));
	EXPECT_FALSE(cut.exact);
	EXPECT_EQ(cut.bits_back, 16u);
	EXPECT_TRUE(says(cut, "cut to 16 bits: the lowest 8 bits of every sample were dropped, without dither")) << all(cut);
	EXPECT_FALSE(says(cut, "a gain")) << all(cut);
	const Verdict rounded = judge_recording(p, changed(p, [](size_t, uint32_t c, const std::vector<double>& f) { return std::round(f[c] * 32768.0) / 32768.0; }));
	EXPECT_TRUE(says(rounded, "reduced to 16 bits by rounding, without dither")) << all(rounded);
	std::mt19937 noise(3);
	std::uniform_real_distribution<double> half(-0.5, 0.5);
	const Verdict dithered = judge_recording(p, changed(p, [&](size_t, uint32_t c, const std::vector<double>& f) {
		return std::round(f[c] * 32768.0 + half(noise) + half(noise)) / 32768.0;
	}));
	EXPECT_TRUE(says(dithered, "reduced to 16 bits with dither")) << all(dithered);
	EXPECT_NE(dithered.summary.find("dither at 16 bits"), std::string::npos) << dithered.summary;
	// Arietta's own noise-shaped dither (dither.h) at 16 bits and 44.1 kHz.
	set_noise_shaping(true);
	Dither shaped(2, 16, 44100);
	ASSERT_TRUE(shaped.shaped());
	const Verdict curved = judge_recording(p, changed(p, [&](size_t, uint32_t c, const std::vector<double>& f) {
		static int32_t out[2];
		if (c == 0) shaped.process(f.data(), 1, out);
		return out[c] / 32768.0;
	}));
	EXPECT_TRUE(says(curved, "noise-shaped dither at 16 bits")) << all(curved);
}

TEST(SelfTest, Resampled) {
	const Pattern p = make_pattern(pcm(24, 44100), -40, 1.0);
	Recording r = untouched(p);
	r.rate = 48000;
	const Verdict v = judge_recording(p, r);
	EXPECT_TRUE(v.resampled);
	EXPECT_FALSE(v.exact);
	EXPECT_EQ(v.summary, "resampled");
	EXPECT_TRUE(says(v, "it came back at 48 kHz, sent at 44.1 kHz")) << all(v);
}

TEST(SelfTest, SamplesLostRepeatedOrAGapOfSilence) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 2.0);
	const size_t before = 1000, at = 30000;   // a frame of the noise
	const auto place = [&](size_t frame) { return (before + p.lead + frame) * 2; };
	// Anywhere in the stretches the recording is followed in.
	for (size_t where : {at, at + 517, at + 1111}) {
		Recording r = untouched(p, before);
		r.samples.erase(r.samples.begin() + (long)place(where), r.samples.begin() + (long)place(where + 7));
		const Verdict v = judge_recording(p, r);
		EXPECT_FALSE(v.exact);
		char words[120];
		std::snprintf(words, sizeof words, "7 frames (0.15 ms) did not come back at %.3f s into the noise", double(where) / 48000);
		EXPECT_TRUE(says(v, words)) << all(v);
		EXPECT_EQ(v.differing, 0u) << all(v);   // what came is as sent
		EXPECT_EQ(v.samples, (p.frames - 7) * 2) << all(v);
	}
	{
		Recording r = untouched(p, before);
		const std::vector<int32_t> again(r.samples.begin() + (long)place(at - 5), r.samples.begin() + (long)place(at));
		r.samples.insert(r.samples.begin() + (long)place(at), again.begin(), again.end());
		const Verdict v = judge_recording(p, r);
		EXPECT_TRUE(says(v, "5 frames (0.10 ms) came back twice at 0.625 s into the noise")) << all(v);
	}
	{
		Recording r = untouched(p, before);
		r.samples.insert(r.samples.begin() + (long)place(at), size_t(480 * 2), 0);
		const Verdict v = judge_recording(p, r);
		EXPECT_TRUE(says(v, "a gap of silence came in, 480 frames (10.0 ms) at 0.625 s into the noise")) << all(v);
		EXPECT_NE(v.summary.find("samples lost or added"), std::string::npos) << v.summary;
	}
}

TEST(SelfTest, ChannelsMovedMixedOrTurnedOver) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	const Verdict swapped = judge_recording(p, changed(p, [](size_t, uint32_t c, const std::vector<double>& f) { return f[1 - c]; }));
	EXPECT_FALSE(swapped.exact);
	EXPECT_TRUE(says(swapped, "channel 1 (FL) came back on channel 2 (FR)")) << all(swapped);
	EXPECT_TRUE(says(swapped, "channel 2 (FR) came back on channel 1 (FL)")) << all(swapped);
	EXPECT_EQ(swapped.differing, 0u);   // every value as sent, in the other channel
	const Verdict turned = judge_recording(p, changed(p, [](size_t, uint32_t c, const std::vector<double>& f) { return c == 1 ? -f[1] : f[0]; }));
	EXPECT_TRUE(says(turned, "channel 2 (FR) came back with its polarity turned over")) << all(turned);
	EXPECT_FALSE(says(turned, "channel 1 (FL) came back with")) << all(turned);
	EXPECT_FALSE(says(turned, "rounded")) << all(turned);
	// A gain of a power of two leaves nothing else.
	const Verdict quarter = judge_recording(p, changed(p, [](size_t, uint32_t c, const std::vector<double>& f) { return f[c] * 0.125; }));
	EXPECT_TRUE(says(quarter, "a gain of -18.06 dB on every channel")) << all(quarter);
	EXPECT_TRUE(says(quarter, "otherwise exact")) << all(quarter);
	const Verdict mono = judge_recording(p, changed(p, [](size_t, uint32_t, const std::vector<double>& f) { return std::round((f[0] + f[1]) * 0.5 * 8388608.0) / 8388608.0; }));
	EXPECT_TRUE(says(mono, "holds other channels mixed in")) << all(mono);
	EXPECT_NE(mono.summary.find("channels mixed"), std::string::npos) << mono.summary;
	// One channel back, of two.
	Recording one;
	one.rate = 48000;
	one.channels = 1;
	const Recording both = untouched(p);
	for (size_t i = 0; i < both.samples.size(); i += 2) one.samples.push_back(both.samples[i]);
	const Verdict lost = judge_recording(p, one);
	EXPECT_TRUE(says(lost, "it came back in 1 channel, sent in 2")) << all(lost);
	EXPECT_TRUE(says(lost, "channel 2 (FR) did not come back")) << all(lost);
}

TEST(SelfTest, OtherSoundAndAChangedSound) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	Recording r = untouched(p);
	for (size_t n = 0; n < 1000; ++n) r.samples[n * 2] = int32_t(std::lround(0.001 * std::sin(n * 0.1) * 0x1p31));
	const Verdict other = judge_recording(p, r);
	EXPECT_FALSE(other.exact);
	EXPECT_TRUE(says(other, "sound came back where the pattern is silent, at its loudest -60.0 dBFS")) << all(other);
	// A filter on the way (an equaliser's kind of change): the pattern is there, its sound is not.
	const Verdict filtered = judge_recording(p, changed(p, [&](size_t n, uint32_t c, const std::vector<double>&) {
		const double now = p.samples[n * 2 + c] * 0x1p-23, before = n ? p.samples[(n - 1) * 2 + c] * 0x1p-23 : 0.0;
		return std::round((0.8 * now + 0.3 * before) * 8388608.0) / 8388608.0;
	}));
	EXPECT_TRUE(filtered.found) << all(filtered);
	EXPECT_TRUE(says(filtered, "the sound itself was changed")) << all(filtered);
}

TEST(SelfTest, NothingOrSomethingElseCameBack) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 1.0);
	Recording empty;
	empty.rate = 48000;
	empty.channels = 2;
	EXPECT_TRUE(says(judge_recording(p, empty), "the recording is empty"));
	Recording silence = untouched(p);
	std::fill(silence.samples.begin(), silence.samples.end(), 0);
	const Verdict nothing = judge_recording(p, silence);
	EXPECT_EQ(nothing.summary, "nothing came back");
	EXPECT_TRUE(says(nothing, "only digital silence came back"));
	// Noise of another sequence: not the pattern.
	const Pattern other = make_pattern(pcm(24, 48000), -40, 1.0, 12345);
	const Verdict stranger = judge_recording(p, untouched(other));
	EXPECT_FALSE(stranger.found);
	EXPECT_EQ(stranger.summary, "not found");
	EXPECT_TRUE(says(stranger, "what came back is not the pattern")) << all(stranger);
}

TEST(SelfTest, ARecordingThatIsItselfAtFault) {
	const Pattern p = make_pattern(pcm(24, 48000), -40, 2.0);
	// It began late (a quarter of a second of the noise not heard) and ended early.
	Recording r = untouched(p, 0, 0);
	r.samples.erase(r.samples.begin(), r.samples.begin() + (long)((p.lead + 12000) * 2));
	r.samples.resize(r.samples.size() - (p.tail + 24000) * 2);
	const Verdict v = judge_recording(p, r);
	EXPECT_TRUE(v.found) << all(v);
	EXPECT_FALSE(v.exact);
	EXPECT_TRUE(says(v, "the recording began 0.250 s into the noise")) << all(v);
	EXPECT_TRUE(says(v, "the recording ends 0.500 s before the noise does")) << all(v);
	// It lost samples itself.
	Recording gaps = untouched(p);
	gaps.gaps = 2;
	const Verdict told = judge_recording(p, gaps);
	EXPECT_FALSE(told.exact);
	EXPECT_TRUE(says(told, "the recording itself lost samples 2 times")) << all(told);
}

TEST(SelfTest, WhatIsTried) {
	DeviceCaps caps;
	caps.rates = {44100, 48000, 96000};
	caps.max_bits = 24;
	SelfTestOptions options;
	std::vector<AudioFormat> tries = self_test_tries(caps, options);
	ASSERT_EQ(tries.size(), 5u);   // 24 bits at each rate, 16 at 44.1 and 48
	EXPECT_EQ(tries[0].bits, 24u);
	EXPECT_EQ(tries[3].bits, 16u);
	options.bits = 16;
	EXPECT_EQ(self_test_tries(caps, options).size(), 2u);
	// One rate asked for is tried whether the output lists it or not.
	options.bits = 0;
	options.rate = 88200;
	tries = self_test_tries(caps, options);
	ASSERT_EQ(tries.size(), 1u);
	EXPECT_EQ(tries[0].rate, 88200u);
	EXPECT_EQ(tries[0].bits, 24u);
	EXPECT_EQ(tries[0].channels, 2u);
	// A card of 16 bits gets the 16-bit pattern at the rate asked for, the way its CDs go: it was
	// sent 24 bits, which the player then dithered (the comment said "or what the device takes").
	DeviceCaps narrow = caps;
	narrow.max_bits = 16;
	options.rate = 44100;
	tries = self_test_tries(narrow, options);
	ASSERT_EQ(tries.size(), 1u);
	EXPECT_EQ(tries[0].bits, 16u);
	EXPECT_EQ(tries[0].pcm, PcmFormat::S16);
	// An output that names only arrangements of more than two channels (an HDMI output that names
	// its surround map, a 5.1 sink) gets as many at the rate asked for, as check_tries sends it:
	// two went out among six, came back with four silent channels beside them, and the verdict
	// "not bit-perfect" against the player's "bit-perfect" said "worth a report".
	DeviceCaps surround;
	surround.rates = {48000};
	surround.max_bits = 24;
	DeviceLayout six;
	six.channels = 6;
	six.speakers = {Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::SL, Channel::SR};
	surround.layouts = {six};
	surround.channels = 6;
	options.rate = 48000;
	tries = self_test_tries(surround, options);
	ASSERT_EQ(tries.size(), 1u);
	EXPECT_EQ(tries[0].channels, 6u);
	EXPECT_EQ(tries[0].layout, six.speakers);
	options.rate = 88200;
	EXPECT_NE(self_test_warning(-40).find("THIS IS HEARD"), std::string::npos);
	EXPECT_NE(self_test_warning(-40).find("40 dB below full scale"), std::string::npos);
}
