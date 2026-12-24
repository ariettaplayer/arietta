// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The folder watch: what counts as a change, and that many changes are one report.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "engine/path_text.h"
#include "library/walk.h"
#include "library/watch.h"
#include "portable.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

struct Watched {
	fs::path root;
	std::atomic<int> reports{0};
	std::unique_ptr<FolderWatch> watch;

	explicit Watched(const std::string& name, bool make = true) {
		root = test_files::temp_dir() / name;
		fs::remove_all(root);
		if (make) fs::create_directories(root);
		FolderWatch::Options options;
		options.quiet = 60ms;
		options.at_most = 400ms;
		options.look_again = 50ms;
		watch = std::make_unique<FolderWatch>([this] { ++reports; }, options);
		watch->set_roots({root.generic_string()});
		watch->wait_until_watching();
	}
	~Watched() {
		watch.reset();
		fs::remove_all(root);
	}
	void put(const std::string& inside, const std::string& content = "x") {
		const fs::path path = root / inside;
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << content;
	}
	// Waits for a report; false if none came in time.
	bool reported(int at_least = 1, std::chrono::milliseconds within = 3000ms) {
		const auto until = std::chrono::steady_clock::now() + within;
		while (reports.load() < at_least) {
			if (std::chrono::steady_clock::now() > until) return false;
			std::this_thread::sleep_for(5ms);
		}
		return true;
	}
	// Long enough for a report to have come if one were due.
	bool stays_quiet(std::chrono::milliseconds for_this_long = 350ms) {
		const int before = reports.load();
		std::this_thread::sleep_for(for_this_long);
		return reports.load() == before;
	}
};

}  // namespace

#define NEEDS_A_WATCH() \
	if (!FolderWatch::available()) GTEST_SKIP() << "this system has no folder watch"

TEST(FolderWatch, ANewAudioFileIsReported) {
	NEEDS_A_WATCH();
	Watched w("watch-new");
	EXPECT_EQ(w.watch->state().folders, 1u);
	EXPECT_TRUE(w.stays_quiet());
	w.put("song.flac");
	EXPECT_TRUE(w.reported());
}

TEST(FolderWatch, ManyChangesAtOnceAreOneReport) {
	NEEDS_A_WATCH();
	Watched w("watch-many");
	for (int i = 0; i < 40; ++i) w.put("track" + std::to_string(i) + ".flac");
	ASSERT_TRUE(w.reported());
	EXPECT_TRUE(w.stays_quiet());
	EXPECT_EQ(w.reports.load(), 1);
}

TEST(FolderWatch, ChangesThatGoOnAreReportedBeforeTheyEnd) {
	NEEDS_A_WATCH();
	Watched w("watch-long");
	// Something is written every 20 ms for a second and a half: quiet never comes, a report does.
	const auto started = std::chrono::steady_clock::now();
	std::ofstream file(w.root / "long.flac", std::ios::binary);
	while (std::chrono::steady_clock::now() - started < 1500ms) {
		file << "more" << std::flush;
		std::this_thread::sleep_for(20ms);
	}
	EXPECT_GE(w.reports.load(), 2);
	file.close();
	EXPECT_TRUE(w.reported(w.reports.load() + 1));     // and one more when it is done
}

TEST(FolderWatch, WhatTheScanDoesNotLookAtIsNotReported) {
	NEEDS_A_WATCH();
	Watched w("watch-other");
	w.put("notes.txt");
	w.put(".hidden.flac");
	w.put("library.db-journal");
	w.put(".directory");
	EXPECT_TRUE(w.stays_quiet());
	w.put("cover.jpg");
	EXPECT_TRUE(w.reported(1));
	w.put("album.cue");
	EXPECT_TRUE(w.reported(2));
}

TEST(FolderWatch, AFolderMadeLaterIsWatchedToo) {
	NEEDS_A_WATCH();
	Watched w("watch-deeper");
	fs::create_directories(w.root / "Artist" / "Album");
	ASSERT_TRUE(w.reported(1));
	ASSERT_TRUE(w.stays_quiet());
	EXPECT_EQ(w.watch->state().folders, 3u);
	w.put("Artist/Album/01.flac");
	EXPECT_TRUE(w.reported(2));
}

// A folder watched before another came is watched after it too. A folder that comes opens every
// watch anew on Windows, and under Wine a recursive watch reports only what lies in folders the
// program has gone through since it began: in 2026-12-11's version, which went through only the
// folders it had not counted, nothing under the library folder was reported after the first folder
// came (this test, and the two before and after it).
TEST(FolderWatch, AFolderThereBeforeIsStillWatchedAfterAnotherComes) {
	NEEDS_A_WATCH();
	Watched w("watch-before");
	w.put("old/one.flac");
	ASSERT_TRUE(w.reported(1));
	ASSERT_TRUE(w.stays_quiet());
	w.watch->set_roots({w.root.generic_string()});   // given anew: everything gone through
	w.watch->wait_until_watching();
	fs::create_directories(w.root / "new");
	ASSERT_TRUE(w.reported(2));
	ASSERT_TRUE(w.stays_quiet());
	w.put("old/two.flac");
	EXPECT_TRUE(w.reported(3));
	w.put("new/three.flac");
	EXPECT_TRUE(w.reported(4));
}

TEST(FolderWatch, RenamingDeletingAndMovingAreReported) {
	NEEDS_A_WATCH();
	Watched w("watch-moves");
	w.put("a/one.flac");
	ASSERT_TRUE(w.reported(1));
	ASSERT_TRUE(w.stays_quiet());
	fs::rename(w.root / "a" / "one.flac", w.root / "a" / "two.flac");
	ASSERT_TRUE(w.reported(2));
	ASSERT_TRUE(w.stays_quiet());
	fs::rename(w.root / "a", w.root / "b");
	ASSERT_TRUE(w.reported(3));
	ASSERT_TRUE(w.stays_quiet());
	// The renamed folder is still watched, under its new name.
	w.put("b/three.flac");
	ASSERT_TRUE(w.reported(4));
	ASSERT_TRUE(w.stays_quiet());
	fs::remove(w.root / "b" / "two.flac");
	EXPECT_TRUE(w.reported(5));
}

TEST(FolderWatch, AFolderMovedOutIsNoLongerWatched) {
	NEEDS_A_WATCH();
	Watched w("watch-out");
	const fs::path elsewhere = test_files::temp_dir() / "watch-out-elsewhere";
	fs::remove_all(elsewhere);
	w.put("album/one.flac");
	ASSERT_TRUE(w.reported(1));
	ASSERT_TRUE(w.stays_quiet());
	fs::rename(w.root / "album", elsewhere);
	ASSERT_TRUE(w.reported(2));
	ASSERT_TRUE(w.stays_quiet());
	EXPECT_EQ(w.watch->state().folders, 1u);
	std::ofstream(elsewhere / "two.flac") << "x";
	EXPECT_TRUE(w.stays_quiet());
	fs::remove_all(elsewhere);
}

TEST(FolderWatch, AFolderThatIsNotThereIsFoundWhenItComes) {
	NEEDS_A_WATCH();
	Watched w("watch-later", false);
	EXPECT_EQ(w.watch->state().unreachable, 1u);
	EXPECT_EQ(w.watch->state().folders, 0u);
	EXPECT_TRUE(w.stays_quiet());
	fs::create_directories(w.root / "Album");
	ASSERT_TRUE(w.reported(1));
	EXPECT_EQ(w.watch->state().unreachable, 0u);
	ASSERT_TRUE(w.stays_quiet());
	w.put("Album/01.flac");
	EXPECT_TRUE(w.reported(2));
}

TEST(FolderWatch, AFolderThatGoesAwayIsLookedForAgain) {
	NEEDS_A_WATCH();
	Watched w("watch-gone");
	w.put("Album/01.flac");
	ASSERT_TRUE(w.reported(1));
	ASSERT_TRUE(w.stays_quiet());
	fs::remove_all(w.root);
	ASSERT_TRUE(w.reported(2));
	ASSERT_TRUE(w.stays_quiet());
	EXPECT_EQ(w.watch->state().unreachable, 1u);
	fs::create_directories(w.root);
	EXPECT_TRUE(w.reported(3));
	ASSERT_TRUE(w.stays_quiet());
	EXPECT_EQ(w.watch->state().folders, 1u);
}

TEST(FolderWatch, OtherFoldersCanBeGivenWhileItRuns) {
	NEEDS_A_WATCH();
	Watched w("watch-roots");
	const fs::path second = test_files::temp_dir() / "watch-roots-second";
	fs::remove_all(second);
	fs::create_directories(second / "inside");
	w.watch->set_roots({second.generic_string()});
	w.watch->wait_until_watching();
	EXPECT_EQ(w.watch->state().folders, 2u);
	w.put("old.flac");                                  // the folder of before: not watched any more
	EXPECT_TRUE(w.stays_quiet());
	std::ofstream(second / "inside" / "new.flac") << "x";
	EXPECT_TRUE(w.reported(1));
	w.watch->set_roots({});
	w.watch->wait_until_watching();
	EXPECT_EQ(w.watch->state().folders, 0u);
	fs::remove_all(second);
}

// NTFS keeps any sixteen-bit units as a name, also half of the pair that is one emoji (a title cut
// short in its middle). Such a name has no text: it is shown as near as it gets, and nothing that
// lists a folder may throw over it (on the watch's thread that ended Arietta, at every start).
TEST(FolderWatch, ANameWithoutATextIsShownAsNearAsItGets) {
	std::string text;
	EXPECT_TRUE(listed_name(fs::path("folder") / "01 whole.flac", text));
	EXPECT_EQ(text, "folder/01 whole.flac");
#ifdef _WIN32
	const wchar_t half[] = {L'0', L'1', L' ', 0xD83D, L'.', L'f', L'l', L'a', L'c', 0};
	const wchar_t other_half[] = {0xDE00, L'x', 0}, turned[] = {0xDE00, 0xD83D, 0}, whole[] = {0xD83D, 0xDE00, L'!', 0};
	EXPECT_FALSE(listed_name(fs::path(half), text));
	EXPECT_EQ(text, "01 \xEF\xBF\xBD.flac");
	EXPECT_FALSE(listed_name(fs::path(L"C:\\Music") / fs::path(half), text));
	EXPECT_EQ(text, "C:/Music/01 \xEF\xBF\xBD.flac");
	EXPECT_FALSE(listed_name(fs::path(other_half), text));
	EXPECT_EQ(text, "\xEF\xBF\xBDx");
	EXPECT_FALSE(listed_name(fs::path(turned), text));
	EXPECT_TRUE(listed_name(fs::path(whole), text));
	EXPECT_EQ(text, "\xF0\x9F\x98\x80!");
#endif
}

// A folder and a file under such names (made up: no disk of the tests keeps one) are passed by, and
// what lies beside them is watched.
TEST(FolderWatch, NamesWithoutATextAreNotGoneInto) {
	NEEDS_A_WATCH();
	test_system::set_variable("ARIETTA_TEST_NAMELESS", "half ");
	{
		Watched w("watch-nameless");
		fs::create_directories(w.root / "half a folder" / "below");
		fs::create_directories(w.root / "a folder");
		w.put("half a file.flac");
		w.watch->set_roots({w.root.generic_string()});
		w.watch->wait_until_watching();
		std::vector<std::string> seen;
		std::vector<std::pair<std::string, bool>> nameless;
		walk_folders(w.root, {}, [&](const WalkedFolder& folder) {
			seen.push_back(folder.inside);
			nameless.insert(nameless.end(), folder.nameless.begin(), folder.nameless.end());
			return true;
		});
		std::sort(nameless.begin(), nameless.end());
		EXPECT_EQ(seen, (std::vector<std::string>{"", "a folder"}));
		EXPECT_EQ(nameless, (std::vector<std::pair<std::string, bool>>{{"half a file.flac", false}, {"half a folder", true}}));
		w.reported();                          // what was put there above
		w.put("a folder/new.flac");
		EXPECT_TRUE(w.reported());
	}
	test_system::unset_variable("ARIETTA_TEST_NAMELESS");
}

TEST(FolderWatch, CanBeTakenDownWhileChangesArePending) {
	NEEDS_A_WATCH();
	for (int round = 0; round < 20; ++round) {
		Watched w("watch-down");
		for (int i = 0; i < 5; ++i) w.put("f" + std::to_string(i) + ".flac");
	}
}

#ifdef _WIN32
// A library folder whose file system reports no changes (some mounts of cloud drives and network
// folders refuse the request at once) is said to be one the system will not watch, the others are
// watched, and the watch ends when it is let go of. Until 2026-12-11 such a refusal was waited
// for: the watch's thread hung, nothing was watched, and letting go of it hung the app as it quit
// (the library's second pass of the audit of 2026-12-11).
TEST(FolderWatch, AFolderWhoseFileSystemReportsNoChangesIsSaid) {
	const fs::path quiet = test_files::temp_dir() / "watch-refused";
	fs::remove_all(quiet);
	fs::create_directories(quiet);
	test_system::set_variable("ARIETTA_TEST_WATCH_REFUSED", quiet.generic_string().c_str());
	{
		Watched w("watch-beside-refused");
		w.watch->set_roots({quiet.generic_string(), w.root.generic_string()});
		w.watch->wait_until_watching();
		EXPECT_EQ(w.watch->state().refused, 1u);
		EXPECT_EQ(w.watch->state().unreachable, 0u);
		w.put("new.flac");
		EXPECT_TRUE(w.reported());
	}
	test_system::unset_variable("ARIETTA_TEST_WATCH_REFUSED");
	fs::remove_all(quiet);
}
#else
// Where the system gives no way to watch (a user's inotify instances used up by other programs,
// no descriptors left), the watch says so, and the app tells the listener that "Scan again" finds
// what changes. Until 2026-12-11 it said nothing (the library's second pass of the audit).
TEST(FolderWatch, NoWayToWatchIsSaid) {
	rlimit before{};
	ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
	size_t open = 0;
	for (const auto& entry : fs::directory_iterator("/proc/self/fd")) {
		(void)entry;
		++open;
	}
	rlimit lowered = before;
	lowered.rlim_cur = open;   // every descriptor there now is in use (the listing's own is closed)
	ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &lowered), 0);
	FolderWatch watch([] {});
	const FolderWatch::State state = watch.state();
	setrlimit(RLIMIT_NOFILE, &before);
	EXPECT_TRUE(state.failed);
}
#endif

// A library folder on a network share is told by the mount it lies on, from the system's own list
// of mounts (here a list of the test's own, in the form /proc/self/mountinfo has).
TEST(NetworkShare, TheMountAFolderLiesOn) {
	const std::string mounts =
	    "22 1 0:21 / / rw,relatime shared:1 - btrfs /dev/nvme0n1p2 rw,ssd\n"
	    "35 22 0:31 / /home rw,relatime shared:2 - btrfs /dev/nvme0n1p2 rw,subvol=/@home\n"
	    "80 35 0:45 / /home/someone/nas rw,relatime shared:40 - nfs4 nas:/music rw,vers=4.2\n"
	    "81 22 0:46 / /mnt/My\\040Share rw,relatime shared:41 - cifs //nas/share rw,vers=3.1.1\n"
	    "82 22 0:47 / /mnt/box rw,nosuid,nodev - fuse.sshfs someone@box:/srv rw,user_id=1000\n"
	    "83 22 0:48 / /run/user/1000/gvfs rw,nosuid,nodev - fuse.gvfsd-fuse gvfsd-fuse rw\n"
	    "84 22 0:49 / /mnt/usb rw,relatime - ext4 /dev/sdb1 rw\n"
	    "85 22 0:50 / /mnt/usb rw,relatime - nfs nas:/other rw\n"          // mounted over the one before
	    "86 22 0:51 / /mnt/nasty rw,relatime - nfs nas:/other rw\n";
	std::string point, type;
	const auto on = [&](const std::string& path) {
		point.clear();
		type.clear();
		return mount_of(path, mounts, point, type) ? type : std::string("(none)");
	};
	EXPECT_EQ(on("/home/someone/Music"), "btrfs");
	EXPECT_EQ(point, "/home");
	EXPECT_EQ(on("/home/someone/nas/Albums/A"), "nfs4");
	EXPECT_EQ(point, "/home/someone/nas");
	EXPECT_EQ(on("/home/someone/nas"), "nfs4");
	EXPECT_EQ(on("/home/someone/nasty"), "btrfs");                 // a name that begins like a mount point is not inside it
	EXPECT_EQ(on("/mnt/My Share/Music"), "cifs");                  // a space, written \040 in the list
	EXPECT_EQ(point, "/mnt/My Share");
	EXPECT_EQ(on("/mnt/box/music"), "fuse.sshfs");
	EXPECT_EQ(on("/run/user/1000/gvfs/smb-share:server=nas,share=music"), "fuse.gvfsd-fuse");
	EXPECT_EQ(on("/mnt/usb/Music"), "nfs");                        // the later mount hides the earlier
	EXPECT_EQ(on("relative/path"), "(none)");
	EXPECT_EQ(on("/x"), "btrfs");
	EXPECT_EQ(mount_of("/x", "garbage\n\n1 2 3\n- - - - - - -\n", point, type), false);

	for (const char* network : {"nfs", "nfs4", "cifs", "smb3", "fuse.sshfs", "fuse.rclone", "fuse.gvfsd-fuse", "ceph", "9p"})
		EXPECT_TRUE(network_file_system(network)) << network;
	for (const char* local : {"btrfs", "ext4", "xfs", "tmpfs", "vfat", "exfat", "ntfs3", "fuseblk", "fuse.portal", "overlay", "zfs", ""})
		EXPECT_FALSE(network_file_system(local)) << local;
}

TEST(NetworkShare, FoldersOfThisComputer) {
	const fs::path dir = test_files::temp_dir() / "network-share";
	fs::create_directories(dir);
#ifdef __linux__
	// A test folder is on a disk of this computer, unless the tests themselves run from a share.
	std::ifstream file("/proc/self/mountinfo");
	std::stringstream text;
	text << file.rdbuf();
	std::string point, type;
	ASSERT_TRUE(mount_of(fs::weakly_canonical(dir).generic_string(), text.str(), point, type));
	EXPECT_EQ(on_network_share(dir.generic_string()), network_file_system(type)) << type;
	EXPECT_FALSE(on_network_share("/proc/self"));
#endif
	// And what the tests say is a share, is one.
	EXPECT_FALSE(on_network_share("/srv/pretend-share/Music"));
	test_system::set_variable("ARIETTA_TEST_NETWORK_SHARES", "/elsewhere|/srv/pretend-share");
	EXPECT_TRUE(on_network_share("/srv/pretend-share/Music"));
	EXPECT_TRUE(on_network_share("/srv/pretend-share"));
	EXPECT_FALSE(on_network_share("/srv/pretend-shared"));
	test_system::unset_variable("ARIETTA_TEST_NETWORK_SHARES");
	fs::remove_all(dir);
}
