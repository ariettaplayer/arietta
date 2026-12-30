// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/bluray.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <string_view>
#include <vector>

#include "engine/path_text.h"

namespace arietta {
namespace fs = std::filesystem;
namespace {
bool clip_id(std::string_view id) {
	return id.size() == 5 && id.find_first_not_of("0123456789") == std::string_view::npos;
}

// The main path only. Each play item must name a different clip, with a chapter
// mark at its entry. This excludes looping menus and titles cut within one clip.
std::vector<std::string> clips(std::string_view b) {
	if (b.size() < 20 || !b.starts_with("MPLS")) return {};
	const auto word = [&](size_t p) -> unsigned { return ((unsigned char)b[p] << 8) | (unsigned char)b[p + 1]; };
	const auto number = [&](size_t p) { return word(p) << 16 | word(p + 2); };
	const size_t list = number(8), marks = number(12);
	if (list > b.size() - 10 || marks > b.size() - 6) return {};
	const unsigned count = word(list + 6), entries = word(marks + 4);
	if (count < 2 || count > 255 || entries < count || marks + 6 + 14 * entries > b.size()) return {};
	std::set<std::string> seen;
	std::vector<std::string> result;
	size_t p = list + 10;
	for (unsigned i = 0; i < count; ++i) {
		if (p > b.size() - 2 || word(p) < 20 || p + 2 + word(p) > marks) return {};
		const std::string id(b.substr(p + 2, 5));
		if (!clip_id(id) || b.substr(p + 7, 4) != "M2TS" || !seen.insert(id).second) return {};
		const size_t mark = marks + 6 + 14 * i;
		if (b[mark + 1] != 1 || word(mark + 2) != i || number(mark + 4) != number(p + 14) || number(p + 18) <= number(p + 14)) return {};
		result.push_back(id + ".m2ts");
		p += 2 + word(p);
	}
	return result;
}
}  // namespace

std::map<std::string, BluRayTrack> bluray_tracks(const fs::path& path_to_folder, bool* unsure) {
	const auto cannot_tell = [&] {
		if (unsure) *unsure = true;
	};
	const auto folder = path_to_folder.has_filename() ? path_to_folder : path_to_folder.parent_path();
	std::map<std::string, BluRayTrack> result;
	if (folder.filename() != "STREAM" || folder.parent_path().filename() != "BDMV") return result;
	const auto directory = folder.parent_path() / "PLAYLIST";
	std::error_code ec;
	const fs::file_type is = fs::symlink_status(directory, ec).type();
	if (is == fs::file_type::none) cannot_tell();
	if (is != fs::file_type::directory) return result;
	ec.clear();
	std::vector<fs::path> lists;
	for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
		const auto& path = it->path();
		std::string stem;
		if (path.extension() != ".mpls" || !listed_name(path.stem(), stem) || !clip_id(stem) || !fs::is_regular_file(it->symlink_status(ec))) continue;
		lists.push_back(path);
		if (lists.size() > 256) return {};
	}
	if (ec) cannot_tell();
	std::sort(lists.begin(), lists.end());
	for (const auto& path : lists) {
		const auto size = fs::file_size(path, ec);
		if (ec) cannot_tell();
		if (ec || size > 256 * 1024) continue;
		std::string data((size_t)size, 0);
		if (!std::ifstream(path, std::ios::binary).read(data.data(), (std::streamsize)size)) {
			cannot_tell();
			continue;
		}
		const auto files = clips(data);
		if (std::any_of(files.begin(), files.end(), [&](const auto& name) {
			    return result.contains(name) || !fs::is_regular_file(fs::symlink_status(folder / name, ec));
		    })) continue;
		int track = 0;
		for (const auto& name : files) result.emplace(name, BluRayTrack{path.stem().generic_string(), ++track, (int)files.size()});
	}
	return result;
}

std::vector<std::string> ordered_bluray_tracks(const fs::path& folder) {
	std::map<std::pair<std::string, int>, std::string> ordered;
	for (const auto& [name, t] : bluray_tracks(folder))
		ordered[{t.playlist, t.number}] = (folder / name).generic_string();
	std::vector<std::string> paths;
	for (const auto& item : ordered) paths.push_back(item.second);
	return paths;
}
}  // namespace arietta
