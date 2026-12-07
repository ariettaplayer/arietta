// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// file_swap.h on POSIX systems.
#include "library/file_swap.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif

namespace arietta {

namespace fs = std::filesystem;

namespace {

void say(std::string* problem, const std::string& what) {
	if (problem) *problem = what;
}

#ifdef __linux__
// What the file system keeps beside the file. A kind it does not let an ordinary program
// write (the system's own) is left out: the new file gets the system's own anew.
void copy_attributes(const std::string& from, const std::string& to) {
	const ssize_t length = ::listxattr(from.c_str(), nullptr, 0);
	if (length <= 0) return;
	std::vector<char> names((size_t)length);
	const ssize_t got = ::listxattr(from.c_str(), names.data(), names.size());
	if (got <= 0) return;
	for (size_t at = 0; at < (size_t)got;) {
		const char* name = names.data() + at;
		at += std::strlen(name) + 1;
		const ssize_t size = ::getxattr(from.c_str(), name, nullptr, 0);
		if (size < 0) continue;
		std::vector<char> value((size_t)size);
		const ssize_t read = size > 0 ? ::getxattr(from.c_str(), name, value.data(), value.size()) : 0;
		if (read < 0) continue;
		::setxattr(to.c_str(), name, value.data(), (size_t)read, 0);
	}
}
#else
void copy_attributes(const std::string&, const std::string&) {}
#endif

}  // namespace

bool copy_with_everything(const std::string& from, const std::string& to, std::string* problem) {
	struct stat was {};
	if (::stat(from.c_str(), &was) != 0) {
		say(problem, std::string("it cannot be looked at: ") + std::strerror(errno));
		return false;
	}
	std::error_code ec;
	fs::remove(to, ec);
	// The contents and the rights (on a file system that can, without the contents being
	// written a second time until one of the two changes).
	fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
	if (ec) {
		say(problem, "a copy could not be made beside it: " + ec.message());
		fs::remove(to, ec);
		return false;
	}
	struct stat is {};
	if (::stat(to.c_str(), &is) != 0 || is.st_size != was.st_size) {
		say(problem, "the copy made beside it is not as long as the file");
		fs::remove(to, ec);
		return false;
	}
	// Whose it is. A file of somebody else's that only they could write to would become ours
	// and stay as closed to them as it was to us: that is not ours to do.
	if ((is.st_uid != was.st_uid || is.st_gid != was.st_gid) && ::chown(to.c_str(), was.st_uid, was.st_gid) != 0) {
		say(problem, "it belongs to another user or group, and a new file cannot be made theirs");
		fs::remove(to, ec);
		return false;
	}
	// The rights again: giving a file away may take some of them back.
	::chmod(to.c_str(), was.st_mode & 07777);
	copy_attributes(from, to);
	return true;
}

bool flush_to_disk(const std::string& path) {
	const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	const bool ok = ::fsync(fd) == 0;
	::close(fd);
	return ok;
}

bool take_place(const std::string& copy, const std::string& path, std::string* problem) {
	if (::rename(copy.c_str(), path.c_str()) != 0) {
		say(problem, std::string("the new file could not take the old one's place: ") + std::strerror(errno));
		return false;
	}
	// The folder's own record of the change. If this fails the change is still made; it is
	// only not certain to outlast a power cut in the next seconds.
	flush_to_disk(fs::path(path).parent_path().generic_string());
	return true;
}

bool mark_of(const std::string& path, FileMark& mark) {
	struct stat s {};
	if (::stat(path.c_str(), &s) != 0 || !S_ISREG(s.st_mode)) return false;
	mark.id = (uint64_t)s.st_ino;
	mark.size = (uint64_t)s.st_size;
	mark.written = (int64_t)s.st_mtim.tv_sec * 1000000000ll + s.st_mtim.tv_nsec;
	mark.names = (uint64_t)s.st_nlink;
	return true;
}

bool may_be_written(const std::string& path) { return ::access(path.c_str(), W_OK) == 0; }

bool folder_takes_files(const std::string& folder) { return ::access(folder.empty() ? "." : folder.c_str(), W_OK | X_OK) == 0; }

}  // namespace arietta
