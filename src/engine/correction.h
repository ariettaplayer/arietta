// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A correction filter: what a measuring program works out for a room and its loudspeakers (or
// for headphones), handed over as impulse responses in audio files, and played by convolution
// (see convolver.h).
//
// The files of one correction:
//   - one file with one channel: the same filter for every channel;
//   - one file with as many channels as the audio: a filter per channel, in the file's order;
//   - several files with one channel each: a filter per channel. Files named "left" and
//     "right" (or "L" and "R") go to those channels, otherwise the order of the names decides;
//   - the same again for other sample rates. Measuring programs can write a filter for each
//     rate; the set made for the rate of the audio is used as it is.
//
// For audio at a rate no set was made for, the nearest set above it (or else the highest) is
// brought to that rate with Arietta's own resampler. A set made for a lower rate knows nothing
// about the frequencies above its own half rate, and nothing above them comes through it: the
// path line says so.
//
// What a filter raises may clip, so it is played lower by as much as its response rises above
// the line at its highest point; a filter that raises nothing is used as it is.
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/convolver.h"

namespace arietta {

struct FilterSet {
	uint32_t rate = 0;                                  // the sample rate the files are made for
	std::vector<std::vector<double>> responses;         // one for all channels, or one per channel
};

class Correction {
public:
	std::string name;
	std::vector<FilterSet> sets;                        // one per sample rate, lowest first

	bool empty() const { return sets.empty() || sets.front().responses.empty(); }
	// 1: the same filter for every channel; otherwise: for audio with this many channels.
	uint32_t filters() const { return empty() ? 0 : (uint32_t)sets.front().responses.size(); }
	bool fits(uint32_t channels) const { return filters() == 1 || (filters() != 0 && filters() == channels); }
	// The set that serves audio at a rate: the one made for it, else the nearest above, else the highest.
	const FilterSet* set_for(uint32_t rate) const;

	// The filters for one sample rate, ready for use.
	struct Ready {
		std::shared_ptr<const ConvolverPlan> plan;
		uint32_t made_for = 0;          // the rate of the set they come from
		size_t points = 0;              // the length of a response at the audio's rate
		double lowered_db = 0;          // 0 or below: what they are played lower by
		double top_hz = 0;              // not 0: nothing above this comes through (a set made for a lower rate)
		double edge_hz = 0;             // not 0: what lies above this is lowered (a set made for a higher rate)
	};
	// Made once per rate and kept. Null if there is nothing to make them from.
	std::shared_ptr<const Ready> ready(uint32_t rate) const;
	// The response at a frequency for a channel at a rate, in dB, as it is played (lowering included).
	double response_db(double hz, uint32_t rate, uint32_t channel = 0) const;

private:
	mutable std::mutex mutex_;
	mutable std::map<uint32_t, std::shared_ptr<const Ready>> ready_;
	mutable std::map<uint32_t, std::vector<std::vector<double>>> played_;   // the responses behind ready_, for response_db
};

// Reads the files of one correction (see the head of this file). False, and why, if they hold no
// usable filter or do not go together.
bool read_correction(const std::vector<std::string>& files, Correction& into, std::string* error = nullptr);
// The files of a folder that can be parts of a correction (audio files, by name), in name order.
std::vector<std::string> correction_files_in(const std::string& folder);

}  // namespace arietta
