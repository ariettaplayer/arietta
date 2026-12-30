// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// file_swap.h on POSIX systems.
#include "engine/file_swap.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <sys/xattr.h>
#endif

namespace arietta {

namespace fs = std::filesystem;

namespace {

void say(std::string* problem, const std::string& what) {
	if (problem) *problem = what;
}

#ifdef __linux__
// What the file system keeps beside the file; the number of the error where any of what people and their programs
// put there ("user.": a file manager's rating, tags, a comment) would not come along. A kind it does not let an
// ordinary program write (the system's own) is left out: the new file gets the system's own anew.
int copy_attributes(int from, int to) {
	const auto none = [](int error) { return error == ENOTSUP || error == EOPNOTSUPP || error == ENOSYS; };      // (it keeps nothing beside files)
	const ssize_t length = ::flistxattr(from, nullptr, 0);
	if (length < 0) return none(errno) ? 0 : errno;
	std::vector<char> names((size_t)length);
	const ssize_t got = length > 0 ? ::flistxattr(from, names.data(), names.size()) : 0;
	if (got < 0) return errno;
	for (size_t at = 0; at < (size_t)got;) {
		const char* name = names.data() + at;
		at += std::strlen(name) + 1;
		const bool theirs = std::strncmp(name, "user.", 5) == 0;
		std::vector<char> value(4096);
		ssize_t n = ::fgetxattr(from, name, value.data(), value.size());
		if (n < 0 && errno == ERANGE) {
			value.resize(65536);                   // the most Linux knows
			n = ::fgetxattr(from, name, value.data(), value.size());
		}
		if ((n < 0 || (errno = file_step("attribute", name)) != 0 || ::fsetxattr(to, name, value.data(), (size_t)n, 0) != 0) && theirs) return errno != 0 ? errno : EIO;
	}
	return 0;
}
#else
int copy_attributes(int, int) { return 0; }
#endif

// All that one opened file holds into another; the number of the error where that failed.
int copy_contents(int from, int to) {
#ifdef __linux__
	// On a file system that can, the two share their contents until one of them changes.
	for (bool any = false;; any = true) {
		const ssize_t n = ::copy_file_range(from, nullptr, to, nullptr, (size_t)1 << 30, 0);
		if (n > 0) continue;
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && any) return errno;
		if (n == 0 && any) return 0;
		break;                             // (it cannot be done here, or is said to be nothing, as of files that are made as they are read)
	}
#endif
	std::vector<char> piece(1 << 20);
	for (;;) {
		const ssize_t n = ::read(from, piece.data(), piece.size());
		if (n == 0) return 0;
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) return errno;
		for (ssize_t at = 0; at < n;) {
			const ssize_t wrote = ::write(to, piece.data() + at, (size_t)(n - at));
			if (wrote < 0 && errno == EINTR) continue;
			if (wrote <= 0) return wrote < 0 ? errno : ENOSPC;
			at += wrote;
		}
	}
}

// Made where nothing has the name; a link is not followed, wherever it leads.
std::FILE* make_file(const std::string& name, mode_t rights) {
	if (const int error = file_step("make", name); error != 0) {
		errno = error;
		return nullptr;
	}
	const int fd = ::open(name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, rights);
	if (fd < 0) return nullptr;
	std::FILE* f = ::fdopen(fd, "w+b");
	if (!f) ::close(fd);
	return f;
}

}  // namespace

std::unique_ptr<WorkingFile> WorkingFile::make(const std::string& name, std::string* problem, bool secret) {
	std::FILE* f = make_file(name, secret ? 0600 : 0666);
	if (f) return std::unique_ptr<WorkingFile>(new WorkingFile(name, f));
	say(problem, std::string("the file could not be made: ") + std::strerror(errno));
	return nullptr;
}

std::unique_ptr<WorkingFile> WorkingFile::copy(const std::string& from, const std::string& name, std::string* problem) {
	const int source = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
	struct stat was {};
	if (source < 0 || ::fstat(source, &was) != 0) {
		say(problem, std::string("it cannot be looked at: ") + std::strerror(errno));
		if (source >= 0) ::close(source);
		return nullptr;
	}
	const struct Closing {
		int fd;
		~Closing() { ::close(fd); }
	} closing{source};
	std::FILE* f = make_file(name, 0600);
	if (!f) {
		say(problem, std::string("a copy could not be made beside it: ") + std::strerror(errno));
		return nullptr;
	}
	std::unique_ptr<WorkingFile> made(new WorkingFile(name, f));
	const int to = ::fileno(f);
	if (const int error = copy_contents(source, to); error != 0) {
		say(problem, std::string("a copy could not be made beside it: ") + std::strerror(error));
		return nullptr;
	}
	struct stat is {};
	if (::fstat(to, &is) != 0 || is.st_size != was.st_size) {
		say(problem, "the copy made beside it is not as long as the file");
		return nullptr;
	}
	// Whose it is. A file of somebody else's that only they could write to would become ours
	// and stay as closed to them as it was to us: that is not ours to do.
	if ((is.st_uid != was.st_uid || is.st_gid != was.st_gid) && ::fchown(to, was.st_uid, was.st_gid) != 0) {
		say(problem, "it belongs to another user or group, and a new file cannot be made theirs");
		return nullptr;
	}
	// The rights, after that: giving a file away may take some of them back.
	::fchmod(to, was.st_mode & 07777);
	if (const int error = copy_attributes(source, to); error != 0) {
		say(problem, std::string("what is kept beside the file (a file manager's rating or tags) could not be copied: ") + std::strerror(error));
		return nullptr;
	}
	return made;
}

bool WorkingFile::in_place() const {
	struct stat is {}, there {};
	return file_ && ::fstat(::fileno(file_), &is) == 0 && ::lstat(name_.c_str(), &there) == 0 && is.st_dev == there.st_dev && is.st_ino == there.st_ino;
}

namespace {

void put_mark(const struct stat& s, FileMark& mark) {
	mark.id = (uint64_t)s.st_ino;
	mark.size = (uint64_t)s.st_size;
	mark.written = (int64_t)s.st_mtim.tv_sec * 1000000000ll + s.st_mtim.tv_nsec;
	mark.changed = (int64_t)s.st_ctim.tv_sec * 1000000000ll + s.st_ctim.tv_nsec;
	mark.names = (uint64_t)s.st_nlink;
}

}  // namespace

bool WorkingFile::mark(FileMark& mark) const {
	struct stat s {};
	if (!file_ || ::fstat(::fileno(file_), &s) != 0) return false;
	put_mark(s, mark);
	return true;
}

namespace {

bool flushed(std::FILE* file, const std::string& name) {
	if (const int error = file_step("flush", name); error != 0) {
		errno = error;
		return false;
	}
	return file && std::fflush(file) == 0 && ::fsync(::fileno(file)) == 0;
}

}  // namespace

bool WorkingFile::flush() { return flushed(file_, name_); }

std::unique_ptr<LockedFile> LockedFile::open(const std::string& path, bool& busy, std::string* problem) {
	busy = false;
	for (int tries = 0; tries < 100; ++tries) {
		if (const int error = file_step("lock", path); error != 0) {
			say(problem, std::strerror(error));
			return nullptr;
		}
		const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0666);
		struct stat is {}, there {};
		if (fd < 0 || ::fstat(fd, &is) != 0 || !S_ISREG(is.st_mode)) {
			say(problem, fd < 0 ? std::strerror(errno) : "it is no file");
			if (fd >= 0) ::close(fd);
			return nullptr;
		}
		// (A file system that knows no locks has it all the same: some network folders and phones.)
		if (::flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
			busy = true;
			::close(fd);
			return nullptr;
		}
		// It may be the one that the program before took away just now.
		if (::lstat(path.c_str(), &there) == 0 && is.st_dev == there.st_dev && is.st_ino == there.st_ino)
			if (std::FILE* f = ::fdopen(fd, "r+b")) return std::unique_ptr<LockedFile>(new LockedFile(path, f));
		::close(fd);
	}
	say(problem, "it comes and goes");
	return nullptr;
}

bool LockedFile::flush() { return flushed(file_, path_); }

void LockedFile::remove() {
	if (!file_) return;
	cut_to(file_, 0);
	struct stat is {}, there {};
	if (::fstat(::fileno(file_), &is) == 0 && ::lstat(path_.c_str(), &there) == 0 && is.st_dev == there.st_dev && is.st_ino == there.st_ino) remove_file(path_);
	std::fclose(file_);
	file_ = nullptr;
}

bool cut_to(std::FILE* file, uint64_t bytes) { return std::fflush(file) == 0 && ::ftruncate(::fileno(file), (off_t)bytes) == 0; }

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

Placed take_free_place(const std::string& copy, const std::string& path, std::string* problem) {
	// In one step where the system and the file system have it ...
	const int refused = file_step("name", copy);
	if (refused != 0) errno = refused;
#if defined(__linux__) && defined(SYS_renameat2)
	const long renamed = refused != 0 ? -1 : ::syscall(SYS_renameat2, AT_FDCWD, copy.c_str(), AT_FDCWD, path.c_str(), 1u /* RENAME_NOREPLACE */);
#elif defined(__APPLE__) && defined(RENAME_EXCL)
	const long renamed = refused != 0 ? -1 : ::renamex_np(copy.c_str(), path.c_str(), RENAME_EXCL);
#else
	const long renamed = -1;
	if (refused == 0) errno = ENOSYS;
#endif
	if (renamed == 0) return Placed::Yes;
	if (errno == EEXIST) return Placed::Taken;
	if (errno == EINVAL || errno == ENOSYS || errno == ENOTSUP || errno == EOPNOTSUPP) {
		// ... else a second name for it, which no file system gives where one is taken ...
		if (file_step("link", copy) == 0) {
			if (::link(copy.c_str(), path.c_str()) == 0) {
				::unlink(copy.c_str());
				return Placed::Yes;
			}
			if (errno == EEXIST) return Placed::Taken;
		}
		// ... and where there are none, an empty file of its own that keeps the name until the copy has it. (What
		// another program writes into that one in the very moment before is the one thing not seen.)
		const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
		if (fd < 0 && errno == EEXIST) return Placed::Taken;
		if (fd >= 0) {
			struct stat is {}, there {};
			const bool looked = ::fstat(fd, &is) == 0;
			::close(fd);
			const int broken_off = file_step("claimed", path);
			if (!looked || ::lstat(path.c_str(), &there) != 0 || is.st_ino != there.st_ino || there.st_size != 0) return Placed::Taken;
			errno = broken_off;
			if (broken_off == 0 && ::rename(copy.c_str(), path.c_str()) == 0) return Placed::Yes;
			const int error = errno;
			::unlink(path.c_str());
			errno = error;
		}
	}
	say(problem, std::string("the new file could not be put in its place: ") + std::strerror(errno));
	return Placed::No;
}

bool mark_of(const std::string& path, FileMark& mark) {
	struct stat s {};
	if (::stat(path.c_str(), &s) != 0 || !S_ISREG(s.st_mode)) return false;
	put_mark(s, mark);
	return true;
}

bool may_be_written(const std::string& path) { return ::access(path.c_str(), W_OK) == 0; }

bool folder_takes_files(const std::string& folder) { return ::access(folder.empty() ? "." : folder.c_str(), W_OK | X_OK) == 0; }

}  // namespace arietta
