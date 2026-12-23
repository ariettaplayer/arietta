// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Images of audio CDs for the tests: a BIN file of the disc's sectors (16-bit stereo, low byte
// first, as rippers write them) and a cue sheet that lists the tracks with their CD-Text.
// libcdio reads such an image as it reads a disc in a drive.
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "test_files.h"

namespace cd_test {

using Bytes = std::vector<uint8_t>;

struct Track {
	std::string title, performer;
	size_t sectors = 75;               // 1/75 s each
	bool preemphasis = false;
	Bytes samples;                     // empty: noise made from the track's place on the disc
};

struct Disc {
	std::string cue;                   // the path to give as the drive
	Bytes all;                         // every sample of the disc, in order
	std::vector<size_t> starts;        // of each track, in sectors
};

inline Disc write_disc(const std::string& name, std::vector<Track> tracks, const std::string& album = {}, const std::string& performer = {}, size_t before = 0) {
	Disc disc;
	std::mt19937 noise(std::hash<std::string>{}(name) & 0xffffffffu);
	std::string cue;
	if (!performer.empty()) cue += "PERFORMER \"" + performer + "\"\n";
	if (!album.empty()) cue += "TITLE \"" + album + "\"\n";
	cue += "FILE \"" + name + ".bin\" BINARY\n";
	size_t at = before;                // (sectors of silence before track 1)
	disc.all.assign(before * 2352, 0);
	for (size_t i = 0; i < tracks.size(); ++i) {
		Track& t = tracks[i];
		if (t.samples.empty()) {
			// Noise at a level music has, not full scale: different on every sector.
			std::normal_distribution<double> level(0, 3000);
			for (size_t f = 0; f < t.sectors * 588 * 2; ++f) {
				const int16_t v = (int16_t)std::clamp(level(noise), -32768.0, 32767.0);
				t.samples.push_back((uint8_t)v);
				t.samples.push_back((uint8_t)((uint16_t)v >> 8));
			}
		}
		t.samples.resize(t.sectors * 2352, 0);
		disc.starts.push_back(at);
		char line[64];
		std::snprintf(line, sizeof line, "  TRACK %02zu AUDIO\n", i + 1);
		cue += line;
		if (!t.title.empty()) cue += "    TITLE \"" + t.title + "\"\n";
		if (!t.performer.empty()) cue += "    PERFORMER \"" + t.performer + "\"\n";
		if (t.preemphasis) cue += "    FLAGS PRE\n";
		if (i == 0 && before > 0) cue += "    INDEX 00 00:00:00\n";
		std::snprintf(line, sizeof line, "    INDEX 01 %02zu:%02zu:%02zu\n", at / 75 / 60, at / 75 % 60, at % 75);
		cue += line;
		disc.all.insert(disc.all.end(), t.samples.begin(), t.samples.end());
		at += t.sectors;
	}
	test_files::write_file(name + ".bin", disc.all);
	disc.cue = test_files::write_file(name + ".cue", Bytes(cue.begin(), cue.end()));
	return disc;
}

}  // namespace cd_test
