// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Bringing the library up to date with what is in its folders.
//
// A scan walks the folders, compares what it finds with what the library knows (by size and time of
// each file), and reads only the files that are new or changed. So the first scan takes as long as
// reading every file's tags takes, and later ones as long as listing the folders.
//
// - A file that is gone from one place and found in another (moved, renamed, copied, or tagged and
//   renamed in one go) keeps its tracks, with their ratings, counts, corrections and places in playlists; and what is found
//   under a known name goes on with them only where it can be the same song. Which recording lies in which file is decided in
//   whereabouts.h, by what the files hold now. What is found nowhere is missing, and has everything again when it comes back.
// - A folder that cannot be reached, or that is empty where the library knows files (a drive that
//   is not mounted), is left alone: nothing in it is marked as missing. One that goes while its
//   files are read is left alone from then on, and a file that cannot be opened is asked for again
//   at the next scan: only a file that was there and harms its reader is noted for what it is. A scan that could not look
//   at something says so, does not count as one that did, and forgets nothing.
// - A file that stays gone is forgotten after 30 days (as the scans count them: Library::finish_changes),
//   but not while its folder is still there and empty, or was a place where a disk was mounted that is gone with it:
//   that is what is left of a disk mounted inside a library folder when it is not.
// - Files are read by helper processes (probe_pool.h).
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "library/library.h"

namespace arietta {

// A cue sheet says which tracks the audio files beside it hold: when one comes, goes or changes they are to be read again.
// So the library keeps, as the time of each audio file of a folder, the file's own and this number of the folder's sheets, added
// (0: there are none). Nothing where it cannot be said just now.
std::optional<uint64_t> sheets_in(const std::string& folder);

struct ScanProgress {
	enum class Stage { Listing, Reading, Finishing } stage = Stage::Listing;
	size_t found = 0;                  // audio files seen so far
	size_t to_read = 0, read = 0;
	std::string current;               // the folder being listed or the file just read
};

struct ScanOptions {
	std::string helper;                // the arietta-probe program; empty: the default
	unsigned workers = 0;
	double seconds_per_file = 120;
	int64_t only_root = 0;             // 0: every folder of the library
	std::function<void(const ScanProgress&)> progress;
	std::function<bool()> cancelled;
	// A long scan writes what it has every `step_seconds` (and every 500 files), albums put
	// together and all, and says so here: what was read so far can be shown while the rest is read.
	// 0: after every file. (What a helper read goes into the library a hundred files or a quarter of
	// a second at a time, never in a transaction that waits for a helper.)
	std::function<void()> step;
	double step_seconds = 2;
};

struct ScanResult {
	size_t found = 0;                  // audio files in the folders
	size_t added = 0, changed = 0, unchanged = 0;
	size_t moved = 0;                  // recognised in a new place or under a new name
	size_t back = 0;                   // were missing and are there again
	size_t missing = 0;                // known, and not found this time
	std::vector<std::pair<std::string, std::string>> unreadable;   // file and why, of those read this time
	std::vector<std::pair<std::string, std::string>> skipped_roots;   // folder and why it was left alone
	// Folders that could not be listed (wholly or partly: permissions, a link that leads nowhere now,
	// an error of the disk) with files of the library under them, which were left as they were.
	std::vector<std::string> unlisted;
	// Files the library knows that a folder lists and the system can say nothing of just now (or a sheet beside them
	// that says which tracks they hold): what is known of them was left as it was.
	std::vector<std::string> unseen;
	// Music and folders left out because their name has no text (listed_name in engine/path_text.h),
	// as near as it can be shown.
	std::vector<std::string> nameless;
	bool isolated = true;              // files were read by helper processes
	bool cancelled = false;
	double seconds = 0;
};

ScanResult scan(Library& library, const ScanOptions& options = {});

}  // namespace arietta
