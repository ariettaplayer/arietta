// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/m3u.h"

#include "engine/file_swap.h"
#include "engine/game_music.h"
#include "engine/path_text.h"
#include "engine/radio.h"

#include "engine/text_in.h"
#include "engine/xml_lite.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>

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

// "%20" and its kind in an address. ("%00" stays as it is: no file's name holds such a byte.)
std::string percent_decoded(std::string_view s) {
	std::string out;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2]) && s.compare(i, 3, "%00") != 0) {
			out += (char)std::strtol(std::string(s.substr(i + 1, 2)).c_str(), nullptr, 16);
			i += 2;
		} else {
			out += s[i];
		}
	}
	return out;
}

// The length a list says a track has, in seconds; 0 for what is none ("-1" for one nobody knows,
// a number no music is as long as).
double length_said(double seconds) { return seconds > 0 && seconds < 1e7 ? seconds : 0; }

// Whether a file a list in `folder` names is there. One on another computer than the list's is not
// looked for (path_text.h).
bool is_there(const std::string& file, const std::string& folder) {
	std::error_code ec;
	return !names_another_computer(file, folder) && fs::exists(fs::path(file), ec);
}

// The full path `place` makes of a name that was percent-encoded. Its bytes are UTF-8 as good as
// always; those of an old code page ("Bj%F6rk") are read as any old text is, by the file that is
// there (text_in.h). What comes out is always UTF-8, without which a name is no path on Windows
// (std::filesystem throws there), but where names are bytes and a file is called just so.
// Trying the code pages takes a thousandth of a second or two and a look for a file in each, so a list
// has `tries` for all its names together: one that leads to its file costs one of them, one that
// does not ten; without any left the likeliest of them is taken.
constexpr int kPageTries = 500;
template <typename Place>
std::string place_of_bytes(const std::string& bytes, const std::string& folder, int& tries, Place place) {
	if (valid_utf8(bytes)) return place(bytes);
#ifndef _WIN32
	if (const std::string file = place(bytes); is_there(file, folder)) return file;
#endif
	if (tries <= 0) return place(western_to_utf8(bytes));
	const std::string file = place(text_to_utf8(bytes, [&](const std::string& reading) {
		std::vector<std::string> files{place(reading)};
		if (names_another_computer(files[0], folder)) files.clear();
		return files;
	}));
	tries -= is_there(file, folder) ? 1 : 10;
	return file;
}

// The file a name without a scheme means, as a full path.
std::string file_named(std::string name, const std::string& folder) {
	// A name written on Windows: backslashes between folders. (A name with both kinds is taken as it is.)
	if (name.find('\\') != std::string::npos && name.find('/') == std::string::npos) {
		for (char& c : name)
			if (c == '\\') c = '/';
		// "C:/Music/..." names a drive this computer does not have under that letter: the line
		// stays as written, and whoever plays it finds no such file.
	}
	const fs::path path(name);
	return (path.is_absolute() ? path : fs::path(folder) / path).lexically_normal().generic_string();
}

// The file a line names, as a full path; empty for what is not a file on this computer.
std::string file_of(const std::string& line, const std::string& folder, int& tries) {
	const std::string start = lower(line.substr(0, 8));
	if (start.rfind("file:", 0) == 0) {
		// "file:///path", "file://localhost/path", "file:/path"; "file:///C:/Music/..." for a
		// drive of Windows, "file://server/share/..." for a share of another computer there.
		std::string rest = line.substr(5), host;
		if (rest.rfind("//", 0) == 0) {
			rest = rest.substr(2);
			const size_t slash = rest.find('/');
			if (slash == std::string::npos) return {};
			host = lower(rest.substr(0, slash));
			rest = rest.substr(slash);
		}
		if (rest.empty() || rest[0] != '/') return {};
		return place_of_bytes(percent_decoded(rest), folder, tries, [&](std::string path) {
			if (path.size() >= 3 && std::isalpha((unsigned char)path[1]) && path[2] == ':') path.erase(0, 1);
			else if (!host.empty() && host != "localhost") path = "//" + host + path;
			return fs::path(path).lexically_normal().generic_string();
		});
	}
	if (line.find("://") != std::string::npos && line.find("://") < 12) return {};
	const std::string written = file_named(line, folder);
	// VLC writes the names of files near the list as the end of their addresses, percent-encoded
	// ("01%20One.flac"). A percent sign may be part of a name too, so the files say which it is.
	if (const std::string decoded = percent_decoded(line); decoded != line && !names_another_computer(written, folder) && !is_there(written, folder))
		if (const std::string meant = place_of_bytes(decoded, folder, tries, [&](const std::string& name) { return file_named(name, folder); }); is_there(meant, folder)) return meant;
	return written;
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

// Arietta's own words about the part of a file an entry is ("track=3,area=multichannel"), or
// nothing for a whole file.
std::string own_line(const TrackRef& ref) {
	std::string own;
	const auto say = [&](const std::string& what) { own += (own.empty() ? "" : ",") + what; };
	if (ref.subtrack >= 0) say("track=" + std::to_string(ref.subtrack + 1));
	if (ref.area == TrackRef::Area::Multichannel) say("area=multichannel");
	if (ref.from > 0 || ref.to > 0) {
		say("from=" + plain_number(ref.from));
		if (ref.to > 0) say("to=" + plain_number(ref.to));
	}
	return own;
}

std::string one_line(std::string s) {
	for (char& c : s)
		if (c == '\n' || c == '\r') c = ' ';
	return s;
}

// "Artist - Title" where the entry has them apart, as M3U and PLS say it.
std::string shown(const PlaylistFileEntry& e) { return e.artist.empty() || e.title.empty() ? e.title : e.artist + " - " + e.title; }

// How a file is named in a playlist that lies in `folder`: relative where the file lies in that
// folder or no more than two folders up from it, short of the top of the disk (a name that
// climbs further is as good as a whole one and harder to read); whole otherwise.
std::string written_name(const std::string& path, const std::string& folder) {
	const fs::path file = fs::path(path).lexically_normal();
	std::string name = file.generic_string();
	if (!folder.empty() && file.is_absolute()) {
		const fs::path base = fs::path(folder).lexically_normal();
		const fs::path relative = file.lexically_relative(base);
		int up = 0, depth = 0;
		for (const fs::path& part : relative)
			if (part == "..") ++up;
		for (const fs::path& part : base.relative_path())
			if (!part.empty()) ++depth;
		if (!relative.empty() && up <= 2 && up < depth) name = relative.generic_string();
	}
	return name;
}

// A name made into the path of an address: every byte but letters, digits, "-._~" and "/"
// (and ":" where `colon`) as "%XX".
std::string uri_encoded(std::string_view name, bool colon) {
	static const char* const hex = "0123456789ABCDEF";
	std::string out;
	for (const char c : name) {
		const unsigned char u = (unsigned char)c;
		if (std::isalnum(u) && u < 0x80) out += c;
		else if (c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || (colon && c == ':')) out += c;
		else {
			out += '%';
			out += hex[u >> 4];
			out += hex[u & 15];
		}
	}
	return out;
}

// The file or station an XSPF location names: an address, or a name relative to the playlist
// (percent-encoded); empty for any other kind of address.
std::string location_of(std::string_view written, const std::string& folder, int& tries) {
	// (Some programs write it on a line of its own between its tags.)
	const size_t first = written.find_first_not_of(" \t\r\n");
	const std::string location = first == std::string_view::npos ? std::string() : trimmed(written.substr(first, written.find_last_not_of(" \t\r\n") - first + 1));
	if (location.empty()) return {};
	if (is_stream_url(location)) return location;
	// A scheme is two letters or more before a colon ("C:/Music" is a drive of Windows written as
	// a name, which is not as XSPF says, and is taken).
	size_t scheme = 0;
	while (scheme < location.size() && (std::isalnum((unsigned char)location[scheme]) || location[scheme] == '+' || location[scheme] == '-' || location[scheme] == '.')) ++scheme;
	if (scheme >= 2 && scheme < location.size() && location[scheme] == ':' && std::isalpha((unsigned char)location[0]))
		return lower(location.substr(0, scheme)) == "file" ? file_of(location, folder, tries) : std::string();
	const std::string name = percent_decoded(location);
	if (name.find("://") != std::string::npos && name.find("://") < 12) return {};
	return place_of_bytes(name, folder, tries, [&](const std::string& n) { return file_named(n, folder); });
}

// `free`: where nothing has the name; what has come there by then stays.
bool write_text(const std::string& path, const std::string& text, std::string* error, bool free) {
	const std::string target = fs::absolute(fs::path(path)).generic_string();
	const std::unique_ptr<WorkingFile> work = WorkingFile::make(working_copy_name(target), nullptr);
	if (work && std::fwrite(text.data(), 1, text.size(), work->file()) == text.size() && work->leave()) {
		std::error_code ec;
		if (free) {
			const Placed placed = take_free_place(work->name(), target, nullptr);
			if (placed == Placed::Yes) return true;
			fs::remove(work->name(), ec);
			if (placed == Placed::Taken) {
				if (error) *error = "another file of that name has come there meanwhile, and it is left as it is: " + path;
				return false;
			}
		} else {
			fs::rename(work->name(), target, ec);
			if (!ec) return true;
			fs::remove(work->name(), ec);
		}
	}
	if (error) *error = "cannot write " + path;
	return false;
}

}  // namespace

bool is_playlist_file(std::string_view name) {
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos) return false;
	const std::string ending = lower(name.substr(dot));
	return ending == ".m3u" || ending == ".m3u8" || ending == ".pls" || ending == ".xspf";
}

namespace {

constexpr size_t kMostEntries = 200000;   // no list of music is longer; one made of short lines took 128 MB for each megabyte
constexpr int kNamesRead = 32;         // so many folders deep a file may lie below its list
constexpr size_t kLongestPath = 32768;

}  // namespace

std::vector<std::string> percent_readings(const std::string& path) {
	std::vector<std::string> out;
	size_t end = path.size();
	std::string decoded;               // what lies behind `end`, with its slash
	// (Not without a limit: a list is anybody's to write.)
	for (int names = 0; names < kNamesRead && path.size() <= kLongestPath && end > 0 && path.find('%') < end; ++names) {
		const size_t slash = path.rfind('/', end - 1);
		const size_t from = slash == std::string::npos ? 0 : slash + 1;
		const std::string written = path.substr(from, end - from);
		std::string name = percent_decoded(written);
		if (!valid_utf8(name)) name = western_to_utf8(name);
		decoded = name + decoded;
		if (name != written) out.push_back(path.substr(0, from) + decoded);
		if (slash == std::string::npos) break;
		decoded = "/" + decoded;
		end = slash;
	}
	return out;
}

PlaylistKind playlist_kind(std::string_view name) {
	const size_t dot = name.rfind('.');
	const std::string ending = dot == std::string_view::npos ? std::string() : lower(name.substr(dot));
	return ending == ".pls" ? PlaylistKind::Pls : ending == ".xspf" ? PlaylistKind::Xspf : PlaylistKind::M3u;
}

namespace {

PlaylistFile parse_utf8(std::string_view text, const std::string& folder, int& tries);
PlaylistFile parse_pls_utf8(std::string_view text, const std::string& folder, int& tries);
PlaylistFile parse_xspf_utf8(std::string_view text, const std::string& folder, int& tries);

// These files came from players of every age and system: whatever they are written in, it is
// UTF-8 from here on; and where that is in doubt, the reading under which the files it names
// are there is the right one (see text_in.h).
PlaylistFile parse_any(std::string_view text, const std::string& folder, PlaylistFile (*parse)(std::string_view, const std::string&, int&)) {
	int tries = kPageTries;
	return parse(text_to_utf8(text, [&](const std::string& reading) {
		std::vector<std::string> files;
		int none = 0;                  // the text's own code page is asked about here, by the names written in it
		for (const PlaylistFileEntry& entry : parse(reading, folder, none).entries)
			if (!names_another_computer(entry.ref.path, folder)) files.push_back(entry.ref.path);   // (on Windows looking one up signs in there)
		return files;
	}), folder, tries);
}

}  // namespace

PlaylistFile parse_m3u(std::string_view text, const std::string& folder) { return parse_any(text, folder, parse_utf8); }
PlaylistFile parse_pls(std::string_view text, const std::string& folder) { return parse_any(text, folder, parse_pls_utf8); }
PlaylistFile parse_xspf(std::string_view text, const std::string& folder) { return parse_any(text, folder, parse_xspf_utf8); }

namespace {

// The comma before the title of an "#EXTINF" line: the first outside the quotes of what stands before it
// (group-title="Pop, Rock"), or the first at all where they do not close.
size_t title_comma(std::string_view line) {
	bool quoted = false;
	for (size_t i = 0; i < line.size(); ++i) {
		if (line[i] == '"' && (quoted || (i > 0 && line[i - 1] == '='))) quoted = !quoted;
		else if (line[i] == ',' && !quoted) return i;
	}
	return line.find(',');
}

PlaylistFile parse_utf8(std::string_view text, const std::string& folder, int& tries) {
	PlaylistFile list;
	PlaylistFileEntry next;            // what the lines before a file's line said about it
	std::set<std::string> games;       // the files of games named so far
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find_first_of("\r\n", at);
		if (end == std::string_view::npos) end = text.size();
		std::string line = trimmed(text.substr(at, end - at));
		at = end + 1;
		if (line.empty()) continue;
		if (line[0] != '#' && list.entries.size() >= kMostEntries) {
			list.too_long = true;
			break;
		}
		if (line[0] == '#') {
			if (starts_with_word(line, "#EXTINF:")) {
				// "#EXTINF:215,Title" and "#EXTINF:215 key=value,Title"; -1 for a length nobody knows.
				const size_t comma = title_comma(line);
				next.seconds = length_said(parse_number(std::string_view(line).substr(8)));
				next.title = comma == std::string::npos ? std::string() : trimmed(std::string_view(line).substr(comma + 1));
			} else if (starts_with_word(line, "#PLAYLIST:")) {
				list.name = trimmed(std::string_view(line).substr(10));
			} else if (starts_with_word(line, "#ARIETTA:")) {
				read_own_line(std::string_view(line).substr(9), next.ref);
			}
			continue;
		}
		// A line of a game's list of songs ("game.nsf::NSF,3,Title,2:30"): the game's file, once,
		// whose songs are the list's where it lies beside the file (game_music.h).
		if (std::string game; names_a_game_song(line, &game)) {
			next.ref.path = file_of(game, folder, tries);
			if (!next.ref.path.empty() && games.insert(next.ref.path).second) list.entries.push_back(std::move(next));
			next = PlaylistFileEntry{};
			continue;
		}
		// A station is kept as its address (radio.h); other addresses are passed over.
		next.ref.path = is_stream_url(line) ? line : file_of(line, folder, tries);
		if (next.ref.path.empty()) ++list.passed_over;
		else list.entries.push_back(std::move(next));
		next = PlaylistFileEntry{};
	}
	return list;
}

// "[playlist]", then "File1=...", "Title1=...", "Length1=..." in any order (and "Arietta1=" for
// the part of a file), the entries in the order of their numbers.
PlaylistFile parse_pls_utf8(std::string_view text, const std::string& folder, int& tries) {
	PlaylistFile list;
	std::map<long, PlaylistFileEntry> said;
	std::map<long, std::string> files;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find_first_of("\r\n", at);
		if (end == std::string_view::npos) end = text.size();
		const std::string line = trimmed(text.substr(at, end - at));
		at = end + 1;
		const size_t eq = line.find('=');
		if (eq == std::string::npos) continue;
		const std::string key = lower(trimmed(std::string_view(line).substr(0, eq)));
		const std::string value = trimmed(std::string_view(line).substr(eq + 1));
		const auto numbered = [&](std::string_view word) -> long {
			if (key.rfind(word, 0) != 0 || key.size() == word.size()) return -1;
			size_t used = 0;
			const double n = parse_number(std::string_view(key).substr(word.size()), -1, &used);
			return used == key.size() - word.size() && n >= 0 && n < 1e6 ? (long)n : -1;
		};
		if (const long n = numbered("file"); n >= 0) files[n] = value;
		else if (const long t = numbered("title"); t >= 0) said[t].title = value;
		else if (const long l = numbered("length"); l >= 0) said[l].seconds = length_said(parse_number(value));
		else if (const long a = numbered("arietta"); a >= 0) read_own_line(value, said[a].ref);
		if (files.size() > kMostEntries || said.size() > kMostEntries) {
			list.too_long = true;
			break;
		}
	}
	for (auto& [n, file] : files) {
		PlaylistFileEntry e = std::move(said[n]);
		e.ref.path = is_stream_url(file) ? file : file_of(file, folder, tries);
		if (e.ref.path.empty()) ++list.passed_over;
		else list.entries.push_back(std::move(e));
	}
	return list;
}

// <playlist><title/><trackList><track><location/><title/><creator/><album/><duration/>
// <meta rel="..."/></track>...</trackList></playlist>
PlaylistFile parse_xspf_utf8(std::string_view text, const std::string& folder, int& tries) {
	PlaylistFile list;
	// The playlist's own title stands before its tracks (each of which may have one too).
	list.name = trimmed(xml_value(text.substr(0, text.find("trackList")), "title"));
	const std::vector<std::string> lists = xml_elements(text, "trackList");
	if (lists.empty()) return list;
	for (const std::string& track : xml_elements(lists.front(), "track")) {
		if (list.entries.size() >= kMostEntries) {
			list.too_long = true;
			break;
		}
		PlaylistFileEntry e;
		// Of several locations, the first that names a file there, else the first that names anything.
		const std::vector<std::string> locations = xml_elements(track, "location");
		for (const std::string& written : locations) {
			const std::string named = location_of(xml_unescape(written), folder, tries);
			if (named.empty()) continue;
			std::error_code ec;
			if (e.ref.path.empty()) e.ref.path = named;
			if (locations.size() == 1) break;
			if (!is_stream_url(named) && !names_another_computer(named, folder) && fs::exists(named, ec)) {
				e.ref.path = named;
				break;
			}
		}
		if (e.ref.path.empty()) {
			++list.passed_over;
			continue;
		}
		e.title = trimmed(xml_value(track, "title"));
		e.artist = trimmed(xml_value(track, "creator"));
		e.album = trimmed(xml_value(track, "album"));
		e.seconds = length_said(parse_number(trimmed(xml_value(track, "duration"))) / 1000);
		for (const std::string& part : xml_elements_with(track, "meta", "rel", kPartRel)) read_own_line(xml_unescape(part), e.ref);
		list.entries.push_back(std::move(e));
	}
	return list;
}

}  // namespace

bool read_playlist(const std::string& path, PlaylistFile& out, std::string* error) {
	out = PlaylistFile{};
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) {
		if (error) *error = "cannot read " + path;
		return false;
	}
	std::string all;
	char buffer[65536];
	size_t n;
	constexpr size_t kMostText = 64u << 20;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && all.size() <= kMostText) all.append(buffer, n);
	// (What came before a fault is a part of the list, or nothing of it.)
	const bool whole = std::ferror(f) == 0;
	std::fclose(f);
	const auto too_long = [&] {
		out.too_long = true;
		if (error) *error = path + " is longer than any list of music, and was not read to its end";
		return false;
	};
	if (!whole) {
		if (error) *error = "cannot read " + path;
		return false;
	}
	if (all.size() > kMostText) return too_long();
	const std::string folder = fs::absolute(fs::path(path)).parent_path().generic_string();
	switch (playlist_kind(path)) {
	case PlaylistKind::Pls: out = parse_pls(all, folder); break;
	case PlaylistKind::Xspf: out = parse_xspf(all, folder); break;
	case PlaylistKind::M3u: out = parse_m3u(all, folder); break;
	}
	return !out.too_long || too_long();
}

std::string format_m3u(const PlaylistFile& list, const std::string& folder) {
	std::string out = "#EXTM3U\n";
	if (!list.name.empty()) out += "#PLAYLIST:" + one_line(list.name) + "\n";
	for (const PlaylistFileEntry& e : list.entries) {
		if (const std::string own = own_line(e.ref); !own.empty()) out += "#ARIETTA:" + own + "\n";
		if (!e.title.empty() || e.seconds > 0) out += "#EXTINF:" + std::to_string((long)(e.seconds + 0.5)) + "," + one_line(shown(e)) + "\n";
		if (is_stream_url(e.ref.path)) {
			out += one_line(e.ref.path) + "\n";     // a station, as its address
			continue;
		}
		std::string name = one_line(written_name(e.ref.path, folder));
		// A name that would be read as a comment is written so that it is not.
		if (!name.empty() && name[0] == '#') name = "./" + name;
		out += name + "\n";
	}
	return out;
}

std::string format_pls(const PlaylistFile& list, const std::string& folder) {
	std::string out = "[playlist]\n";
	int n = 0;
	for (const PlaylistFileEntry& e : list.entries) {
		const std::string number = std::to_string(++n);
		const bool station = is_stream_url(e.ref.path);
		out += "File" + number + "=" + one_line(station ? e.ref.path : written_name(e.ref.path, folder)) + "\n";
		if (!e.title.empty()) out += "Title" + number + "=" + one_line(shown(e)) + "\n";
		out += "Length" + number + "=" + (station || e.seconds <= 0 ? std::string("-1") : std::to_string((long)(e.seconds + 0.5))) + "\n";
		if (const std::string own = own_line(e.ref); !own.empty()) out += "Arietta" + number + "=" + own + "\n";
	}
	out += "NumberOfEntries=" + std::to_string(n) + "\nVersion=2\n";
	return out;
}

std::string format_xspf(const PlaylistFile& list, const std::string& folder) {
	std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\">\n";
	if (!list.name.empty()) out += "  <title>" + xml_escape(list.name) + "</title>\n";
	out += "  <trackList>\n";
	for (const PlaylistFileEntry& e : list.entries) {
		std::string location;
		if (is_stream_url(e.ref.path)) {
			location = e.ref.path;
		} else {
			const std::string name = written_name(e.ref.path, folder);
			if (name.rfind("//", 0) == 0) location = "file:" + uri_encoded(name, true);        // a share of another computer
			else if (fs::path(name).is_absolute() || name.rfind('/', 0) == 0) location = std::string("file://") + (name[0] == '/' ? "" : "/") + uri_encoded(name, true);
			else location = uri_encoded(name, false);
		}
		out += "    <track>\n      <location>" + xml_escape(location) + "</location>\n";
		if (!e.title.empty()) out += "      <title>" + xml_escape(e.title) + "</title>\n";
		if (!e.artist.empty()) out += "      <creator>" + xml_escape(e.artist) + "</creator>\n";
		if (!e.album.empty()) out += "      <album>" + xml_escape(e.album) + "</album>\n";
		if (e.seconds > 0) out += "      <duration>" + std::to_string((long long)(e.seconds * 1000 + 0.5)) + "</duration>\n";
		if (const std::string own = own_line(e.ref); !own.empty()) out += std::string("      <meta rel=\"") + kPartRel + "\">" + xml_escape(own) + "</meta>\n";
		out += "    </track>\n";
	}
	out += "  </trackList>\n</playlist>\n";
	return out;
}

bool write_m3u(const std::string& path, const PlaylistFile& list, std::string* error) {
	return write_text(path, format_m3u(list, fs::absolute(fs::path(path)).parent_path().generic_string()), error, false);
}

bool write_playlist(const std::string& path, const PlaylistFile& list, std::string* error, bool free) {
	const std::string folder = fs::absolute(fs::path(path)).parent_path().generic_string();
	switch (playlist_kind(path)) {
	case PlaylistKind::Pls: return write_text(path, format_pls(list, folder), error, free);
	case PlaylistKind::Xspf: return write_text(path, format_xspf(list, folder), error, free);
	case PlaylistKind::M3u: break;
	}
	return write_text(path, format_m3u(list, folder), error, free);
}

}  // namespace arietta
