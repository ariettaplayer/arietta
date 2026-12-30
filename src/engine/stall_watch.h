// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether sound that is to go on has stopped going on. The one way every output looks at that: what counts
// is that it got further than it ever was (audio taken, a place played), never that a device called,
// answered or could be asked, nor that it says something else than before: a driver that is stuck does all
// of that, and a player's clock may go back and forth between two places.
#include <algorithm>
#include <cstdint>

namespace arietta {

class StallWatch {
public:
	// Looked at now and then. `owed`: something is to come (audio waits to be taken or played, or an end to be
	// reached, and nothing is paused). `at`: how far it has come, in any unit that only grows. True once it
	// has been seen to come no further for `limit_ms`: a gap between two looks counts for half of that at most,
	// since a program that was stopped for a while, or a computer that slept, saw nothing of the device either.
	bool stalled(bool owed, uint64_t at, int64_t now_ms, int64_t limit_ms) {
		if (!owed || looked_ < 0 || at > furthest_) {
			furthest_ = at;
			stood_ = 0;
		} else {
			stood_ += std::min(now_ms - looked_, limit_ms / 2);
		}
		looked_ = now_ms;
		return stood_ >= limit_ms;
	}
	// What is counted begins anew (another stream).
	void begin_again() { looked_ = -1; }

private:
	uint64_t furthest_ = 0;
	int64_t stood_ = 0;                 // for how long it has been seen to come no further
	int64_t looked_ = -1;               // when it was last looked at; below 0: not yet
};

}  // namespace arietta
