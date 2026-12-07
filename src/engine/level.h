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
#include <string>

namespace arietta {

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
	double linear() const;
	// For the signal path: "6.5 dB lower by Arietta (the album's loudness)".
	std::string text() const;
};

// `among_its_album`: other tracks of its album come before or after it in the queue.
// `target_lufs`: how loud everything is to be (-18 is ReplayGain's own reference).
LevelChoice choose_level(LevelMode mode, const LoudnessValues& values, bool among_its_album, double target_lufs = -18.0);

}  // namespace arietta
