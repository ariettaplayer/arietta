// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/guess.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "library/library.h"
#include "library/text.h"

namespace arietta {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string trim(std::string s) {
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
	size_t i = 0;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
	return s.substr(i);
}

// A year between 1900 and 2099 that stands alone in the text, or 0.
int year_in(const std::string& s) {
	for (size_t i = 0; i + 4 <= s.size(); ++i) {
		if (!is_digit(s[i]) || (i > 0 && is_digit(s[i - 1]))) continue;
		if (!(is_digit(s[i + 1]) && is_digit(s[i + 2]) && is_digit(s[i + 3])) || (i + 4 < s.size() && is_digit(s[i + 4]))) continue;
		const int year = std::atoi(s.substr(i, 4).c_str());
		if (year >= 1900 && year <= 2099) return year;
	}
	return 0;
}

bool is_year(const std::string& s) { return s.size() == 4 && year_in(s) != 0; }

// Words that say how something is stored, not what it is.
bool is_format_word(const std::string& text) {
	static const char* const words[] = {"flac", "mp3", "dsd", "dsf", "dff", "sacd", "wav", "ape", "alac", "aac", "ogg", "lossless", "cd", "vinyl", "web",
	                                    "iso", "dsd64", "dsd128", "dsd256", "24bit", "16bit", "hi res", "hires", "24 96", "24 192", "24 44", "24 48", "24 88"};
	const std::string folded = fold(text);
	return std::any_of(std::begin(words), std::end(words), [&](const char* w) { return folded == w; });
}

// Folders that are places to keep things, not albums.
bool is_generic_folder(const std::string& name) {
	static const char* const names[] = {"music", "musik", "muzika", "glazba", "audio", "download", "downloads", "new folder", "unknown", "misc", "various", "mp3",
	                                    "flac", "dsd", "sacd", "desktop", "documents", "temp", "tmp", "incoming", "torrents", "album", "albums", "home", "other",
	                                    "singles", "tracks", "songs", "untitled folder", "stuff", "new"};
	const std::string folded = fold(name);
	return folded.empty() || std::any_of(std::begin(names), std::end(names), [&](const char* n) { return folded == n; });
}

// The text with its dashes of every length as plain " - ", so that there is one thing to split at.
std::string plain_dashes(std::string s) {
	for (const char* dash : {" \xE2\x80\x93 ", " \xE2\x80\x94 "}) {
		for (size_t at = s.find(dash); at != std::string::npos; at = s.find(dash)) s.replace(at, 5, " - ");
	}
	return s;
}

// Split at " - " where it is not inside brackets.
std::vector<std::string> dash_parts(const std::string& s) {
	std::vector<std::string> parts;
	int depth = 0;
	size_t start = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (c == '(' || c == '[' || c == '{') ++depth;
		else if ((c == ')' || c == ']' || c == '}') && depth > 0) --depth;
		else if (depth == 0 && s.compare(i, 3, " - ") == 0) {
			parts.push_back(trim(s.substr(start, i - start)));
			start = i + 3;
			i += 2;
		}
	}
	parts.push_back(trim(s.substr(start)));
	parts.erase(std::remove_if(parts.begin(), parts.end(), [](const std::string& p) { return p.empty(); }), parts.end());
	return parts;
}

// What a folder's (or a disc image's) name says: "Artist - Album (1971) [edition] {format}",
// "1995 - Album (FLAC)", "[SACD] Artist - Album (1971)(2010 remaster)", "Artist - 1971 - Album - FLAC".
struct FolderGuess {
	std::string artist, album;
	int year = 0;
	bool telling = false;              // the name has the form of an album's name, not just any word
};

FolderGuess read_folder_name(std::string name) {
	FolderGuess g;
	name = trim(plain_dashes(name));
	if (name.size() > 4 && fold(name.substr(name.size() - 4)) == "iso" && (name[name.size() - 4] == '_' || name[name.size() - 4] == '.')) name.erase(name.size() - 4);
	// Notes in brackets in front ...
	while (!name.empty() && (name[0] == '[' || name[0] == '{')) {
		const size_t close = name.find(name[0] == '[' ? ']' : '}');
		if (close == std::string::npos) break;
		if (is_year(trim(name.substr(1, close - 1))) && !trim(name.substr(close + 1)).empty()) {
			g.year = std::atoi(trim(name.substr(1, close - 1)).c_str());       // "[1997] The Album"
			g.telling = true;
		}
		name = trim(name.substr(close + 1));
	}
	if (name.size() > 7 && name[0] == '(' && name[5] == ')' && is_year(name.substr(1, 4))) {
		g.year = std::atoi(name.substr(1, 4).c_str());
		g.telling = true;
		name = trim(name.substr(6));
		if (!name.empty() && name[0] == '-') name = trim(name.substr(1));
	}
	// ... and behind: square and curly ones always, round ones if they hold a number or a format
	// ("(1967)", "(FLAC)", "(CBS, CDCBS 69003)"); "(The Best Of ...)" belongs to the name.
	for (;;) {
		name = trim(name);
		if (name.empty()) break;
		const char last = name.back();
		if (last != ')' && last != ']' && last != '}') break;
		const char open = last == ')' ? '(' : last == ']' ? '[' : '{';
		const size_t start = name.rfind(open);
		if (start == std::string::npos || start == 0) break;
		const std::string inside = name.substr(start + 1, name.size() - start - 2);
		const bool has_digit = std::any_of(inside.begin(), inside.end(), is_digit);
		if (last == ')' && !has_digit && !is_format_word(inside)) break;
		// A plain year among the notes is the album's; of several the one that stands first, which is
		// the one seen last here ("(1971)(2010 SHM-SACD)", "(1971) (2010)": 1971).
		if (is_year(trim(inside))) {
			g.year = std::atoi(trim(inside).c_str());
			g.telling = true;
		}
		name.erase(start);
	}
	// A year in front: "1995 - Album", "1972. Artist - Album".
	if (name.size() > 5 && is_year(name.substr(0, 4)) && (name[4] == ' ' || name[4] == '.' || name[4] == '-' || name[4] == '_')) {
		size_t rest = 4;
		while (rest < name.size() && (name[rest] == ' ' || name[rest] == '.' || name[rest] == '-' || name[rest] == '_')) ++rest;
		if (rest < name.size()) {
			if (!g.year) g.year = std::atoi(name.substr(0, 4).c_str());
			g.telling = true;
			name = name.substr(rest);
		}
	}
	std::vector<std::string> parts = dash_parts(name);
	while (parts.size() > 1 && is_format_word(parts.back())) parts.pop_back();
	if (parts.size() >= 3 && is_year(parts[1])) {
		if (!g.year) g.year = std::atoi(parts[1].c_str());
		parts.erase(parts.begin() + 1);
	}
	if (parts.empty()) return g;
	if (parts.size() == 1) {
		g.album = parts[0];
	} else {
		// What a ripping program writes for "not known" is not a name.
		if (fold(parts[0]) != "unknown artist" && fold(parts[0]) != "unknown") g.artist = parts[0];
		g.album = parts[1];
		for (size_t i = 2; i < parts.size(); ++i) g.album += " - " + parts[i];
		g.telling = true;
	}
	// The album's own notes behind its name, once more ("Album (2003)" as the last part).
	for (;;) {
		g.album = trim(g.album);
		if (g.album.empty() || g.album.back() != ')') break;
		const size_t start = g.album.rfind('(');
		if (start == std::string::npos || start == 0) break;
		const std::string inside = g.album.substr(start + 1, g.album.size() - start - 2);
		if (!std::any_of(inside.begin(), inside.end(), is_digit) && !is_format_word(inside)) break;
		if (is_year(trim(inside)) && !g.year) g.year = std::atoi(inside.c_str());
		g.album.erase(start);
	}
	return g;
}

void split(const std::string& path, std::string& folder, std::string& name) {
	const size_t slash = path.rfind('/');
	folder = slash == std::string::npos ? std::string() : path.substr(0, slash);
	name = slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

namespace {

// The disc a folder for one disc of a set is for, by its name; 0 for any other folder. `of_album`:
// what album_folder makes of it.
int disc_of_folder(const std::string& folder, const std::string& of_album) {
	if (of_album == folder) return 0;
	std::string parent, last;
	split(folder, parent, last);
	std::string lower;
	for (const char c : last) lower.push_back(c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c);
	size_t at = lower.find_first_of("0123456789");
	// the number behind the last of the words for a disc
	for (const char* word : {"sacd", "disc", "disk", "dvd", "cd"}) {
		const size_t found = lower.rfind(word);
		if (found == std::string::npos) continue;
		size_t digits = found + std::char_traits<char>::length(word);
		while (digits < lower.size() && !is_digit(lower[digits]) && lower[digits] != '/') ++digits;
		if (digits < lower.size() && is_digit(lower[digits])) {
			at = digits;
			break;
		}
	}
	return at == std::string::npos ? 0 : std::atoi(lower.substr(at, 2).c_str());
}

// "2-03 Title", "11-03 Title", "1.03 Title", "1-3 Title": disc and track. (Not "10.15 Saturday Night".) Returns how long the two are together, 0 for any other name.
size_t disc_and_track(const std::string& stem, int& disc, int& track) {
	size_t dash = 0;
	while (dash < 2 && dash < stem.size() && is_digit(stem[dash])) ++dash;
	const size_t end = dash + 3;
	if (dash == 1 && stem.size() > 4 && stem[1] == '-' && is_digit(stem[2]) && (stem[3] == ' ' || stem[3] == '.' || stem[3] == '_') && stem[0] != '0' && stem[2] != '0') {
		disc = stem[0] - '0';
		track = stem[2] - '0';
		return 3;
	}
	const bool dotted = dash == 1 && stem.size() > end && stem[dash] == '.';
	if (dash == 0 || stem.size() <= end || (stem[dash] != '-' && !dotted) || !is_digit(stem[dash + 1]) || !is_digit(stem[dash + 2]) || is_digit(stem[end])) return 0;
	disc = std::atoi(stem.substr(0, dash).c_str());
	track = std::atoi(stem.substr(dash + 1, 2).c_str());
	return disc > 0 ? end : 0;
}

}  // namespace

int disc_from_folder(const std::string& folder) { return disc_of_folder(folder, album_folder(folder)); }

int disc_from_name(const std::string& name, bool file_is_album, int track) {
	const size_t dot = name.rfind('.');
	const std::string stem = trim(plain_dashes(dot == std::string::npos || dot == 0 ? name : name.substr(0, dot)));
	if (file_is_album) return disc_from_folder(stem);
	int disc = 0, number = 0;
	return disc_and_track(stem, disc, number) != 0 && (track == 0 || track == number) ? disc : 0;
}

PathGuess guess_from_path(const std::string& path_in_root, bool file_is_album) {
	PathGuess out;
	std::string folder, name;
	split(path_in_root, folder, name);
	const size_t dot = name.rfind('.');
	std::string stem = dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);

	const std::string of_album = album_folder(folder);
	out.disc = disc_of_folder(folder, of_album);

	// The album and its artist: from the album's folder, or for a disc image from its own name.
	std::string album_parent, album_name;
	split(of_album, album_parent, album_name);
	const FolderGuess from_folder = file_is_album ? read_folder_name(stem) : read_folder_name(album_name);

	if (file_is_album) {
		out.artist = out.album_artist = from_folder.artist;
		out.album = from_folder.album;
		if (from_folder.year) out.date = std::to_string(from_folder.year);
		return out;
	}

	// The file's name: a number in front, then "Title" or "Artist - Title".
	if (stem.find(' ') == std::string::npos) std::replace(stem.begin(), stem.end(), '_', ' ');
	stem = trim(plain_dashes(stem));
	// "Artist - Album - 01 Title" (Bandcamp's files) in that album's folder: what the folder says already goes.
	bool shops = false;
	if (!from_folder.album.empty()) {
		const std::vector<std::string> said = dash_parts(stem);
		std::string album;
		for (size_t i = 1; i + 1 < said.size(); ++i) {
			album += (i > 1 ? " - " : "") + said[i];
			if (fold(album) != fold(from_folder.album) || (!from_folder.artist.empty() && fold(said[0]) != fold(from_folder.artist)) || !is_digit(said[i + 1][0])) continue;
			shops = true;
			stem = said[i + 1];
			for (size_t k = i + 2; k < said.size(); ++k) stem += " - " + said[k];
			break;
		}
	}
	size_t digits = 0;
	while (digits < stem.size() && is_digit(stem[digits])) ++digits;
	bool numbered = false;
	int disc_in_front = 0, track_in_front = 0;
	if (const size_t both = disc_and_track(stem, disc_in_front, track_in_front); both != 0) {
		size_t rest = both;
		while (rest < stem.size() && (stem[rest] == ' ' || stem[rest] == '.' || stem[rest] == '-' || stem[rest] == '_')) ++rest;
		if (rest < stem.size() && rest > both) {
			if (!out.disc) out.disc = disc_in_front;
			out.track = track_in_front;
			stem = stem.substr(rest);
			numbered = true;
		}
	} else if (digits >= 1 && digits <= 3 && digits < stem.size()) {
		// A number is the track's if it is written as one ("01 ...") or set off from the title
		// ("1. ...", "1 - ..."); "99 Luftballons" and "7 Seconds" are titles.
		size_t rest = digits;
		const char after = stem[rest];
		bool set_off = after == '.' || after == ')' || after == '-' || after == '_';
		if (after == ' ' && stem.compare(rest, 3, " - ") == 0) set_off = true;
		const bool written_as_number = digits >= 2 && (stem[0] == '0' || shops);
		if ((set_off || (written_as_number && after == ' '))) {
			while (rest < stem.size() && (stem[rest] == ' ' || stem[rest] == '.' || stem[rest] == ')' || stem[rest] == '-' || stem[rest] == '_')) ++rest;
			if (rest < stem.size()) {
				out.track = std::atoi(stem.substr(0, digits).c_str());
				stem = stem.substr(rest);
				numbered = true;
			}
		}
	}
	const std::vector<std::string> parts = dash_parts(stem);
	out.title = stem;
	std::string artist_in_name;
	if (parts.size() >= 2) {
		std::string rest = parts[1];
		for (size_t i = 2; i < parts.size(); ++i) rest += " - " + parts[i];
		if (!from_folder.artist.empty()) {
			// "Artist - Title" only if it is the folder's artist; anything else is a title with a dash in it.
			if (fold(parts[0]) == fold(from_folder.artist)) out.title = rest;
		} else {
			artist_in_name = parts[0];
			out.title = rest;
		}
	}

	// The folder stands for an album if its name has the form of one, or if the files in it are
	// numbered like the tracks of one; never if it is a place for all sorts of things.
	const bool is_album = !album_name.empty() && !is_generic_folder(album_name) && !from_folder.album.empty() && (from_folder.telling || numbered);
	if (is_album) {
		out.album = from_folder.album;
		out.artist = out.album_artist = from_folder.artist;
		if (from_folder.year) out.date = std::to_string(from_folder.year);
	}
	if (out.artist.empty()) out.artist = artist_in_name;
	return out;
}

int fill_from_path(const std::string& path_in_root, bool file_is_album, Tags& tags) {
	const PathGuess g = guess_from_path(path_in_root, file_is_album);
	int taken = 0;
	if (tags.title.empty() && !file_is_album && !g.title.empty()) {
		tags.title = g.title;
		taken |= GuessedTitle;
		if (tags.track == 0 && g.track > 0) {
			tags.track = g.track;
			taken |= GuessedTrack;
		}
	} else if (tags.track == 0 && g.track > 0 && !file_is_album) {
		tags.track = g.track;
		taken |= GuessedTrack;
	}
	if (tags.album.empty() && !g.album.empty()) {
		tags.album = g.album;
		taken |= GuessedAlbum;
		// With the album comes who it is by, and the disc it is, where the tags say neither.
		if (tags.album_artists.empty() && tags.album_artist.empty() && !g.album_artist.empty()) tags.album_artists = {g.album_artist};
		if (tags.disc == 0 && g.disc > 0) tags.disc = g.disc;
		if (tags.date.empty() && !g.date.empty()) {
			tags.date = g.date;
			taken |= GuessedDate;
		}
	}
	if (tags.artists.empty() && tags.artist.empty() && !g.artist.empty()) {
		tags.artists = {g.artist};
		taken |= GuessedArtist;
	}
	return taken;
}

}  // namespace arietta
