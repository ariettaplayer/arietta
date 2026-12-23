// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a drive does when the same stretch of a disc is read in different ways: how fast, with or
// without error pointers, in pieces of which size, and the way playing a disc reads it. For a
// drive that stalls or gives silence without saying so (arietta-library drive-test); nothing
// is written and no track is ripped.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/rip_drive.h"

namespace arietta {

struct DriveWay {
	std::string name;
	int kbs = 0;               // the speed asked for; 0 the highest
	bool c2 = true;
	int piece = 16;            // sectors a read
	int rest_every = 0;        // after so many sectors in a row one is read far away; 0: never
	bool as_music = false;     // through the system, as playing does
	int c2_bytes = 294;        // how the pointers are asked for (ReadWay::c2)
};

struct DriveWayResult {
	DriveWay way;
	int sectors = 0;                       // that were read, of those asked for
	double seconds = 0, longest = 0;       // in all, and of one read
	int refused = 0;                       // reads the drive said it could not do
	struct Slow {
		int at = 0;                        // sectors from the start of the stretch
		double seconds = 0;
		int empty = 0;                     // sectors of it that came as silence
		std::string answer;                // RipDrive::last_answer()
	};
	std::vector<Slow> slow;                // reads that took two seconds or more
	int empty = 0;                         // sectors that came as nothing but silence
	int flagged = 0;                       // sectors with error pointers
	int asked = 0;                         // sectors of the stretch
	int missing = 0;                       // of those, what was refused or not come to
	int compared = 0;                      // sectors that another way gave as well
	int otherwise = 0;                     // sectors that came otherwise than in most of the ways
	int tied = 0;                          // sectors where no answer came more often than another, so none is the measure
};

std::vector<DriveWay> drive_ways();
// Reads `sectors` from `from` in every way, each until it is through or has taken `most_seconds`.
// `told` is given each result as it is there (without `otherwise`, which needs them all).
std::vector<DriveWayResult> test_drive(RipDrive& drive, const std::vector<DriveWay>& ways, int32_t from, int sectors, double most_seconds,
                                       const std::function<void(const DriveWayResult&)>& told = {});
std::string drive_way_text(const DriveWayResult& result);
// What the ways gave beside each other, in words: alike only where every way gave all of it alike.
std::string drive_test_words(const std::vector<DriveWayResult>& all);

}  // namespace arietta
