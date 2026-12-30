// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The names the listener put right in the library (Library::correct) written into the files
// themselves, for an album, a track, or everything.
//
// Each file is done the way tag_writer.h describes: a copy beside it, checked, then put in
// the file's place. The copy and its checks are made by helper processes (probe_pool.h): a
// file that brings down what writes its tags or decodes it costs a helper, and its copy is
// thrown away. The one step that changes anything, the copy taking the file's name, is done
// here, by the caller's own process, once the helper has answered that all is well.
//
// A file that has been written no longer needs its corrections: they are taken out of the
// library, and the file is marked to be read at the next scan. **Run a scan afterwards.**
// A file that could not be written keeps its corrections, and the reason comes back.
//
// With `ratings`, the same is done for the library's ratings instead (Library::ratings_work):
// each file whose track is rated otherwise than the file says gets the rating, where other
// programs look for one (tag_writer.cpp: rating_edits, edit_popm), and the library notes
// that the file says it now. With loudness, the same for what Arietta measured
// (Library::loudness_tags_work): ReplayGain's tags, or an Opus file's R128 gains.
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "library/library.h"

namespace arietta {

// What is written into the files.
enum class Written { Names, Ratings, Loudness };

struct NamesProgress {
	size_t files = 0, done = 0;
	std::string current;               // the file done last
};

struct NamesOptions {
	std::string helper;                // the arietta-probe program; empty: the default
	unsigned workers = 0;              // 0: two (the work is mostly reading and writing the disk)
	double seconds_per_file = 0;       // a file that takes longer is given up; 0: by the file's length
	std::function<void(const NamesProgress&)> progress;
	std::function<bool()> cancelled;
	Written what = Written::Names;
};

struct NamesResult {
	size_t written = 0;                // files that have the names now
	size_t already = 0;                // files that said all of it already
	std::vector<std::pair<std::string, std::string>> kept;      // file, and why its names stay in the library only
	bool cancelled = false;
	bool isolated = true;              // done by helper processes
};

// What would be done, without doing any of it: the same lists, from reading the files' tags.
// `written` then counts the files that would be written.
NamesResult names_plan(Library& library, int64_t album = 0, int64_t track = 0, Written what = Written::Names, const std::function<bool()>& cancelled = {});

NamesResult write_library_names(Library& library, int64_t album = 0, int64_t track = 0, const NamesOptions& options = {});

}  // namespace arietta
