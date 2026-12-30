// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Noticing that something changed in the library's folders, so that a scan runs when there is
// something to find and not otherwise.
//
// The watch does not say what changed: the scan finds that out, and finds it cheaply (scanner.h).
// It says "now", once, after things have been quiet for a moment: a copied album is a thousand
// events and one scan. Only what the scan looks at counts (audio files, images, cue sheets,
// playlist files, folders), and nothing whose name begins with a dot.
//
// A folder that cannot be reached (a drive that is not plugged in) is looked for again every few
// seconds, and its return is a change like any other.
//
// What the system gives for this differs from one system to the next; this file is the same for
// all. watch_inotify.cpp is the one for Linux: it needs one watch per folder, and a system allows
// only so many (`refused` counts the folders that got none; changes there wait for the next scan).
// watch_windows.cpp is Windows': one watch takes in a library folder with all that is in it.
// Changes made on another computer to a folder on a network share are not seen by any of this:
// such a folder is looked through again now and then instead (`on_network_share`; the app does
// it every quarter of an hour, and a scan where nothing changed only compares sizes and times).
#include <chrono>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace arietta {

class FolderWatch {
public:
	struct Options {
		std::chrono::milliseconds quiet{2000};         // a change is reported once nothing more happened for this long ...
		std::chrono::milliseconds at_most{20000};      // ... but no later than this after the first one
		std::chrono::milliseconds look_again{10000};   // how often a folder that could not be reached is looked for
		std::chrono::milliseconds look_at_shares{15 * 60 * 1000};   // for the app: a library folder on a network share is
		                                                            // looked through again this long after the last scan
	};
	struct State {
		size_t folders = 0;                            // folders being watched
		size_t refused = 0;                            // folders the system would not watch
		size_t unreachable = 0;                        // library folders that are not there now
		bool failed = false;                           // the system gave no way to watch: nothing is reported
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
	// Ends the watching, and what waits for it: a large library on a slow share takes minutes to go
	// through, and quitting must not. Nothing is reported from then on.
	void stop();
	State state() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// Whether a folder lies on a network share: NFS, SMB, and the like, or a FUSE file system that
// reaches another computer (sshfs, rclone, a share the desktop mounted through gvfs). Linux: read
// from /proc/self/mountinfo, which never touches the share (a share that does not answer cannot
// hold the caller up there; the folder's path is made canonical first, which can). Windows: a
// drive the system says is remote, or a path that begins with two slashes. Elsewhere: never.
// ARIETTA_TEST_NETWORK_SHARES ("|" between them) names folders to be taken for shares, for tests.
bool on_network_share(const std::string& folder);
// The places inside a folder where another disk is mounted now (Linux; elsewhere none is said), by their paths in it.
// ARIETTA_TEST_DISKS: more of them, whole paths with "|" between (tests).
std::set<std::string> disks_mounted_in(const std::string& folder);

// Which mounts a list of folders lies on and which lie in them, from the text of a mountinfo file: a disk
// mounted over a library folder changes nothing the watches see.
std::string mounts_about(const std::vector<std::string>& folders, const std::string& mountinfo);

// The pure parts of that, for tests: the mount point and file system type of the mount a path
// lies on, from the text of a mountinfo file; and whether a file system type is a network's.
bool mount_of(const std::string& path, const std::string& mountinfo, std::string& point, std::string& type);
bool network_file_system(const std::string& type);

}  // namespace arietta
