// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Whether the music of one track runs on into the next (runs_on.h): what decides whether a player on the network that
// makes a gap between two tracks may be given them one by one.
#include <gtest/gtest.h>

#include <cmath>
#include <random>

#include "engine/player.h"
#include "engine/runs_on.h"
#include "test_files.h"

using namespace arietta;

namespace {

// Two channels of 16 bits at 44.1 kHz: noise, `level` at the top, from one second to another.
std::vector<uint8_t> noise(double seconds, double level, double from, double to, unsigned seed) {
	std::mt19937 rng(seed);
	std::uniform_real_distribution<double> value(-level, level);
	std::vector<uint8_t> out;
	for (size_t i = 0; i < (size_t)(seconds * 44100); ++i)
		for (int c = 0; c < 2; ++c) {
			const double t = (double)i / 44100;
			const int s = t >= from && t < to ? (int)std::lround(value(rng) * 32767) : 0;
			out.push_back((uint8_t)s), out.push_back((uint8_t)(s >> 8));
		}
	return out;
}
TrackRef file(const std::string& name, const std::vector<uint8_t>& audio) { return {test_files::write_file("runs-on-" + name + ".wav", test_files::wav(2, 44100, 16, audio))}; }

}  // namespace

TEST(RunsOn, APauseAtEitherSideOfTheBorderIsHeardAndMusicIsNot) {
	const TrackRef whole = file("whole", noise(2, 0.3, 0, 2, 1)), other = file("other", noise(2, 0.3, 0, 2, 2));
	const TrackRef ends = file("ends", noise(2, 0.3, 0, 1.95, 3)), begins = file("begins", noise(2, 0.3, 0.05, 2, 4));
	// Hiss at -75 dBFS is a pause, music as quiet as -50 is not.
	const TrackRef hiss = file("hiss", noise(2, 0.0003, 0, 2, 5)), quiet = file("quiet", noise(2, 0.0055, 0, 2, 6));
	EXPECT_TRUE(runs_on(whole, other).runs_on);
	EXPECT_NEAR(runs_on(whole, other).seconds, 2, 1e-9);
	EXPECT_TRUE(runs_on(whole, other).seconds_known);
	EXPECT_FALSE(runs_on(ends, other).runs_on);
	EXPECT_FALSE(runs_on(whole, begins).runs_on);
	EXPECT_FALSE(runs_on(hiss, whole).runs_on);
	EXPECT_FALSE(runs_on(whole, hiss).runs_on);
	EXPECT_TRUE(runs_on(whole, quiet).runs_on);
	EXPECT_TRUE(runs_on(quiet, whole).runs_on);
	// Asked again, it is what it was; the other way round it is another pair.
	EXPECT_FALSE(runs_on(ends, other).runs_on);
	EXPECT_TRUE(runs_on(other, ends).runs_on);
}

// A file replaced since is looked into again.
TEST(RunsOn, AFileReplacedIsLookedIntoAgain) {
	const TrackRef one = file("stays", noise(1, 0.3, 0, 1, 21)), two = file("replaced", noise(1, 0.3, 0.5, 1, 22));
	EXPECT_FALSE(runs_on(one, two).runs_on);
	file("replaced", noise(2, 0.3, 0, 2, 23));
	EXPECT_TRUE(runs_on(one, two).runs_on);
	EXPECT_NEAR(runs_on(one, two).seconds, 2, 1e-9);
}

// What cannot be looked into is taken to run on: rather no title on a player's screen than a gap in the music.
TEST(RunsOn, WhatCannotBeLookedIntoIsTakenToRunOn) {
	const TrackRef pause = file("pause", noise(1, 0.3, 0, 0.9, 7));
	EXPECT_TRUE(runs_on(pause, {"/nowhere/at-all.flac"}).runs_on);
	EXPECT_FALSE(runs_on(pause, {"/nowhere/at-all.flac"}).seconds_known);
	EXPECT_TRUE(runs_on(pause, {"http://127.0.0.1:9/a-station"}).runs_on);
	TrackRef disc{"cdda://some.disc-/dev/none"};
	disc.subtrack = 1;
	EXPECT_TRUE(runs_on(disc, disc).runs_on);
}

// Two parts of one file (a cue sheet's): the border is where the sheet says.
TEST(RunsOn, PartsOfOneFileMeetWhereTheSheetSays) {
	std::vector<uint8_t> audio = noise(2, 0.3, 0, 1.9, 8);
	const std::vector<uint8_t> more = noise(4, 0.3, 0, 4, 9);
	audio.insert(audio.end(), more.begin(), more.end());
	const TrackRef all = file("image", audio);
	const auto part = [&](double from, double to) {
		TrackRef p = all;
		p.from = from, p.to = to;
		return p;
	};
	EXPECT_FALSE(runs_on(part(0, 2), part(2, 4)).runs_on);
	EXPECT_TRUE(runs_on(part(2, 4), part(4, 6)).runs_on);
	EXPECT_NEAR(runs_on(part(2, 4), part(4, 6)).seconds, 2, 1e-9);
}
