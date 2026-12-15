// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/confine.h"

#include <algorithm>

namespace arietta {

std::vector<std::string> outermost_folders(std::vector<std::string> folders) {
	for (std::string& f : folders)
		while (f.size() > 1 && f.back() == '/') f.pop_back();
	std::sort(folders.begin(), folders.end());
	std::vector<std::string> kept;
	for (const std::string& f : folders) {
		if (f.empty()) continue;
		const bool beneath = !kept.empty() && (f == kept.back() || (f.rfind(kept.back(), 0) == 0 && (kept.back() == "/" || f[kept.back().size()] == '/')));
		if (!beneath) kept.push_back(f);
	}
	return kept;
}

}  // namespace arietta
