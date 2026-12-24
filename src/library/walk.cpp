// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/walk.h"

#include <algorithm>
#include <cstdlib>

#include "engine/path_text.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {
// For the tests: a name that counts as one without a text (no disk of theirs keeps one).
bool made_nameless(const std::string& name) {
	const char* given = std::getenv("ARIETTA_TEST_NAMELESS");
	return given && name.starts_with(given);
}
}  // namespace

void walk_folders(const fs::path& root, const std::set<std::string>& other_roots, const std::function<bool(const WalkedFolder&)>& visit,
                  std::vector<std::string>* unlisted) {
	const auto not_listed = [&](const std::string& inside) {
		if (unlisted) unlisted->push_back(inside);
	};
	struct Level {
		fs::path dir;
		std::string inside;
		std::string real;              // where it really is, for folders reached through a link; else empty
		int depth;
	};
	std::error_code root_error;
	std::string real_root;
	listed_name(fs::canonical(root, root_error), real_root);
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
		// (Without skip_permission_denied, which would make a folder without permission look empty.)
		std::error_code ec;
		fs::directory_iterator it(level.dir, ec);
		if (!ec)
			for (const fs::directory_iterator end; it != end; it.increment(ec)) {
				if (ec) break;
				std::string name;
				const bool has_text = listed_name(it->path().filename(), name) && !made_nameless(name);
				if (name.empty() || name[0] == '.') continue;
				std::error_code e;
				if (has_text) folder.entries.push_back(*it);
				else folder.nameless.emplace_back(name, it->is_directory(e));
			}
		if (ec) not_listed(level.inside);
		std::sort(folder.entries.begin(), folder.entries.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) { return a.path().filename() < b.path().filename(); });
		if (!visit(folder)) return;
		std::vector<Level> below;
		for (const fs::directory_entry& entry : folder.entries) {
			const std::string name = entry.path().filename().generic_string();
			const std::string inside = level.inside.empty() ? name : level.inside + "/" + name;
			std::error_code e;
			if (!entry.is_directory(e)) {
				// A link that leads nowhere now (a disk linked in and not mounted) or cannot be followed.
				std::error_code l;
				if (e || (entry.is_symlink(l) && !fs::exists(entry.path(), l))) not_listed(inside);
				continue;
			}
			if (level.depth >= 64 || other_roots.count(entry.path().generic_string())) continue;
			std::string real;
			if (entry.is_symlink(e)) {
				if (!listed_name(fs::canonical(entry.path(), e), real)) e = std::make_error_code(std::errc::invalid_argument);
				if (e) not_listed(inside);
				if (e || root_error || within(real, real_root) || within(real_root, real)) continue;
			} else if (!level.real.empty()) {
				real = level.real + "/" + name;
			}
			if (!real.empty() && !entered.insert(real).second) continue;
			below.push_back({entry.path(), inside, real, level.depth + 1});
		}
		for (auto level_below = below.rbegin(); level_below != below.rend(); ++level_below) todo.push_back(std::move(*level_below));
	}
}

}  // namespace arietta
