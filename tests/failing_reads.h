// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A disk with a bad spot, or a share that goes away: while a FailingReads lives, read(2) of the file
// it names fails with EIO from byte `from` to before byte `to`, and leaves the file's position
// where it was, as Linux does. What lies before the spot is given (a short read up to it).
//
// The program's own read() stands before the C library's for everything in the process, libavformat
// included (the linker exports it, since the shared libraries ask for it). Linux only. Include it in
// ONE source file of a program.
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

namespace failing {
inline std::atomic<bool> on{false};
inline std::string file;                     // the whole path
inline std::atomic<int64_t> from{0}, to{INT64_MAX};
inline std::atomic<unsigned> asked{0};       // how often the bad place was asked for

inline ssize_t give(int fd, void* data, size_t size) {
	static ssize_t (*const real)(int, void*, size_t) = (ssize_t (*)(int, void*, size_t))dlsym(RTLD_NEXT, "read");
	if (on.load()) {
		char link[64], name[4096];
		std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
		const ssize_t n = readlink(link, name, sizeof name);
		if (n > 0 && std::string_view(name, (size_t)n) == file) {
			const int64_t at = lseek(fd, 0, SEEK_CUR);
			if (at >= from && at < to) {
				++asked;
				errno = EIO;
				return -1;
			}
			if (at < from && at + (int64_t)size > from) size = (size_t)(from - at);
		}
	}
	return real(fd, data, size);
}
}  // namespace failing

// While a FailingLook lives, stat(2) of the path it names fails with EIO (or as told), though its folder lists it.
namespace failing {
inline std::atomic<bool> look_on{false};
inline std::string look_file;
inline int look_error = EIO;
}  // namespace failing
extern "C" int stat(const char* __restrict path, struct stat* __restrict out) noexcept {
	static int (*const real)(const char*, struct stat*) = (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "stat");
	if (failing::look_on.load() && failing::look_file == path) {
		errno = failing::look_error;
		return -1;
	}
	return real(path, out);
}

extern "C" ssize_t read(int fd, void* data, size_t size) { return failing::give(fd, data, size); }
extern "C" ssize_t __read_chk(int fd, void* data, size_t size, size_t) { return failing::give(fd, data, size); }

struct FailingReads {
	explicit FailingReads(const std::string& path, int64_t from = 0, int64_t to = INT64_MAX) {
		failing::file = path;
		failing::from = from;
		failing::to = to;
		failing::asked = 0;
		failing::on = true;
	}
	~FailingReads() { failing::on = false; }
	unsigned asked() const { return failing::asked; }
};

struct FailingLook {
	explicit FailingLook(const std::string& path, int error = EIO) {
		failing::look_file = path;
		failing::look_error = error;
		failing::look_on = true;
	}
	~FailingLook() { failing::look_on = false; }
};
