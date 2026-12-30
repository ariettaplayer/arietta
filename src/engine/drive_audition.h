// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How a drive is best read, found by trying it before its first rip. Drives take the same command
// differently: some stall or refuse where error pointers are asked for in 294 bytes a sector and
// give them in 296, or only one sector a command; some flag everything or slow to a crawl over
// them; some give the sub-channel before the pointers; old ones know another command. No list of
// drives is complete, so each is tried: a stretch of music read plainly twice alike is the measure, and
// the first way of read_ways() that gives the same audio, at a third of that pace at least,
// without a stall and without flags on sectors that came rightly, is the drive's.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "engine/rip_drive.h"

namespace arietta {

struct WayTried {
	ReadWay way;
	bool good = false;
	double pace = 0;           // times the music's; 0 where it was given up
	std::string why;           // what was wrong with it, in words; empty where nothing was
};

struct Audition {
	bool sure = false;         // a stretch was found that reads alike twice: what follows was measured
	ReadWay way;
	bool q = false;            // each sector's Q can be had with it
	bool q_slow = false;       // but the drive reads much slower where it is asked for
	double plain_pace = 0, pace = 0, q_pace = 0;     // timed from the first read's end, the way to it left out
	std::vector<WayTried> tried;
	std::map<int32_t, bool> slow;                    // what came after seconds meanwhile, and may lie in the drive's memory now (DriveTraits::slow_gave)
	std::string words() const; // for the log, one line
};

constexpr double kReadStalls = 2.0;   // seconds: no drive takes so long over a read it can do, once it turns

// Takes some seconds on most drives, half a minute on one that stalls at every way. `stop`: given up.
Audition audition(RipDrive& drive, const std::function<bool()>& stop = {});

}  // namespace arietta
