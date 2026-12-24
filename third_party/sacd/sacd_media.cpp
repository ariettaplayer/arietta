// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sacd_media.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <cerrno>
#include <cstdio>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

// The file calls of the system (Arietta: on Windows the same calls under their names there, in
// binary mode and with 64-bit places; the file name is UTF-8, which the program's manifest makes
// the code page).
namespace {
#ifdef _WIN32
int os_open(const char* path) { return ::_open(path, _O_RDONLY | _O_BINARY | _O_NOINHERIT); }
int os_close(int fd) { return ::_close(fd); }
int64_t os_seek(int fd, int64_t to, int whence) { return ::_lseeki64(fd, to, whence); }
long os_read(int fd, void* to, size_t n) { return ::_read(fd, to, (unsigned)(n > (1u << 30) ? (1u << 30) : n)); }
bool os_regular_size(int fd, int64_t& size) {
	struct _stat64 st;
	if (::_fstat64(fd, &st) < 0 || (st.st_mode & _S_IFMT) != _S_IFREG) return false;
	size = st.st_size;
	return true;
}
#else
int os_open(const char* path) { return ::open(path, O_RDONLY | O_CLOEXEC); }
int os_close(int fd) { return ::close(fd); }
int64_t os_seek(int fd, int64_t to, int whence) { return (int64_t)::lseek(fd, (off_t)to, whence); }
long os_read(int fd, void* to, size_t n) { return (long)::read(fd, to, n); }
bool os_regular_size(int fd, int64_t& size) {
	struct stat st;
	if (::fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) return false;
	size = (int64_t)st.st_size;
	return true;
}
#endif
}  // namespace

sacd_media_file_t::~sacd_media_file_t() { close(); }

bool sacd_media_file_t::open(const char* path) {
	close();
	base = 0;
	fd = os_open(path);
	if (fd < 0) return false;
	int64_t size = 0;
	if (!os_regular_size(fd, size)) { close(); return false; }
	return true;
}

bool sacd_media_file_t::close() {
	if (fd < 0) return false;
	os_close(fd);
	fd = -1;
	return true;
}

bool sacd_media_file_t::seek(int64_t position) {
	unread = false;
	return os_seek(fd, position + base, SEEK_SET) >= 0;
}

int64_t sacd_media_file_t::get_position() { return os_seek(fd, 0, SEEK_CUR) - base; }

int64_t sacd_media_file_t::get_size() {
	int64_t size = 0;
	if (!os_regular_size(fd, size)) return 0;
	return size - base;
}

size_t sacd_media_file_t::read(void* data, size_t size) {
	// Loop over short reads; return what we got (0 at EOF or on error).
	size_t done = 0;
	auto* p = static_cast<unsigned char*>(data);
	unread = false;
	while (done < size) {
		long n = os_read(fd, p + done, size - done);
		if (n < 0 && errno == EINTR) continue;
		unread = n < 0;
		if (unread) unread_times++;
		if (n <= 0) break;
		done += (size_t)n;
	}
	return done;
}

int64_t sacd_media_file_t::skip(int64_t bytes) { return os_seek(fd, bytes, SEEK_CUR) - base; }
