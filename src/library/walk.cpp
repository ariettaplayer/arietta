// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/walk.h"

#include <algorithm>
#include <cstdlib>

#include "engine/path_text.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace arietta {

namespace {
// For the tests: a name that counts as one without a text (no disk of theirs keeps one).
bool made_nameless(const std::string& name) {
	const char* given = std::getenv("ARIETTA_TEST_NAMELESS");
	return given && name.starts_with(given);
}

#ifdef _WIN32
// The C++ library knows no links on Windows. A link is told by the tag of its reparse point (a symbolic link, or a
// junction, which a volume mounted in a folder is too); a folder kept in a cloud has such a point as well and is none.
bool is_link(const fs::directory_entry& entry) {
	WIN32_FIND_DATAW found;
	const HANDLE h = FindFirstFileW(entry.path().c_str(), &found);
	if (h == INVALID_HANDLE_VALUE) return false;
	FindClose(h);
	return (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
}
#else
bool is_link(const fs::directory_entry& entry) {
	std::error_code e;
	return entry.is_symlink(e);
}
#endif
}  // namespace

bool is_a_link(const fs::path& path) {
	std::error_code e;
#ifdef _WIN32
	return is_link(fs::directory_entry(path, e));
#else
	return fs::is_symlink(path, e);
#endif
}

#ifdef _WIN32
bool real_place(const fs::path& path, std::string& real) {
	const HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	std::wstring name(1024, L'\0');
	DWORD kind = VOLUME_NAME_DOS, n = GetFinalPathNameByHandleW(h, name.data(), (DWORD)name.size(), kind);
	if (n == 0) n = GetFinalPathNameByHandleW(h, name.data(), (DWORD)name.size(), kind = VOLUME_NAME_GUID);      // a volume without a letter
	if (n > name.size()) {
		name.resize(n);
		n = GetFinalPathNameByHandleW(h, name.data(), (DWORD)name.size(), kind);
	}
	CloseHandle(h);
	if (n == 0 || n > name.size()) return false;
	name.resize(n);
	return listed_name(fs::path(name), real);
}
#else
bool real_place(const fs::path& path, std::string& real) {
	std::error_code e;
	const fs::path place = fs::canonical(path, e);
	return !e && listed_name(place, real);
}
#endif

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
	std::string real_root;
	const bool root_known = real_place(root, real_root);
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
				if (e || (is_link(entry) && !fs::exists(entry.path(), l))) not_listed(inside);
				continue;
			}
			if (level.depth >= 64 || other_roots.count(entry.path().generic_string())) continue;
			std::string real;
			if (is_link(entry)) {
				const bool known = real_place(entry.path(), real);
				if (!known) not_listed(inside);
				if (!known || !root_known || within(real, real_root) || within(real_root, real)) continue;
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
