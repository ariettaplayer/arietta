// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the fuzzing targets share (fuzz/README.md says how they are run).
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include <unistd.h>

namespace fuzz {

inline std::string_view text(const uint8_t* data, size_t size) { return {reinterpret_cast<const char*>(data), size}; }

// The input as a file, for readers that take a path: one per process (libFuzzer's jobs are
// processes), in memory where the system has a place for that.
inline std::string as_file(const char* ending, const uint8_t* data, size_t size, int which = 0) {
	static const std::string dir = access("/dev/shm", W_OK) == 0 ? "/dev/shm" : "/tmp";
	const std::string path = dir + "/arietta-fuzz-" + std::to_string(getpid()) + "-" + std::to_string(which) + ending;
	if (FILE* f = std::fopen(path.c_str(), "wb")) {
		if (size) std::fwrite(data, 1, size, f);
		std::fclose(f);
	}
	return path;
}

}  // namespace fuzz
