// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/m3u.h"

#include "engine/radio.h"

#include "engine/text_in.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "engine/numbers.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = (char)std::tolower((unsigned char)c);
	return out;
}

bool starts_with_word(std::string_view line, std::string_view word) {
	if (line.size() < word.size()) return false;
	for (size_t i = 0; i < word.size(); ++i)
		if (std::toupper((unsigned char)line[i]) != word[i]) return false;
	return true;
}

std::string trimmed(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return std::string(s);
}

// "%20" and its kind in an address.
std::string percent_decoded(std::string_view s) {
	std::string out;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
			out += (char)std::strtol(std::string(s.substr(i + 1, 2)).c_str(), nullptr, 16);
			i += 2;
		} else {
			out += s[i];
		}
	}
	return out;
}

// The file a line names, as a full path; empty for what is not a file on this computer.
std::string file_of(std::string line, const std::string& folder) {
	const std::string start = lower(line.substr(0, 8));
	if (start.rfind("file://", 0) == 0) {
		// "file:///path", or "file://localhost/path".
		std::string rest = line.substr(7);
		const size_t slash = rest.find('/');
		if (slash == std::string::npos) return {};
		return fs::path(percent_decoded(rest.substr(slash))).lexically_normal().generic_string();
	}
	if (line.find("://") != std::string::npos && line.find("://") < 12) return {};
	// A name written on Windows: backslashes between folders. (A name with both kinds is taken as it is.)
	if (line.find('\\') != std::string::npos && line.find('/') == std::string::npos) {
		for (char& c : line)
			if (c == '\\') c = '/';
		// "C:/Music/..." names a drive this computer does not have under that letter: the line
		// stays as written, and whoever plays it finds no such file.
	}
	const fs::path path(line);
	return (path.is_absolute() ? path : fs::path(folder) / path).lexically_normal().generic_string();
}

// "track=3,area=multichannel,from=12.5,to=40.25": Arietta's own line about the file that follows.
void read_own_line(std::string_view line, TrackRef& ref) {
	size_t at = 0;
	while (at < line.size()) {
		size_t end = line.find(',', at);
		if (end == std::string_view::npos) end = line.size();
		const std::string part = trimmed(line.substr(at, end - at));
		at = end + 1;
		const size_t equals = part.find('=');
		if (equals == std::string::npos) continue;
		const std::string key = lower(part.substr(0, equals)), value = part.substr(equals + 1);
		if (key == "track") {
			const long n = std::strtol(value.c_str(), nullptr, 10);
			if (n >= 1 && n < 100000) ref.subtrack = (int)n - 1;
		} else if (key == "area") {
			ref.area = lower(value) == "multichannel" ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		} else if (key == "from" || key == "to") {
			const double seconds = parse_number(value, -1);
			if (seconds >= 0 && seconds < 1e7) (key == "from" ? ref.from : ref.to) = seconds;
		}
	}
}

}  // namespace

bool is_playlist_file(std::string_view name) {
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos) return false;
	const std::string ending = lower(name.substr(dot));
	return ending == ".m3u" || ending == ".m3u8";
}

namespace {
PlaylistFile parse_utf8(std::string_view text, const std::string& folder);
}

PlaylistFile parse_m3u(std::string_view text, const std::string& folder) {
	// These files came from players of every age and system: whatever they are written in,
	// it is UTF-8 from here on; and where that is in doubt, the reading under which the
	// files it names are there is the right one (see text_in.h).
	return parse_utf8(text_to_utf8(text, [&](const std::string& reading) {
		std::vector<std::string> files;
		for (const PlaylistFileEntry& entry : parse_utf8(reading, folder).entries) files.push_back(entry.ref.path);
		return files;
	}), folder);
}

namespace {

PlaylistFile parse_utf8(std::string_view text, const std::string& folder) {
	PlaylistFile list;
	PlaylistFileEntry next;            // what the lines before a file's line said about it
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string_view::npos) end = text.size();
		std::string line = trimmed(text.substr(at, end - at));
		at = end + 1;
		if (line.empty()) continue;
		if (line[0] == '#') {
			if (starts_with_word(line, "#EXTINF:")) {
				// "#EXTINF:215,Title" and "#EXTINF:215 key=value,Title"; -1 for a length nobody knows.
				const size_t comma = line.find(',');
				next.seconds = parse_number(std::string_view(line).substr(8));
				if (next.seconds < 0) next.seconds = 0;
				next.title = comma == std::string::npos ? std::string() : trimmed(std::string_view(line).substr(comma + 1));
			} else if (starts_with_word(line, "#PLAYLIST:")) {
				list.name = trimmed(std::string_view(line).substr(10));
			} else if (starts_with_word(line, "#ARIETTA:")) {
				read_own_line(std::string_view(line).substr(9), next.ref);
			}
			continue;
		}
		// A station is kept as its address (radio.h); other addresses are passed over.
		next.ref.path = is_stream_url(line) ? line : file_of(line, folder);
		if (next.ref.path.empty()) ++list.passed_over;
		else list.entries.push_back(std::move(next));
		next = PlaylistFileEntry{};
	}
	return list;
}

}  // namespace

bool read_m3u(const std::string& path, PlaylistFile& out, std::string* error) {
	out = PlaylistFile{};
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) {
		if (error) *error = "cannot read " + path;
		return false;
	}
	std::string all;
	char buffer[65536];
	size_t n;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && all.size() < (64u << 20)) all.append(buffer, n);
	std::fclose(f);
	out = parse_m3u(all, fs::absolute(fs::path(path)).parent_path().generic_string());
	return true;
}

std::string format_m3u(const PlaylistFile& list, const std::string& folder) {
	std::string out = "#EXTM3U\n";
	const auto one_line = [](std::string s) {
		for (char& c : s)
			if (c == '\n' || c == '\r') c = ' ';
		return s;
	};
	if (!list.name.empty()) out += "#PLAYLIST:" + one_line(list.name) + "\n";
	const fs::path base = fs::path(folder).lexically_normal();
	for (const PlaylistFileEntry& e : list.entries) {
		std::string own;
		const auto say = [&](const std::string& what) { own += (own.empty() ? "" : ",") + what; };
		if (e.ref.subtrack >= 0) say("track=" + std::to_string(e.ref.subtrack + 1));
		if (e.ref.area == TrackRef::Area::Multichannel) say("area=multichannel");
		if (e.ref.from > 0 || e.ref.to > 0) {
			say("from=" + plain_number(e.ref.from));
			if (e.ref.to > 0) say("to=" + plain_number(e.ref.to));
		}
		if (!own.empty()) out += "#ARIETTA:" + own + "\n";
		if (!e.title.empty() || e.seconds > 0) out += "#EXTINF:" + std::to_string((long)(e.seconds + 0.5)) + "," + one_line(e.title) + "\n";
		if (is_stream_url(e.ref.path)) {
			out += one_line(e.ref.path) + "\n";     // a station, as its address
			continue;
		}
		// Relative where the file lies in the playlist's folder or no more than two folders up
		// from it, short of the top of the disk: a name that climbs further is as good as a
		// whole one and harder to read.
		const fs::path file = fs::path(e.ref.path).lexically_normal();
		std::string name = file.generic_string();
		if (!folder.empty() && file.is_absolute()) {
			const fs::path relative = file.lexically_relative(base);
			int up = 0, depth = 0;
			for (const fs::path& part : relative)
				if (part == "..") ++up;
			for (const fs::path& part : base.relative_path())
				if (!part.empty()) ++depth;
			if (!relative.empty() && up <= 2 && up < depth) name = relative.generic_string();
		}
		// A name that would be read as a comment is written so that it is not.
		if (!name.empty() && name[0] == '#') name = "./" + name;
		out += name + "\n";
	}
	return out;
}

bool write_m3u(const std::string& path, const PlaylistFile& list, std::string* error) {
	const fs::path target = fs::absolute(fs::path(path));
	const std::string text = format_m3u(list, target.parent_path().generic_string());
	const std::string beside = target.generic_string() + ".part";
	std::FILE* f = std::fopen(beside.c_str(), "wb");
	const bool written = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
	const bool closed = f && std::fclose(f) == 0;
	std::error_code ec;
	if (written && closed) fs::rename(beside, target, ec);
	if (!written || !closed || ec) {
		fs::remove(beside, ec);
		if (error) *error = "cannot write " + path;
		return false;
	}
	return true;
}

}  // namespace arietta
