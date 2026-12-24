// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/level.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace arietta {

double LevelChoice::linear() const { return applies ? std::pow(10.0, db / 20.0) : 1.0; }

std::string LevelChoice::text() const {
	if (!applies) return {};
	char said[160];
	if (for_peaks) {
		if (at_its_rate)
			std::snprintf(said, sizeof said, "%.1f dB lower by Arietta (room for %s)", std::fabs(db),
			              by_album ? "the album's peaks, which go above full scale in or between the samples of its lossy files"
			                       : "its peaks, which go above full scale in or between the samples of this lossy file");
		else if (by_album)
			std::snprintf(said, sizeof said, "%.1f dB lower by Arietta (room for the album's peaks between samples at the new rate)", std::fabs(db));
		else
			std::snprintf(said, sizeof said, "%.1f dB lower by Arietta (room for the peaks between its samples, which its new rate brings out)", std::fabs(db));
		return said;
	}
	const char* whose = by_album ? "the album's loudness" : "the track's loudness";
	if (limited) std::snprintf(said, sizeof said, "%.1f dB %s by Arietta (%s; %.1f dB would clip)", std::fabs(db), db < 0 ? "lower" : "higher", whose, wanted_db);
	else std::snprintf(said, sizeof said, "%.1f dB %s by Arietta (%s)", std::fabs(db), db < 0 ? "lower" : "higher", whose);
	return said;
}

LevelChoice choose_level(LevelMode mode, const LoudnessValues& v, bool among_its_album, double target_lufs) {
	LevelChoice choice;
	if (mode == LevelMode::Off || !v.any()) return choice;
	// Which of the two numbers: the one asked for, or the other one rather than none.
	const bool want_album = mode == LevelMode::Album || (mode == LevelMode::Auto && among_its_album);
	choice.by_album = want_album ? v.has_album : !v.has_track;
	const double gain = choice.by_album ? v.album_gain_db : v.track_gain_db;
	// The highest sample that goes with it; of an album whose own is not known, the track's will do
	// (the album's is at least that, so this is only a help where nothing better is known).
	double peak = choice.by_album ? v.album_peak : v.track_peak;
	if (peak <= 0 && choice.by_album) peak = v.track_peak;
	choice.wanted_db = gain + (target_lufs + 18.0);
	// Never further up than the highest sample allows, and not up at all if that is not known.
	// (A peak above full scale, which lies between the samples of a loud master, means: a little
	// lower than its loudness alone asks for.)
	const double room_db = peak > 0 ? -20.0 * std::log10(peak) : 0.0;
	choice.db = std::min(choice.wanted_db, room_db);
	choice.limited = choice.db < choice.wanted_db - 0.005;
	choice.applies = std::fabs(choice.db) >= 0.005;
	return choice;
}

LevelChoice with_room_for_peaks(LevelChoice level, const LoudnessValues& v, bool among_its_album, bool at_its_rate) {
	if (level.applies) return level;
	// A stale album tag must never override a higher peak measured for the track.
	const bool album = among_its_album && v.album_peak > 0 && v.album_peak >= v.track_peak;
	const double peak = album || !(v.track_peak > 0) ? v.album_peak : v.track_peak;
	if (!(peak > 1.0)) return level;
	// And a tenth of a dB more: the meter reads a peak between samples within 0.023 dB for music,
	// a resampler of another ratio may find it a little higher (a tone at a quarter of the rate,
	// begun out of silence, 0.008 dB at six times the rate).
	level.by_album = album;
	level.at_its_rate = at_its_rate;
	level.db = -20.0 * std::log10(peak) - 0.1;
	level.applies = level.for_peaks = level.db <= -0.005;
	return level;
}

}  // namespace arietta
