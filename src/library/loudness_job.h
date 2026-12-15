// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Measuring how loud the library's music is, so that it can be played equally loud.
//
// Every track that has no measurement yet is decoded from its first sample to its last (in helper
// processes, like the reading of tags: probe_pool.h) and measured; an album is then measured from
// its tracks together. The numbers go into the library, not into the files. It is work for the
// processor in proportion to the music: roughly a minute for every twenty hours on a fast machine,
// more for DSD and much more for DST. It can be stopped; albums that were done stay done.
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "library/library.h"

namespace arietta {

struct MeasureProgress {
	size_t tracks = 0, tracks_done = 0;
	size_t albums = 0, albums_done = 0;
	std::string current;               // the track measured last
};

struct MeasureOptions {
	std::string helper;                // the arietta-probe program; empty: the default
	unsigned workers = 0;              // 0: half the processors, six at most
	bool again = false;                // also what has been measured
	std::set<int64_t> passed_over;     // tracks whose albums are left for now (unless `again`)
	std::function<void(const MeasureProgress&)> progress;
	std::function<bool()> cancelled;
};

struct MeasureResult {
	size_t tracks = 0, albums = 0;     // measured this time
	std::vector<std::pair<std::string, std::string>> problems;       // track and why it could not be measured
	std::vector<int64_t> failed;       // those tracks: not stored, so their albums are to be measured still
	double music_seconds = 0;          // how much music went through
	double seconds = 0;                // how long it took
	bool isolated = true;              // done by helper processes
	bool cancelled = false;
};

MeasureResult measure_library(Library& library, const MeasureOptions& options = {});

}  // namespace arietta
