// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Moving in a file beyond 2 GiB. std::fseek takes a long, which is 32 bits on 64-bit Windows:
// every reader that seeks goes through these.
#pragma once

#include <cstdint>
#include <cstdio>

namespace arietta {

// To `at` bytes from the file's beginning.
inline bool seek_to(std::FILE* f, uint64_t at) {
	if (at > (uint64_t)INT64_MAX) return false;
#ifdef _WIN32
	return _fseeki64(f, (long long)at, SEEK_SET) == 0;
#else
	return fseeko(f, (off_t)at, SEEK_SET) == 0;
#endif
}

// On by `by` bytes from where it is.
inline bool seek_on(std::FILE* f, uint64_t by) {
	if (by > (uint64_t)INT64_MAX) return false;
#ifdef _WIN32
	return _fseeki64(f, (long long)by, SEEK_CUR) == 0;
#else
	return fseeko(f, (off_t)by, SEEK_CUR) == 0;
#endif
}

inline bool seek_to_end(std::FILE* f) {
#ifdef _WIN32
	return _fseeki64(f, 0, SEEK_END) == 0;
#else
	return fseeko(f, 0, SEEK_END) == 0;
#endif
}

// Where it is; below 0: nobody can say.
inline int64_t told(std::FILE* f) {
#ifdef _WIN32
	return (int64_t)_ftelli64(f);
#else
	return (int64_t)ftello(f);
#endif
}

}  // namespace arietta
