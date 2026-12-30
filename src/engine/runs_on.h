// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether the music runs on from one track into the one behind it: a live record, a mix, the movements
// of a work that are played without a pause. Where it does, a moment of nothing between the two is heard
// as a hole; where a track fades out or ends, and the next one begins behind a breath of silence, nobody
// notices whether that breath is a second longer. An output that cannot go from one file to the next
// without such a moment (many players on the network) needs to know which of the two it is.
//
// It is told by the sound: the last tenth of a second of the one and the first of the other. Any hundredth
// of a second among them that is all but silent is a pause.
#include "engine/source.h"

namespace arietta {

struct RunsOn {
	bool runs_on = false;
	double seconds = 0;                // how long the second one is
	bool seconds_known = false;
	AudioFormat format;                // ... and what it is (another kind of audio begins a stream of its own)
	TrackInfo info;                    // ... and what its file calls it
};

// Both files are opened for it (a second time, beside the one that plays) and a tenth of a second of each is
// read: some hundredths of a second in all. What was found is kept. Where that cannot be done (a disc in a
// drive, which must not be read at two places; a server; a file that cannot be read) the music is taken to
// run on: that is the answer which spoils nothing.
RunsOn runs_on(const TrackRef& first, const TrackRef& second);

}  // namespace arietta
