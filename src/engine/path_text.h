// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A path as Arietta keeps and compares it: with forward slashes on every system. Windows takes
// them as well as its own backslashes, Qt gives them there, and a library kept that way means
// the same everywhere. Every path that becomes text inside Arietta is a filesystem path's
// generic_string(); a path that comes in as text (the command line, a file manager) is brought
// to the same form here. On POSIX systems a backslash is a letter of a name and stays.
#include <algorithm>
#include <filesystem>
#include <string>

namespace arietta {

inline std::string kept_path(std::string path) {
#ifdef _WIN32
	std::replace(path.begin(), path.end(), '\\', '/');
#endif
	return path;
}

// The text of a path that a folder's listing gave. False where it has none: NTFS keeps any
// sixteen-bit units as a name, half of a pair that is one letter only together too (a title cut
// short in the middle of an emoji), and generic_string() throws for such a one. A name without a
// text cannot be kept, compared or opened by it; `text` is then as near as it gets, to be shown.
inline bool listed_name(const std::filesystem::path& path, std::string& text) {
#ifdef _WIN32
	std::wstring units = path.native();
	bool whole = true;
	for (size_t i = 0; i < units.size(); ++i) {
		const auto high = [](wchar_t u) { return u >= 0xD800 && u <= 0xDBFF; };
		const auto low = [](wchar_t u) { return u >= 0xDC00 && u <= 0xDFFF; };
		if (high(units[i]) && i + 1 < units.size() && low(units[i + 1])) {
			++i;
		} else if (high(units[i]) || low(units[i])) {
			units[i] = 0xFFFD;
			whole = false;
		}
	}
	text = std::filesystem::path(std::move(units)).generic_string();
	return whole;
#else
	text = path.generic_string();
	return true;
#endif
}

// The computer a path names when it is another one's ("//server/share/...", as kept_path writes
// Windows' "\\server\share\..."; also "//?/UNC/server/share/..."), its name in small letters;
// empty for a path of this computer ("//./" and "//?/C:/..." are Windows' names for this one's).
// On POSIX systems a path rarely begins so: a name in a file is made normal first, which folds
// the two slashes into one.
inline std::string share_host(const std::string& path) {
	if (path.size() < 3 || path[0] != '/' || path[1] != '/' || path[2] == '/') return {};
	size_t from = 2;
	if (path.compare(2, 2, "./") == 0) return {};
	if (path.compare(2, 2, "?/") == 0) {
		if (path.size() < 8 || (path.compare(4, 4, "UNC/") != 0 && path.compare(4, 4, "unc/") != 0)) return {};
		from = 8;
	}
	const size_t end = path.find('/', from);
	std::string host = path.substr(from, end == std::string::npos ? std::string::npos : end - from);
	for (char& c : host)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return host;
}

// Whether a name written in a file (a cue sheet, a playlist) points at another computer than the
// file itself lies on. Looking such a name up on Windows connects to that computer and offers it
// the listener's sign-in, so a name of the kind is never looked up for what a file says; a file
// on a share naming files of the same computer is as good as any.
inline bool names_another_computer(const std::string& named, const std::string& file) {
	const std::string host = share_host(named);
	return !host.empty() && host != share_host(file);
}

}  // namespace arietta
