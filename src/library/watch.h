// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Noticing that something changed in the library's folders, so that a scan runs when there is
// something to find and not otherwise.
//
// The watch does not say what changed: the scan finds that out, and finds it cheaply (scanner.h).
// It says "now", once, after things have been quiet for a moment: a copied album is a thousand
// events and one scan. Only what the scan looks at counts (audio files, images, cue sheets,
// folders), and nothing whose name begins with a dot.
//
// A folder that cannot be reached (a drive that is not plugged in) is looked for again every few
// seconds, and its return is a change like any other.
//
// What the system gives for this differs from one system to the next; this file is the same for
// all. watch_inotify.cpp is the one for Linux: it needs one watch per folder, and a system allows
// only so many (`refused` counts the folders that got none; changes there wait for the next scan).
// watch_windows.cpp is Windows': one watch takes in a library folder with all that is in it.
// Changes made on another computer to a folder on a network share are not seen by any of this.
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace arietta {

class FolderWatch {
public:
	struct Options {
		std::chrono::milliseconds quiet{2000};         // a change is reported once nothing more happened for this long ...
		std::chrono::milliseconds at_most{20000};      // ... but no later than this after the first one
		std::chrono::milliseconds look_again{10000};   // how often a folder that could not be reached is looked for
	};
	struct State {
		size_t folders = 0;                            // folders being watched
		size_t refused = 0;                            // folders the system would not watch
		size_t unreachable = 0;                        // library folders that are not there now
	};

	// `changed` is called from a thread of the watch's own.
	explicit FolderWatch(std::function<void()> changed, Options options);
	explicit FolderWatch(std::function<void()> changed) : FolderWatch(std::move(changed), Options{}) {}
	~FolderWatch();
	FolderWatch(const FolderWatch&) = delete;
	FolderWatch& operator=(const FolderWatch&) = delete;

	// Whether this system has a way to watch at all. Without one, nothing is ever reported.
	static bool available();
	// The library's folders: they and everything in them are watched from now on, and nothing else.
	void set_roots(std::vector<std::string> roots);
	// Returns when the folders given last are being watched: what changes after that is reported.
	void wait_until_watching();
	State state() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}  // namespace arietta
