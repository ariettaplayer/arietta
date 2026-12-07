// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What file_swap.h does the same on every system; the rest is in file_swap_posix.cpp and
// file_swap_windows.cpp.
#include "library/file_swap.h"

#include <cstdio>
#include <filesystem>

namespace arietta {

namespace {

// FNV-1a: only to make one name out of another, the same every time.
uint64_t hash_of(const std::string& s) {
	uint64_t h = 1469598103934665603ull;
	for (const unsigned char c : s) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}

}  // namespace

std::string working_copy_name(const std::string& path) {
	const std::filesystem::path p(path);
	char number[24];
	std::snprintf(number, sizeof number, "%016llx", (unsigned long long)hash_of(p.filename().generic_string()));
	return (p.parent_path() / (".arietta-" + std::string(number) + ".writing" + p.extension().generic_string())).generic_string();
}

}  // namespace arietta
