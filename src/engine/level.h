// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Playing everything equally loud ("ReplayGain"): what is known about a track's loudness, and the
// rule for how much to turn it up or down. The measuring is in loudness.h; this is what a player
// does with the numbers, whether they were measured by Arietta or written into the file's tags
// by another program.
//
// - By tracks: every track at the same loudness. Right for a mix of single songs.
// - By albums: every album at the same loudness, its tracks keeping their loudness against each
//   other (the quiet song stays the quiet song). Right for albums.
// - Automatic: by albums where a track plays among others of its album, by tracks where it
//   stands alone.
// A track is never turned up further than its highest sample allows: nothing clips because of
// this. Where that highest sample is not known, it is not turned up at all.
#include <cmath>
#include <string>

#include "engine/phrase.h"

namespace arietta {

// What a file's tags say of its loudness is believed only where it can be so: a gain from -30 to
// +20 dB (ReplayGain's scanners give about -15 for the loudest masters and +15 for quiet classical
// music), and a peak up to 4 (a loud master's true peak lies a little above 1) that is not more than
// 10 dB below the loudness the gain says (music peaks above its loudness). "+60 dB" with a peak of
// 0.001 raised a file of ordinary loudness 60 dB, clipped at full scale. A peak not believed is 0:
// nothing is raised then. Arietta's own measurements are made of the samples and are not held to it.
inline constexpr double kLeastGain = -30.0, kMostGain = 20.0;
inline bool believable_gain(double db) { return std::isfinite(db) && db >= kLeastGain && db <= kMostGain; }
inline double believable_peak(double peak, double gain_db) {
	if (!std::isfinite(peak) || peak <= 0 || peak > 4.0) return 0;
	return 20.0 * std::log10(peak) >= -18.0 - gain_db - 10.0 ? peak : 0.0;
}

struct LoudnessValues {
	bool has_track = false, has_album = false;
	// What to add, in dB, so that the track (the album) is as loud as the reference, -18 LUFS.
	double track_gain_db = 0, album_gain_db = 0;
	// The highest sample of the track (the album), 1.0 = full scale; 0: not known.
	double track_peak = 0, album_peak = 0;
	// Tells its album from others; empty: not said (the player then goes by the folder).
	std::string album;

	bool any() const { return has_track || has_album; }
};

enum class LevelMode { Off, Track, Album, Auto };

struct LevelChoice {
	bool applies = false;              // the track is played at another level than its own
	double db = 0;                     // by this much
	double wanted_db = 0;              // what would make it as loud as the rest; more than `db` if that would clip
	bool by_album = false;
	bool limited = false;
	bool for_peaks = false;            // lowered for its peaks alone (with_room_for_peaks)
	bool at_its_rate = false;          // for those of a lossy file as it decodes, not for those another rate brings out
	double linear() const;
	// For the signal path: "6.5 dB lower by Arietta (the album's loudness)".
	Fact said() const;
	std::string text() const { return said().words; }
};

// `among_its_album`: other tracks of its album come before or after it in the queue.
// `target_lufs`: how loud everything is to be (-18 is ReplayGain's own reference).
LevelChoice choose_level(LevelMode mode, const LoudnessValues& values, bool among_its_album, double target_lufs = -18.0);

// Where Arietta changes the rate, the peaks between a loud master's samples become samples above
// full scale, which the device cuts off. A track played at its own level whose peak is known (the
// meter's true peak) is lowered by as much as that lies above full scale and 0.1 dB; one played at a level
// of its loudness is within its peak already (choose_level), and one whose peak is not known is
// left as it is (its samples over full scale are counted and said).
// For adjacent tracks on an album, use its common peak so their relative levels survive.
// `at_its_rate`: the rate stays, and the track is a lossy file (Source::lossy). A loud master's own
// samples come above full scale out of the decoder of such a file, and the device cuts them off. The
// peak known is the one between samples as a rule (the meter's true peak; the library keeps no
// other), so a file whose peaks go above full scale only there is lowered as well: a little more
// than its samples need, and what a converter's own filter would make of them has room too. Lossless
// audio with such peaks is left alone, since that would cost it its own samples; a lossy file has none.
LevelChoice with_room_for_peaks(LevelChoice level, const LoudnessValues& values, bool among_its_album = false, bool at_its_rate = false);

}  // namespace arietta
