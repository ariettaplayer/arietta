// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The loudness meter against the numbers of the standard (ITU-R BS.1770) and the test signals
// broadcasters check their meters with (EBU Tech 3341): sine waves whose loudness is known.
#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "engine/loudness.h"

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;

double amplitude(double dbfs) { return std::pow(10.0, dbfs / 20.0); }

// Adds `seconds` of a sine to a meter: the same in every channel, at the level given per channel
// (in dB below full scale, for the peak of the wave).
struct Signal {
	uint32_t rate;
	std::vector<Channel> speakers;
	LoudnessMeter meter;
	double phase = 0;
	Signal(uint32_t rate_, std::vector<Channel> speakers_) : rate(rate_), speakers(std::move(speakers_)), meter(rate_, speakers) {}
	void sine(double seconds, const std::vector<double>& dbfs, double hz = 1000.0) {
		const size_t frames = (size_t)(seconds * rate + 0.5), channels = speakers.size();
		std::vector<float> buffer;
		for (size_t f = 0; f < frames; ++f) {
			const double s = std::sin(phase);
			phase += 2 * kPi * hz / rate;
			if (phase > 2 * kPi) phase -= 2 * kPi;
			for (size_t c = 0; c < channels; ++c) buffer.push_back((float)(s * amplitude(dbfs[c])));
			if (buffer.size() >= 4096 * channels) {
				meter.add(buffer.data(), buffer.size() / channels);
				buffer.clear();
			}
		}
		if (!buffer.empty()) meter.add(buffer.data(), buffer.size() / channels);
	}
};

const std::vector<Channel> kStereo = {Channel::FL, Channel::FR};

}  // namespace

// At 48 kHz the filters are the standard's own, to the last digit it prints.
TEST(Loudness, TheFiltersAreTheStandardsAt48kHz) {
	const std::vector<double> c = k_weighting_coefficients(48000);
	const double standard[10] = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585,
	                             1.0,              -2.0,              1.0,              -1.99004745483398, 0.99007225036621};
	ASSERT_EQ(c.size(), 10u);
	for (int i = 0; i < 10; ++i) EXPECT_NEAR(c[(size_t)i], standard[i], 2e-11) << i;
}

// EBU Tech 3341, the test signals for "integrated loudness": the answer is always -23.0 LUFS
// (or -33.0), and a meter may be off by a tenth.
TEST(Loudness, TheBroadcastersTestSignals) {
	{
		Signal s(48000, kStereo);                                  // 1: a steady tone
		s.sine(20, {-23, -23});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1);
	}
	{
		Signal s(48000, kStereo);                                  // 2: the same, 10 dB lower
		s.sine(20, {-33, -33});
		EXPECT_NEAR(s.meter.integrated(), -33.0, 0.1);
	}
	{
		Signal s(48000, kStereo);                                  // 3: quiet before and after does not count
		s.sine(10, {-36, -36});
		s.sine(60, {-23, -23});
		s.sine(10, {-36, -36});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1);
	}
	{
		Signal s(48000, kStereo);                                  // 4: nor does what is as good as silence
		s.sine(10, {-72, -72});
		s.sine(10, {-36, -36});
		s.sine(60, {-23, -23});
		s.sine(10, {-36, -36});
		s.sine(10, {-72, -72});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1);
	}
	{
		Signal s(48000, kStereo);                                  // 5: what is only a little quieter counts
		s.sine(20, {-26, -26});
		s.sine(20.1, {-20, -20});
		s.sine(20, {-26, -26});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1);
	}
	{
		// 6: five channels, the surrounds counting 1.5 dB more than the front.
		Signal s(48000, {Channel::FL, Channel::FR, Channel::FC, Channel::SL, Channel::SR});
		s.sine(20, {-28, -28, -24, -30, -30});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1);
	}
}

TEST(Loudness, IsTheSameAtEverySampleRate) {
	for (const uint32_t rate : {8000u, 11025u, 22050u, 44100u, 88200u, 96000u, 176400u, 192000u, 352800u}) {
		Signal s(rate, kStereo);
		s.sine(10, {-23, -23});
		EXPECT_NEAR(s.meter.integrated(), -23.0, 0.1) << rate;
	}
	// The weighting itself: bass counts less, treble more. What a tone of a given pitch must
	// measure follows from the filters' numbers alone; the meter, which filters sample by sample,
	// has to agree with that.
	const auto weighting_db = [](uint32_t rate, double hz) {
		const std::vector<double> c = k_weighting_coefficients(rate);
		const double w = 2 * kPi * hz / rate;
		double db = 0;
		for (int stage = 0; stage < 2; ++stage) {
			const double* k = c.data() + stage * 5;
			const double up_re = k[0] + k[1] * std::cos(w) + k[2] * std::cos(2 * w), up_im = -k[1] * std::sin(w) - k[2] * std::sin(2 * w);
			const double down_re = 1 + k[3] * std::cos(w) + k[4] * std::cos(2 * w), down_im = -k[3] * std::sin(w) - k[4] * std::sin(2 * w);
			db += 10 * std::log10((up_re * up_re + up_im * up_im) / (down_re * down_re + down_im * down_im));
		}
		return db;
	};
	EXPECT_NEAR(weighting_db(48000, 997), 0.691, 0.01);          // why a tone of that pitch measures what its level is
	for (const uint32_t rate : {44100u, 48000u, 96000u})
		for (const double hz : {30.0, 50.0, 100.0, 400.0, 2500.0, 5000.0, 10000.0, 16000.0}) {
			Signal s(rate, kStereo);
			s.sine(6, {-23, -23}, hz);
			EXPECT_NEAR(s.meter.integrated(), -23.0 - 0.691 + weighting_db(rate, hz), 0.05) << hz << " Hz at " << rate;
		}
	EXPECT_LT(weighting_db(48000, 50), -1.0);
	EXPECT_NEAR(weighting_db(48000, 10000), 4.0, 0.1);
	// And the filters are the same filters at every rate: the same weighting within a few hundredths of a dB.
	for (const double hz : {50.0, 1000.0, 10000.0}) EXPECT_NEAR(weighting_db(44100, hz), weighting_db(192000, hz), 0.05) << hz;
}

TEST(Loudness, ChannelsSilenceAndShortPieces) {
	// One channel at full scale is -3.01 by definition; the same in two channels 3.01 more.
	Signal one(48000, kStereo);
	one.sine(5, {0, -300}, 997);
	EXPECT_NEAR(one.meter.integrated(), -3.01, 0.05);
	Signal both(48000, kStereo);
	both.sine(5, {0, 0}, 997);
	EXPECT_NEAR(both.meter.integrated(), 0.0, 0.05);
	// A mono file is heard from both loudspeakers: as loud as the same music in a stereo file.
	for (const Channel called : {Channel::Mono, Channel::FC, Channel::Unknown}) {
		Signal mono(48000, {called});
		mono.sine(5, {0}, 997);
		EXPECT_NEAR(mono.meter.integrated(), both.meter.integrated(), 0.01);
	}
	// The bass effects channel does not count at all.
	Signal with_lfe(48000, {Channel::FL, Channel::FR, Channel::LFE});
	with_lfe.sine(5, {-23, -23, 0});
	EXPECT_NEAR(with_lfe.meter.integrated(), -23.0, 0.1);
	// Of 7.1 the loudspeakers beside the listener count more, those behind like the front; in 5.1 the only pair does.
	const auto one_of = [](std::vector<Channel> speakers, Channel which) {
		std::vector<double> levels;
		for (const Channel c : speakers) levels.push_back(c == which ? -20 : -300);
		Signal s(48000, speakers);
		s.sine(5, levels);
		return s.meter.integrated();
	};
	const std::vector<Channel> seven = {Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR, Channel::SL, Channel::SR};
	const std::vector<Channel> five = {Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR};
	const double front = one_of(seven, Channel::FL);
	EXPECT_NEAR(one_of(seven, Channel::SL) - front, 1.5, 0.02);
	EXPECT_NEAR(one_of(seven, Channel::BL) - front, 0.0, 0.02);
	EXPECT_NEAR(one_of(five, Channel::BL) - front, 1.5, 0.02);
	// Channels the file does not name count like front channels.
	Signal unnamed(48000, {Channel::Unknown, Channel::Unknown});
	unnamed.sine(5, {-23, -23});
	EXPECT_NEAR(unnamed.meter.integrated(), -23.0, 0.1);
	// Silence, and a piece too short for one block, have no loudness.
	Signal silent(48000, kStereo);
	std::vector<float> nothing(48000 * 2 * 3, 0.0f);
	silent.meter.add(nothing.data(), nothing.size() / 2);
	EXPECT_EQ(silent.meter.integrated(), kSilentLufs);
	EXPECT_EQ(silent.meter.sample_peak(), 0.0);
	Signal brief(48000, kStereo);
	brief.sine(0.3, {-10, -10});
	EXPECT_EQ(brief.meter.integrated(), kSilentLufs);
	EXPECT_NEAR(brief.meter.sample_peak(), amplitude(-10), 1e-3);
}

// An album is one piece: its tracks' blocks go through the gate together. That is not the average
// of the tracks.
TEST(Loudness, AnAlbumIsMeasuredAsOnePiece) {
	Signal loud(48000, kStereo), quiet(48000, kStereo), whole(48000, kStereo);
	loud.sine(60, {-14, -14});
	quiet.sine(30, {-30, -30});
	whole.sine(60, {-14, -14});
	whole.sine(30, {-30, -30});
	const double album = LoudnessMeter::integrated({&loud.meter.blocks(), &quiet.meter.blocks()});
	EXPECT_NEAR(album, whole.meter.integrated(), 0.05);
	EXPECT_NEAR(album, -14.0, 0.1);                               // the quiet track is 16 LU below: it does not pull the album down
	EXPECT_NEAR(loud.meter.integrated(), -14.0, 0.1);
	EXPECT_NEAR(quiet.meter.integrated(), -30.0, 0.1);
	// Two tracks that are near each other both count.
	Signal a(48000, kStereo), b(48000, kStereo);
	a.sine(30, {-20, -20});
	b.sine(30, {-26, -26});
	const double pair = LoudnessMeter::integrated({&a.meter.blocks(), &b.meter.blocks()});
	EXPECT_NEAR(pair, 10 * std::log10((std::pow(10, -2.0) + std::pow(10, -2.6)) / 2), 0.1);
	EXPECT_EQ(LoudnessMeter::integrated({}), kSilentLufs);
}

// The highest value may lie between two samples. A wave at a quarter of the sample rate, sampled
// 45 degrees off its crests, shows samples of 0.707 where the wave reaches 1.
namespace {

// A click of music band-limited to `edge` of half the rate (0.907: 20 kHz at 44.1 kHz), its crest
// (`crest`) `shift` of the way from sample `at` to the next: what a loud master's peaks are like.
void add_click(std::vector<float>& wave, size_t at, double shift, double crest, double edge = 0.907) {
	const auto bessel = [](double x) {
		double sum = 1, term = 1;
		for (int k = 1; k < 60; ++k) {
			term *= (x / (2.0 * k)) * (x / (2.0 * k));
			sum += term;
		}
		return sum;
	};
	const int reach = 400;
	for (int n = -reach; n <= reach; ++n) {
		const long i = (long)at + n;
		if (i < 0 || i >= (long)wave.size()) continue;
		const double x = edge * (n - shift);
		const double sinc = x == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
		const double w = (double)n / (reach + 1);
		wave[(size_t)i] += (float)(crest * sinc * bessel(10.0 * std::sqrt(1 - w * w)) / bessel(10.0));
	}
}

}  // namespace

// The true peak of music whose crest falls between two samples, wherever it falls, also where
// the samples after it are low (the meter looked only where the newest sample was high, six
// samples after the place it worked out) and in the last samples of a piece (never looked at).
// Until 2026-12-11 a click of 1.0 alone read 0.64 and a click over full scale after a loud tone
// read as the tone: "never up beyond the peak" and the peaks written into files went by that.
TEST(Loudness, TheTruePeakOfACrestWhereverItFalls) {
	for (const double shift : {0.0, 0.125, 0.25, 0.375, 0.4, 0.5}) {
		LoudnessMeter meter(44100, {Channel::Mono});
		std::vector<float> wave(44100, 0.0f);
		add_click(wave, 22050, shift, 1.0);
		meter.add(wave.data(), wave.size());
		EXPECT_NEAR(20 * std::log10(meter.true_peak()), 0.0, 0.05) << "a crest " << shift << " of the way";
	}
	// Over full scale, a second after a tone at 0.9.
	LoudnessMeter loud(48000, {Channel::Mono});
	std::vector<float> wave(3 * 48000, 0.0f);
	for (size_t i = 0; i < 48000; ++i) wave[i] = (float)(0.9 * std::sin(2 * kPi * 997 * (double)i / 48000));
	add_click(wave, 96000, 0.5, 1.4);
	loud.add(wave.data(), wave.size());
	EXPECT_NEAR(20 * std::log10(loud.true_peak() / 1.4), 0.0, 0.05);
	// In the last samples of a piece: the crest between the third and second sample from the end.
	LoudnessMeter end(44100, {Channel::Mono});
	std::vector<float> last(1000, 0.0f);
	add_click(last, 997, 0.5, 1.0);
	end.add(last.data(), last.size());
	EXPECT_GT(end.true_peak(), 0.9) << "the sample peak is " << end.sample_peak();
}

TEST(Loudness, FindsThePeakBetweenTheSamples) {
	for (const double level : {1.0, 0.5}) {
		LoudnessMeter meter(48000, kStereo);
		std::vector<float> wave;
		for (int i = 0; i < 4800; ++i) {
			const float s = (float)(level * std::sin(2 * kPi * i / 4.0 + kPi / 4));
			wave.push_back(s);
			wave.push_back(s * 0.5f);
		}
		meter.add(wave.data(), wave.size() / 2);
		EXPECT_NEAR(meter.sample_peak(), level * 0.7071, 1e-3);
		EXPECT_NEAR(meter.true_peak(), level, level * 0.02);
	}
	// Where the samples are the crests, the two are the same; and a single full-scale sample is itself.
	// (Faded in and out: the true peak is looked for also at the ends, as if silence came before and
	// after, and a tone cut off where it is loud rings beyond its samples there, as it does in a DAC.)
	LoudnessMeter meter(44100, {Channel::Mono});
	std::vector<float> wave;
	for (int i = 0; i < 4410; ++i) {
		const double edge = std::min({1.0, i / 200.0, (4409 - i) / 200.0});
		wave.push_back((float)(0.8 * edge * edge * std::sin(2 * kPi * i / 4.0 + kPi / 2)));
	}
	meter.add(wave.data(), wave.size());
	EXPECT_NEAR(meter.sample_peak(), 0.8, 1e-6);
	EXPECT_NEAR(meter.true_peak(), 0.8, 0.01);
	// Fed in small pieces, the result is the same as fed at once.
	LoudnessMeter whole(48000, kStereo), pieces(48000, kStereo);
	std::vector<float> noise;
	uint32_t seed = 12345;
	for (int i = 0; i < 48000 * 2 * 3; ++i) {
		seed = seed * 1664525u + 1013904223u;
		noise.push_back((float)((int32_t)seed / 2147483648.0 * 0.3));
	}
	whole.add(noise.data(), noise.size() / 2);
	for (size_t at = 0; at < noise.size() / 2;) {
		const size_t n = std::min<size_t>(1 + at % 977, noise.size() / 2 - at);
		pieces.add(noise.data() + at * 2, n);
		at += n;
	}
	EXPECT_DOUBLE_EQ(whole.integrated(), pieces.integrated());
	EXPECT_DOUBLE_EQ(whole.true_peak(), pieces.true_peak());
	EXPECT_EQ(whole.blocks(), pieces.blocks());
}
