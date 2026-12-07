// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/walk.h"

#include <algorithm>

namespace fs = std::filesystem;

namespace arietta {

void walk_folders(const fs::path& root, const std::set<std::string>& other_roots, const std::function<bool(const WalkedFolder&)>& visit) {
	struct Level {
		fs::path dir;
		std::string inside;
		std::string real;              // where it really is, for folders reached through a link; else empty
		int depth;
	};
	std::error_code root_error;
	const std::string real_root = fs::canonical(root, root_error).generic_string();
	const auto within = [](const std::string& path, const std::string& folder) {
		return path == folder || (path.size() > folder.size() && path.compare(0, folder.size(), folder) == 0 && path[folder.size()] == '/');
	};
	std::set<std::string> entered;     // places outside the folder that have been gone into
	std::vector<Level> todo = {{root, "", "", 0}};
	while (!todo.empty()) {
		const Level level = std::move(todo.back());
		todo.pop_back();
		WalkedFolder folder;
		folder.dir = level.dir;
		folder.inside = level.inside;
		std::error_code ec;
		fs::directory_iterator it(level.dir, fs::directory_options::skip_permission_denied, ec);
		if (!ec)
			for (const fs::directory_iterator end; it != end; it.increment(ec)) {
				if (ec) break;
				const std::string name = it->path().filename().generic_string();
				if (!name.empty() && name[0] != '.') folder.entries.push_back(*it);
			}
		std::sort(folder.entries.begin(), folder.entries.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) { return a.path().filename() < b.path().filename(); });
		if (!visit(folder)) return;
		std::vector<Level> below;
		for (const fs::directory_entry& entry : folder.entries) {
			std::error_code e;
			if (!entry.is_directory(e)) continue;
			if (level.depth >= 64 || other_roots.count(entry.path().generic_string())) continue;
			const std::string name = entry.path().filename().generic_string();
			std::string real;
			if (entry.is_symlink(e)) {
				real = fs::canonical(entry.path(), e).generic_string();
				if (e || root_error || within(real, real_root) || within(real_root, real)) continue;
			} else if (!level.real.empty()) {
				real = level.real + "/" + name;
			}
			if (!real.empty() && !entered.insert(real).second) continue;
			below.push_back({entry.path(), level.inside.empty() ? name : level.inside + "/" + name, real, level.depth + 1});
		}
		for (auto level_below = below.rbegin(); level_below != below.rend(); ++level_below) todo.push_back(std::move(*level_below));
	}
}

}  // namespace arietta
