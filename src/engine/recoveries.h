// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How often an output that failed is opened again by itself: three times in a row, since one that
// keeps failing after it was opened again is broken, or is wanted by somebody else. In a row is
// what fails before it has gone on for a while; how long, the output says (Output::steady_after).

namespace arietta {

class Recoveries {
public:
	static constexpr int kMost = 3;
	// The output failed at `now` (seconds, by any clock that only goes on): whether to open it again.
	// `steady`: the seconds after which a failure is a new one.
	bool again(double now, double steady) {
		if (now - last_ > steady) count_ = 0;
		if (count_ >= kMost) return false;
		++count_;
		last_ = now;
		return true;
	}

private:
	int count_ = 0;
	double last_ = -1e9;
};

}  // namespace arietta
