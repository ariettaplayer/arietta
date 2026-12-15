// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A helper confined (confine.h), tried in a process of the test's own: what it may no longer do,
// and what it still does (read files, run threads, write to what it holds); and the real helper
// confines itself before it reads anything.
#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "engine/confine.h"
#include "engine/helper_process.h"
#include "library/probe_pool.h"
#include "test_files.h"

using namespace arietta;

namespace {

enum Did : unsigned {
	Filtered = 1u << 0, FilesKept = 1u << 1, Socket = 1u << 2, LocalSocket = 1u << 3, Process = 1u << 4, Thread = 1u << 5,
	Read = 1u << 6, Written = 1u << 7, Made = 1u << 8, Signalled = 1u << 9, Program = 1u << 10, MadeInside = 1u << 11,
	WrittenInside = 1u << 12, FolderInside = 1u << 13, RemovedInside = 1u << 14
};

// What a child confined so could still do, one bit each.
unsigned in_a_confined_child(const std::vector<std::string>& write_in, const std::filesystem::path& dir) {
	int p[2];
	if (pipe(p) != 0) return ~0u;
	const pid_t parent = getpid();
	const std::string there = (dir / "there.txt").string(), fresh = (dir / "made.txt").string();
	const std::string inside = (dir / "inside" / "made.txt").string(), kept = (dir / "inside" / "kept.txt").string(), folder = (dir / "inside" / "sub").string();
	const pid_t child = fork();
	if (child == 0) {
		close(p[0]);
		const Confined c = confine_helper(write_in);
		unsigned did = 0;
		if (c.calls) did |= Filtered;
		if (c.files) did |= FilesKept;
		if (const int s = socket(AF_INET, SOCK_STREAM, 0); s >= 0) did |= Socket, close(s);
		if (const int s = socket(AF_UNIX, SOCK_STREAM, 0); s >= 0) did |= LocalSocket, close(s);
		if (const pid_t f = fork(); f == 0) _exit(0);
		else if (f > 0) did |= Process, waitpid(f, nullptr, 0);
		bool ran = false;
		std::thread([&] { ran = true; }).join();
		if (ran) did |= Thread;
		char c1 = 0;
		if (const int fd = open(there.c_str(), O_RDONLY); fd >= 0) {
			if (read(fd, &c1, 1) == 1) did |= Read;
			close(fd);
		}
		if (const int fd = open(there.c_str(), O_WRONLY); fd >= 0) did |= Written, close(fd);
		if (const int fd = open(fresh.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600); fd >= 0) did |= Made, close(fd);
		if (const int fd = open(inside.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600); fd >= 0) did |= MadeInside, close(fd);
		if (const int fd = open(kept.c_str(), O_WRONLY | O_TRUNC); fd >= 0) did |= WrittenInside, close(fd);
		if (mkdir(folder.c_str(), 0700) == 0) did |= FolderInside;
		if (rename(inside.c_str(), (folder + "/moved.txt").c_str()) == 0 && unlink((folder + "/moved.txt").c_str()) == 0) did |= RemovedInside;
		if (kill(parent, 0) == 0) did |= Signalled;
		if (write(p[1], &did, sizeof did) != sizeof did) _exit(2);
		// Last: a program that ran would be this process from here on, and say nothing more.
		char* const args[] = {(char*)"true", nullptr};
		execv("/bin/true", args);
		const char none = 'n';
		if (write(p[1], &none, 1) != 1) _exit(2);
		_exit(0);
	}
	close(p[1]);
	unsigned did = ~0u;
	if (read(p[0], &did, sizeof did) != sizeof did) did = ~0u;
	char none = 0;
	if (read(p[0], &none, 1) != 1 || none != 'n') did |= Program;
	close(p[0]);
	waitpid(child, nullptr, 0);
	return did;
}

std::string status_line(pid_t pid, const std::string& key) {
	std::ifstream in("/proc/" + std::to_string(pid) + "/status");
	for (std::string line; std::getline(in, line);)
		if (line.rfind(key + ":", 0) == 0) return line.substr(key.size() + 1);
	return {};
}

// The processes this one started that are named so.
std::vector<pid_t> children_named(const std::string& name) {
	std::vector<pid_t> found;
	const std::string me = std::to_string(getpid());
	for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
		const std::string pid = entry.path().filename().string();
		if (pid.find_first_not_of("0123456789") != std::string::npos) continue;
		if (status_line(std::stoi(pid), "PPid") != "\t" + me || status_line(std::stoi(pid), "Name") != "\t" + name) continue;
		found.push_back(std::stoi(pid));
	}
	return found;
}

// Whether the kernel has Landlock, asked of the kernel itself.
bool landlock_here() {
#ifdef __NR_landlock_create_ruleset
	return syscall(__NR_landlock_create_ruleset, nullptr, 0, 1u) >= 1;
#else
	return false;
#endif
}

std::string text_of(const std::filesystem::path& file) {
	std::ifstream in(file);
	std::stringstream all;
	all << in.rdbuf();
	return all.str();
}

}  // namespace

TEST(Confine, AHelperReachesNoNetworkStartsNoProgramAndWritesNothing) {
	const auto dir = test_files::temp_dir() / "confine";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir / "inside");
	std::ofstream(dir / "there.txt") << "somebody's file";
	std::ofstream(dir / "inside" / "kept.txt") << "a file of the folder it may write in";
	const unsigned none = Socket | LocalSocket | Process | Signalled | Program;
	if (std::getenv("ARIETTA_TEST_EMULATED")) GTEST_SKIP() << "QEMU's user mode takes no seccomp filter from the program it runs";
	{
		// A helper that reads (the scanner's, the measuring, game music): nothing written anywhere.
		const unsigned did = in_a_confined_child({}, dir);
		ASSERT_NE(did, ~0u);
		EXPECT_TRUE(did & Filtered) << "the calls were not filtered";
		EXPECT_EQ(did & none, 0u) << std::hex << (did & none);
		EXPECT_TRUE(did & Thread);
		EXPECT_TRUE(did & Read);
		if (!landlock_here()) GTEST_SKIP() << "this system has no Landlock: files are not kept from the helpers";
		EXPECT_TRUE(did & FilesKept);
		EXPECT_EQ(did & (Written | Made | MadeInside | WrittenInside | FolderInside), 0u) << std::hex << did;
	}
	{
		// One that writes (the tag writer, the converter): beneath its folder, and nowhere else.
		const unsigned did = in_a_confined_child({(dir / "inside").string() + "/", (dir / "inside" / "sub").string()}, dir);
		ASSERT_NE(did, ~0u);
		EXPECT_TRUE(did & Filtered);
		EXPECT_TRUE(did & FilesKept);
		EXPECT_EQ(did & none, 0u) << std::hex << (did & none);
		EXPECT_TRUE(did & Thread);
		EXPECT_TRUE(did & Read);
		EXPECT_EQ(did & (Written | Made), 0u) << std::hex << did;
		EXPECT_EQ(did & (MadeInside | WrittenInside | FolderInside | RemovedInside), MadeInside | WrittenInside | FolderInside | RemovedInside) << std::hex << did;
	}
	EXPECT_FALSE(std::filesystem::exists(dir / "made.txt"));
	EXPECT_EQ(text_of(dir / "there.txt"), "somebody's file");
}

TEST(Confine, TheFoldersAHelperMayWriteIn) {
	EXPECT_EQ(outermost_folders({"/m/b/x", "/m/a/", "/m/a/y", "/m/ab", "/m/b/x/z", "", "/m/a"}), (std::vector<std::string>{"/m/a", "/m/ab", "/m/b/x"}));
	EXPECT_EQ(outermost_folders({"/m/a", "/"}), (std::vector<std::string>{"/"}));
}

TEST(Confine, TheHelperConfinesItselfBeforeItReadsAnything) {
	if (status_line(getpid(), "Seccomp_filters").empty()) GTEST_SKIP() << "this kernel does not count filters";
	if (std::getenv("ARIETTA_TEST_EMULATED")) GTEST_SKIP() << "QEMU's user mode takes no seccomp filter from the program it runs";
	const int own = std::atoi(status_line(getpid(), "Seccomp_filters").c_str());
	for (const bool writes : {false, true}) {
		const std::vector<pid_t> before = children_named("arietta-probe");
		HelperProcess helper;
		ASSERT_TRUE(writes ? helper.start(default_probe_path(), {"--writes"}) : helper.start(default_probe_path()));
		if (writes) {
			const std::string where = std::string("\x06") + test_files::temp_dir().string() + '\0';
			const auto size = (uint32_t)where.size();
			const char head[4] = {(char)size, (char)(size >> 8), (char)(size >> 16), (char)(size >> 24)};
			ASSERT_TRUE(helper.send(head, 4) && helper.send(where.data(), where.size()));
		}
		// One question answered: it is at its work, confined.
		const char question[5] = {1, 0, 0, 0, '/'};
		ASSERT_TRUE(helper.send(question, 5));
		std::string answer;
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (answer.size() < 4 && std::chrono::steady_clock::now() < until) {
			HelperProcess::wait_any({&helper}, 100);
			char buf[256];
			if (const long n = helper.take(buf, sizeof buf); n > 0) answer.append(buf, (size_t)n);
		}
		ASSERT_GE(answer.size(), 4u);
		std::vector<pid_t> helpers = children_named("arietta-probe");
		std::erase_if(helpers, [&](pid_t p) { return std::find(before.begin(), before.end(), p) != before.end(); });
		ASSERT_EQ(helpers.size(), 1u);
		EXPECT_EQ(std::atoi(status_line(helpers[0], "Seccomp_filters").c_str()), own + 1) << writes;
		EXPECT_EQ(status_line(helpers[0], "NoNewPrivs"), "\t1") << writes;
		helper.stop(false);
	}
}
