// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/cue.h"

#include "engine/text_in.h"

#include "engine/ffmpeg_source.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "engine/sacd_text.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

bool read_whole(const std::string& path, std::string& out) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	char buffer[65536];
	size_t n;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && out.size() < (4u << 20)) out.append(buffer, n);
	std::fclose(f);
	return true;
}

std::string upper(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

// The next word of a line, or what stands between quotes. `at` moves behind it.
std::string word(const std::string& line, size_t& at) {
	while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
	if (at >= line.size()) return {};
	if (line[at] == '"') {
		const size_t end = line.find('"', at + 1);
		const std::string inside = line.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
		at = end == std::string::npos ? line.size() : end + 1;
		return inside;
	}
	const size_t start = at;
	while (at < line.size() && line[at] != ' ' && line[at] != '\t') ++at;
	return line.substr(start, at - start);
}

// What is left of a line, without quotes around it.
std::string rest(const std::string& line, size_t at) {
	while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
	std::string value = line.substr(at);
	while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
	if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
	return value;
}

// "mm:ss:ff", 75 frames to the second. Negative if it is not a time.
double time_of(const std::string& text) {
	unsigned m = 0, s = 0, f = 0;
	if (std::sscanf(text.c_str(), "%u:%u:%u", &m, &s, &f) != 3 || s >= 60 || f >= 75) return -1;
	return m * 60.0 + s + f / 75.0;
}

}  // namespace

bool read_cue(const std::string& cue_path, CueSheet& sheet, std::string* error) {
	sheet = CueSheet{};
	std::string all;
	if (!read_whole(cue_path, all)) {
		if (error) *error = "cannot read " + cue_path;
		return false;
	}
	if (!parse_cue(std::move(all), fs::path(cue_path).parent_path().generic_string(), sheet)) {
		if (error) *error = "no tracks in " + cue_path;
		return false;
	}
	return true;
}

bool may_hold_cue(const std::string& audio_path) {
	std::string ending = fs::path(audio_path).extension().generic_string();
	for (char& c : ending) c = (char)std::tolower((unsigned char)c);
	return ending == ".flac" || ending == ".wv" || ending == ".ape" || ending == ".tak" || ending == ".tta";
}

bool read_embedded_cue(const std::string& audio_path, CueSheet& sheet) {
	sheet = CueSheet{};
	if (!may_hold_cue(audio_path)) return false;
	std::string text = file_tag(audio_path, "cuesheet");
	return !text.empty() && parse_cue(std::move(text), fs::path(audio_path).parent_path().generic_string(), sheet, audio_path);
}

std::vector<TrackRef> embedded_cue_tracks(const std::string& audio_path) {
	std::vector<TrackRef> out;
	CueSheet sheet;
	if (!read_embedded_cue(audio_path, sheet) || sheet.tracks.size() < 2) return out;
	int number = 0;
	for (const CueTrack& t : sheet.tracks) {
		TrackRef ref;
		ref.path = audio_path;
		ref.subtrack = number++;
		ref.from = t.from;
		ref.to = t.to;
		out.push_back(std::move(ref));
	}
	return out;
}

namespace {

// A sheet names the files the ripping program wrote, as a rule WAV files; they have often been
// made into another kind since and kept their names. And it may have been written on a
// system that takes capitals and small letters for the same. If the file named is not
// there, the one that is meant is: the file of the same name with another ending; else the
// only file whose name differs in nothing but capitals; else the only one of which both
// is true. A name that fits several files fits none.
// The name of a file that is there, as its folder writes it. Where the disk takes capitals and
// small letters for the same (Windows, and macOS as a rule), a file is there under any of them,
// and the name shown and kept should be its own.
std::string as_written(const std::string& file) {
#if defined(_WIN32) || defined(__APPLE__)
	std::error_code ec;
	const fs::path wanted(file);
	const std::string name = wanted.filename().generic_string();
	const auto same = [](const std::string& a, const std::string& b) {
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); });
	};
	std::string found;
	for (fs::directory_iterator it(wanted.parent_path(), ec), none; !ec && it != none; it.increment(ec)) {
		const std::string there = it->path().filename().generic_string();
		if (there == name) return file;
		if (found.empty() && same(there, name)) found = (wanted.parent_path() / there).generic_string();
	}
	return found.empty() ? file : found;
#else
	return file;
#endif
}

std::string there_or_alike(const std::string& file) {
	static const char* const kEndings[] = {".flac", ".wv", ".ape", ".m4a", ".tta", ".tak", ".wav", ".aiff", ".aif", ".dsf", ".dff", ".ogg", ".opus", ".mp3"};
	std::error_code ec;
	if (fs::exists(file, ec)) return as_written(file);
	const fs::path wanted(file);
	for (const char* ending : kEndings) {
		fs::path other = wanted;
		other.replace_extension(ending);
		if (fs::exists(other, ec)) return as_written(other.generic_string());
	}
	const auto low = [](std::string text) {
		for (char& c : text) c = (char)std::tolower((unsigned char)c);
		return text;
	};
	const std::string name = low(wanted.filename().generic_string()), stem = low(wanted.stem().generic_string());
	std::vector<std::string> by_name, by_stem;
	for (fs::directory_iterator it(wanted.parent_path(), ec), none; !ec && it != none; it.increment(ec)) {
		const fs::path there = it->path();
		if (low(there.filename().generic_string()) == name) {
			by_name.push_back(there.generic_string());
		} else if (low(there.stem().generic_string()) == stem) {
			const std::string ending = low(there.extension().generic_string());
			for (const char* known : kEndings)
				if (ending == known) by_stem.push_back(there.generic_string());
		}
	}
	if (by_name.size() == 1) return by_name[0];
	if (by_name.empty() && by_stem.size() == 1) return by_stem[0];
	return file;
}

}  // namespace

namespace {
bool parse_utf8(const std::string& all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file);
}

bool parse_cue(std::string all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file) {
	// Sheets are older than UTF-8 on many disks, and many were written on other systems:
	// whatever this one is written in, it is UTF-8 from here on (see text_in.h), the names of
	// its files included, which is how the files are named on a disk of today. Where it is
	// in doubt what a sheet is written in, the reading under which its files are there is
	// the right one.
	const std::string text = text_to_utf8(all, [&](const std::string& reading) {
		std::vector<std::string> files;
		CueSheet read;
		if (only_file.empty() && parse_utf8(reading, folder_name, read, only_file))
			for (const CueTrack& track : read.tracks)
				if (files.empty() || files.back() != track.file) files.push_back(track.file);
		return files;
	});
	return parse_utf8(text, folder_name, sheet, only_file);
}

namespace {

bool parse_utf8(const std::string& all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file) {
	sheet = CueSheet{};
	const fs::path folder(folder_name);
	std::string file;
	std::vector<std::string> named;                // the files the sheet names, as it writes them
	CueTrack* track = nullptr;
	size_t pos = 0;
	while (pos <= all.size()) {
		size_t end = all.find_first_of("\r\n", pos);
		if (end == std::string::npos) end = all.size();
		const std::string line = all.substr(pos, end - pos);
		pos = end + 1;
		size_t at = 0;
		const std::string command = upper(word(line, at));
		if (command.empty()) continue;
		if (command == "REM") {
			const std::string what = upper(word(line, at));
			if (what == "DATE") sheet.date = clean_disc_text(rest(line, at));
			else if (what == "GENRE") sheet.genre = clean_disc_text(rest(line, at));
		} else if (command == "FILE") {
			// The name runs to the last word of the line, which says what kind of file it is.
			std::string name = rest(line, at);
			if (line.find('"', at) == std::string::npos) {
				const size_t kind = name.find_last_of(" \t");
				if (kind != std::string::npos) name = name.substr(0, kind);
			} else {
				size_t from = at;
				name = word(line, from);
			}
			std::replace(name.begin(), name.end(), '\\', '/');
			if (std::find(named.begin(), named.end(), name) == named.end()) named.push_back(name);
			const fs::path as_named(name);
			// Beside the sheet, wherever the sheet says it was made; a path from the top of this
			// disk where it leads to a file (on Windows "C:/Music/..." is that, though it may
			// have been written on another computer: then the file beside the sheet).
			const std::string beside = there_or_alike((folder / as_named.filename()).generic_string());
			std::string named_place = beside;
			if (as_named.is_absolute()) {
				std::error_code ec;
				const std::string there = there_or_alike(as_named.generic_string());
				if (fs::exists(there, ec)) named_place = there;
			}
			file = !only_file.empty() ? only_file : named_place;
			// A track that has been named and has not begun yet begins in this file. That is the
			// form the most used ripper writes for an album in a file per track when the pause
			// before a track is left at the end of the file before it:
			//     FILE "01.wav" / TRACK 01 / INDEX 01 00:00:00 / TRACK 02 / INDEX 00 03:58:20
			//     FILE "02.wav" / INDEX 01 00:00:00
			// (Read as "a file ends the track", such a sheet lost every track with a pause before
			// it: of real twelve-track sheets, one track was left.)
			if (track && track->from >= 0) track = nullptr;
		} else if (command == "TRACK") {
			const std::string number = word(line, at);
			const std::string kind = upper(word(line, at));
			track = nullptr;
			if (kind != "AUDIO" || file.empty()) continue;
			sheet.tracks.emplace_back();
			track = &sheet.tracks.back();
			track->number = std::atoi(number.c_str());
			track->file = file;
			track->from = -1;
		} else if (command == "TITLE") {
			(track ? track->title : sheet.title) = clean_disc_text(rest(line, at));
		} else if (command == "PERFORMER") {
			(track ? track->performer : sheet.performer) = clean_disc_text(rest(line, at));
		} else if (command == "FLAGS" && track) {
			for (std::string flag = upper(word(line, at)); !flag.empty(); flag = upper(word(line, at)))
				if (flag == "PRE") track->preemphasis = true;
		} else if (command == "ISRC" && track) {
			track->isrc = clean_disc_text(rest(line, at));
		} else if (command == "INDEX" && track) {
			const int index = std::atoi(word(line, at).c_str());
			const double time = time_of(word(line, at));
			if (index == 1 && time >= 0 && track->from < 0) {
				track->from = time;
				track->file = file;                        // where it begins is the file it is in
			}
		}
	}
	// A sheet kept inside a file says how that file is cut into tracks. One that names several
	// files is the sheet of an album in a file per track (rippers put the album's sheet into
	// every one of its files): it says nothing about this file, which is one track.
	if (!only_file.empty() && named.size() > 1) sheet.tracks.clear();
	// A track without its start is no track. Each ends where the next one in the same file starts.
	sheet.tracks.erase(std::remove_if(sheet.tracks.begin(), sheet.tracks.end(), [](const CueTrack& t) { return t.from < 0; }), sheet.tracks.end());
	// A file that holds one track is that track, all of it: where the sheet says the track
	// begins a little into its file, that is the pause before it, which a ripper may put
	// there, and which is part of the disc as it plays.
	for (size_t i = 0; i < sheet.tracks.size(); ++i) {
		const bool alone = (i == 0 || sheet.tracks[i - 1].file != sheet.tracks[i].file) && (i + 1 == sheet.tracks.size() || sheet.tracks[i + 1].file != sheet.tracks[i].file);
		if (alone) sheet.tracks[i].from = 0;
	}
	for (size_t i = 0; i + 1 < sheet.tracks.size(); ++i)
		if (sheet.tracks[i + 1].file == sheet.tracks[i].file && sheet.tracks[i + 1].from > sheet.tracks[i].from) sheet.tracks[i].to = sheet.tracks[i + 1].from;
	return !sheet.tracks.empty();
}

}  // namespace

std::string cue_beside(const std::string& audio_path) {
	const fs::path audio(audio_path);
	std::error_code ec;
	for (const fs::path& candidate : {fs::path(audio).replace_extension(".cue"), fs::path(audio_path + ".cue")})
		if (fs::is_regular_file(candidate, ec)) return candidate.generic_string();
	// A sheet under another name that names this file, if it is the only such one.
	std::string found;
	int sheets = 0;
	for (fs::directory_iterator it(audio.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
		std::string ending = it->path().extension().generic_string();
		for (char& c : ending) c = (char)std::tolower((unsigned char)c);
		if (ending != ".cue" || ++sheets > 16) continue;
		CueSheet sheet;
		if (!read_cue(it->path().generic_string(), sheet)) continue;
		for (const CueTrack& t : sheet.tracks)
			if (fs::path(t.file).filename() == audio.filename()) {
				if (!found.empty() && found != it->path().generic_string()) return {};
				found = it->path().generic_string();
				break;
			}
	}
	return found;
}

std::vector<TrackRef> cue_tracks(const std::string& cue_path) {
	std::vector<TrackRef> out;
	CueSheet sheet;
	if (!read_cue(cue_path, sheet)) return out;
	// Counted per file, as the library counts the tracks of a file.
	std::string file;
	int in_file = 0;
	for (const CueTrack& t : sheet.tracks) {
		if (t.file != file) {
			file = t.file;
			in_file = 0;
		}
		TrackRef ref;
		ref.path = t.file;
		ref.subtrack = in_file++;
		ref.from = t.from;
		ref.to = t.to;
		out.push_back(std::move(ref));
	}
	return out;
}

}  // namespace arietta
