// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How often an output that failed is opened again by itself: three times in a row, since one that
// keeps failing after it was opened again is broken, or is wanted by somebody else. In a row is
// what fails before sound has gone on for a while in between (or a pause has been kept: nothing was to
// be heard then); how long, the output says (Output::steady_after). The time that opening it and
// noticing its failure take says nothing: one that opens each time and then plays nothing until it is
// given up after half a minute fails for the same reason each time.

namespace arietta {

class Recoveries {
public:
	static constexpr int kMost = 3;
	// So many more seconds of sound have been played, or of a pause been kept.
	void went_on(double seconds) { gone_on_ += seconds; }
	// The output failed: whether to open it again. `steady`: so much between two failures makes the
	// second a new one.
	bool again(double steady) {
		if (gone_on_ > steady) count_ = 0;
		if (count_ >= kMost) return false;
		++count_;
		gone_on_ = 0;
		return true;
	}

private:
	int count_ = 0;
	double gone_on_ = 0;
};

}  // namespace arietta
