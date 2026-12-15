// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Another speed and another pitch (speed.h): the length comes out exact, a tone keeps its pitch
// at another speed and keeps its speed at another pitch, the timing holds, and the stage says
// truly what it still holds (the player places the next track by that).
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <vector>

#include "engine/processor.h"
#include "engine/speed.h"

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kRate = 48000;

AudioFormat float_pcm(unsigned channels = 2, uint32_t rate = kRate) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::F32;
	f.bits = 32;
	f.rate = rate;
	f.channels = channels;
	return f;
}

// `seconds` of a tone (silence before `from` seconds), the same in every channel.
std::vector<uint8_t> tone(double hz, double seconds, unsigned channels = 2, double level = 0.5, double from = 0) {
	const size_t frames = (size_t)std::llround(seconds * kRate);
	std::vector<float> v(frames * channels);
	for (size_t i = 0; i < frames; ++i) {
		const double t = (double)i / kRate;
		const float x = t < from ? 0.0f : (float)(level * std::sin(2 * kPi * hz * (t - from)));
		for (unsigned c = 0; c < channels; ++c) v[i * channels + c] = x;
	}
	std::vector<uint8_t> bytes(v.size() * 4);
	std::memcpy(bytes.data(), v.data(), bytes.size());
	return bytes;
}

std::vector<float> floats(const std::vector<uint8_t>& bytes) {
	std::vector<float> v(bytes.size() / 4);
	std::memcpy(v.data(), bytes.data(), v.size() * 4);
	return v;
}

// The level of one frequency in channel `c` over frames [from, to), as an amplitude (Goertzel).
double level_at(const std::vector<float>& v, unsigned channels, unsigned c, size_t from, size_t to, double hz) {
	const double w = 2 * kPi * hz / kRate, k = 2 * std::cos(w);
	double s1 = 0, s2 = 0;
	for (size_t i = from; i < to; ++i) {
		const double s = v[i * channels + c] + k * s1 - s2;
		s2 = s1;
		s1 = s;
	}
	const double power = s1 * s1 + s2 * s2 - k * s1 * s2;
	return 2 * std::sqrt(std::max(power, 0.0)) / (double)(to - from);
}

std::vector<uint8_t> run(Processor& p, const std::vector<uint8_t>& in, size_t piece_frames) {
	std::vector<uint8_t> out;
	const size_t frame = p.input_format().frame_bytes();
	for (size_t at = 0; at < in.size(); at += piece_frames * frame) p.process(in.data() + at, std::min(piece_frames * frame, in.size() - at), out);
	p.finish(out);
	return out;
}

#define NEEDS_RUBBERBAND() \
	if (!speed_available()) GTEST_SKIP() << "this build has no Rubber Band"

}  // namespace

TEST(Speed, FasterTheToneKeepsItsPitchAndTheLengthIsExact) {
	NEEDS_RUBBERBAND();
	SpeedSetting s;
	s.speed = 1.5;
	auto stage = make_speed(float_pcm(), s);
	ASSERT_TRUE(stage);
	EXPECT_EQ(stage->output_format().rate, kRate);
	EXPECT_DOUBLE_EQ(stage->time_ratio(), 1 / 1.5);
	const std::vector<float> out = floats(run(*stage, tone(1000, 3.0), 4096));
	ASSERT_EQ(out.size() / 2, (size_t)std::llround(3.0 * kRate / 1.5));       // 96000 frames, to the frame
	// In the middle (away from the ends): the tone at its own pitch and level, nothing at the pitch a
	// plain faster playback would give.
	const size_t a = kRate / 2, b = out.size() / 2 - kRate / 2;
	for (unsigned c = 0; c < 2; ++c) {
		EXPECT_NEAR(level_at(out, 2, c, a, b, 1000), 0.5, 0.05) << "channel " << c;
		EXPECT_LT(level_at(out, 2, c, a, b, 1500), 0.01) << "channel " << c;
	}
}

TEST(Speed, SlowerToo) {
	NEEDS_RUBBERBAND();
	SpeedSetting s;
	s.speed = 0.75;
	auto stage = make_speed(float_pcm(1), s);
	ASSERT_TRUE(stage);
	const std::vector<float> out = floats(run(*stage, tone(440, 2.0, 1), 1000));
	ASSERT_EQ(out.size(), (size_t)std::llround(2.0 * kRate / 0.75));
	EXPECT_NEAR(level_at(out, 1, 0, kRate / 2, out.size() - kRate / 2, 440), 0.5, 0.05);
	EXPECT_LT(level_at(out, 1, 0, kRate / 2, out.size() - kRate / 2, 330), 0.01);
}

TEST(Speed, AnOctaveHigherAtItsOwnSpeed) {
	NEEDS_RUBBERBAND();
	SpeedSetting s;
	s.semitones = 12;
	auto stage = make_speed(float_pcm(), s);
	ASSERT_TRUE(stage);
	EXPECT_DOUBLE_EQ(stage->time_ratio(), 1.0);
	const std::vector<float> out = floats(run(*stage, tone(500, 2.0), 4096));
	ASSERT_EQ(out.size() / 2, (size_t)(2 * kRate));
	const size_t a = kRate / 2, b = out.size() / 2 - kRate / 2;
	EXPECT_NEAR(level_at(out, 2, 0, a, b, 1000), 0.5, 0.06);
	EXPECT_LT(level_at(out, 2, 0, a, b, 500), 0.01);
}

// Where a sound begins in the input, it begins in the output at that time divided by the speed:
// the delay the stretcher has is taken out.
TEST(Speed, ASoundComesWhenItIsDue) {
	NEEDS_RUBBERBAND();
	for (const double speed : {0.5, 1.25, 2.0}) {
		SpeedSetting s;
		s.speed = speed;
		auto stage = make_speed(float_pcm(1), s);
		ASSERT_TRUE(stage);
		const std::vector<float> out = floats(run(*stage, tone(1000, 4.0, 1, 0.5, 1.0), 4096));
		// The first moment the level over 2 ms reaches half of the tone's.
		size_t onset = 0;
		for (size_t i = 0; i + 96 < out.size(); i += 8) {
			double peak = 0;
			for (size_t j = i; j < i + 96; ++j) peak = std::max(peak, (double)std::fabs(out[j]));
			if (peak > 0.25) {
				onset = i;
				break;
			}
		}
		const double due = 1.0 / speed * kRate;
		EXPECT_NEAR((double)onset, due, 0.01 * kRate) << "speed " << speed;   // within 10 ms
	}
}

// What has come out so far and what the stage says it holds are, together, what the input so far
// is due to give: at every step, whatever the pieces.
TEST(Speed, WhatItHoldsIsWhatIsStillToCome) {
	NEEDS_RUBBERBAND();
	SpeedSetting s;
	s.speed = 1.7;
	auto stage = make_speed(float_pcm(), s);
	ASSERT_TRUE(stage);
	const std::vector<uint8_t> in = tone(300, 3.0);
	std::vector<uint8_t> out;
	size_t frames_in = 0;
	for (size_t at = 0, piece = 333; at < in.size(); at += piece * 8, piece = piece * 7 % 5000 + 100) {
		const size_t bytes = std::min(piece * 8, in.size() - at);
		stage->process(in.data() + at, bytes, out);
		frames_in += bytes / 8;
		EXPECT_EQ(out.size() / 8 + stage->held_frames(), (size_t)std::llround(frames_in / 1.7)) << "after " << frames_in << " frames";
	}
	stage->finish(out);
	EXPECT_EQ(out.size() / 8, (size_t)std::llround(frames_in / 1.7));
	EXPECT_EQ(stage->held_frames(), 0u);
	// Fresh again after finish(), as every stage is: the same input gives the same length.
	const std::vector<uint8_t> again = run(*stage, in, 4096);
	EXPECT_EQ(again.size(), out.size());
}

// In a chain, what the stage before it holds is counted at the speed: the player places the next
// track by that.
TEST(Speed, AChainCountsWhatIsHeldAtTheSpeed) {
	NEEDS_RUBBERBAND();
	SpeedSetting s;
	s.speed = 2.0;
	AudioFormat f = float_pcm(2, 44100);
	auto chain = make_chain(make_resampler(f, kRate), make_speed(float_pcm(2, kRate), s));
	ASSERT_TRUE(chain);
	EXPECT_DOUBLE_EQ(chain->time_ratio(), 0.5);
	std::vector<uint8_t> in(44100 * 8 * 2, 0);      // two seconds at 44.1 kHz
	std::vector<uint8_t> out;
	chain->process(in.data(), in.size(), out);
	const size_t due = (size_t)std::llround(2.0 * kRate / 2.0);       // two seconds at 48 kHz, at twice the speed
	EXPECT_NEAR((double)(out.size() / 8 + chain->held_frames()), (double)due, 2.0);
	chain->finish(out);
	EXPECT_NEAR((double)(out.size() / 8), (double)due, 2.0);
}

TEST(Speed, ItsWords) {
	SpeedSetting s;
	EXPECT_FALSE(s.on());
	s.speed = 1.5;
	EXPECT_EQ(s.words(), "played at 1.5 times its speed, at its own pitch (Rubber Band)");
	s.semitones = -2;
	EXPECT_EQ(s.words(), "played at 1.5 times its speed, 2 semitones lower (Rubber Band)");
	s.speed = 1;
	s.semitones = 1;
	EXPECT_EQ(s.words(), "1 semitone higher, at its own speed (Rubber Band)");
	s.speed = 9;
	s.semitones = std::nan("");
	EXPECT_EQ(s.held().speed, SpeedSetting::kHighest);
	EXPECT_EQ(s.held().semitones, 0);
	EXPECT_FALSE(make_speed(float_pcm(), SpeedSetting{}));
}

TEST(Speed, WhatIsTalk) {
	EXPECT_TRUE(is_talk("/books/A Long Book.m4b", ""));
	EXPECT_TRUE(is_talk("/books/A LONG BOOK.M4B", ""));
	EXPECT_FALSE(is_talk("/music/Song.m4a", ""));
	EXPECT_TRUE(is_talk("/x.mp3", "Audiobook"));
	EXPECT_TRUE(is_talk("/x.mp3", "Podcast"));
	EXPECT_TRUE(is_talk("/x.mp3", "Spoken Word"));
	EXPECT_TRUE(is_talk("/x.mp3", "Speech"));
	EXPECT_TRUE(is_talk("/x.mp3", "H\u00f6rbuch"));
	EXPECT_TRUE(is_talk("/x.mp3", "H\u00d6RSPIEL"));
	EXPECT_TRUE(is_talk("/x.mp3", "Hoerbuch"));
	EXPECT_FALSE(is_talk("/x.mp3", "Rock"));
	EXPECT_FALSE(is_talk("/x.mp3", ""));
}
