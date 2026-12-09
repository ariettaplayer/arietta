// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// helper_process.h: what is the same on every system.
#include "engine/helper_process.h"

#include <cstdlib>
#include <filesystem>

namespace arietta {

std::string default_helper_path() {
	if (const char* named = std::getenv("ARIETTA_PROBE"); named && *named) return named;
#ifdef _WIN32
	const char* const name = "arietta-probe.exe";
#else
	const char* const name = "arietta-probe";
#endif
	std::error_code ec;
	const std::string self = own_program_path();
	if (!self.empty()) {
		const std::filesystem::path beside = std::filesystem::path(self).parent_path() / name;
		if (std::filesystem::exists(beside, ec)) return beside.generic_string();
	}
	return name;
}

}  // namespace arietta
