// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/cue.h"

#include "engine/file_seek.h"
#include "engine/path_text.h"
#include "engine/text_in.h"

#include "engine/ffmpeg_source.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>

#include "engine/sacd_text.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

bool read_whole(const std::string& path, std::string& out) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	char buffer[65536];
	size_t n;
	// (Of a sheet that is cut off, by a fault or for its length, the last track of each file would run to its end.)
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && out.size() <= (4u << 20)) out.append(buffer, n);
	const bool whole = std::ferror(f) == 0 && out.size() <= (4u << 20);
	std::fclose(f);
	return whole;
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

namespace {
std::string ending_of(const std::string& path) {
	std::string ending = fs::path(path).extension().generic_string();
	for (char& c : ending) c = (char)std::tolower((unsigned char)c);
	return ending;
}

uint64_t be(const uint8_t* p, int bytes) {
	uint64_t v = 0;
	for (int i = 0; i < bytes; ++i) v = (v << 8) | p[i];
	return v;
}
}  // namespace

bool parse_flac_cue_block(const uint8_t* block, size_t size, uint32_t rate, const std::string& path, CueSheet& sheet) {
	sheet = CueSheet{};
	// The catalogue number (128), the lead-in (8), "is a CD" and room (259), the number of tracks.
	if (rate == 0 || size < 396) return false;
	const unsigned count = block[395];
	size_t at = 396;
	struct Begins {
		uint64_t sample;
		int number;
		std::string isrc;
		bool audio, preemphasis;
	};
	std::vector<Begins> tracks;
	for (unsigned i = 0; i < count; ++i) {
		if (size - at < 36) return false;
		const uint64_t offset = be(block + at, 8);
		const int number = block[at + 8];
		std::string isrc(reinterpret_cast<const char*>(block + at + 9), 12);
		const uint8_t flags = block[at + 21];
		const unsigned indices = block[at + 35];
		at += 36;
		if ((size - at) / 12 < indices) return false;
		// Where the track is heard from: its index 1 (index 0 is the pause before it), else its
		// first index; the lead-out has none.
		bool found = false;
		uint64_t start = 0;
		for (unsigned k = 0; k < indices; ++k) {
			const uint64_t index = be(block + at + 12 * k, 8);
			const unsigned which = block[at + 12 * k + 8];
			if (!found || which == 1) start = index;
			found = true;
			if (which == 1) break;
		}
		at += 12 * (size_t)indices;
		if (!found || number == 0 || number == 170 || number == 255) continue;
		if (offset > UINT64_MAX / 2 || start > UINT64_MAX / 2) return false;
		for (char& c : isrc)
			if (!std::isalnum((unsigned char)c)) {
				isrc.clear();
				break;
			}
		tracks.push_back({offset + start, number, isrc, (flags & 0x80) == 0, (flags & 0x40) != 0});
	}
	for (size_t i = 1; i < tracks.size(); ++i)
		if (tracks[i].sample <= tracks[i - 1].sample) return false;       // not in order: no use
	for (size_t i = 0; i < tracks.size(); ++i) {
		if (!tracks[i].audio) continue;
		CueTrack t;
		t.number = tracks[i].number;
		t.isrc = tracks[i].isrc;
		t.preemphasis = tracks[i].preemphasis;
		t.file = path;
		t.from = (double)tracks[i].sample / rate;
		t.to = i + 1 < tracks.size() ? (double)tracks[i + 1].sample / rate : 0;   // the last: to the end
		sheet.tracks.push_back(std::move(t));
	}
	if (sheet.tracks.size() < 2) {
		sheet = CueSheet{};
		return false;
	}
	return true;
}

bool read_flac_cue_block(const std::string& path, CueSheet& sheet) {
	sheet = CueSheet{};
	if (ending_of(path) != ".flac") return false;
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	const auto read = [&](uint8_t* into, size_t n) { return std::fread(into, 1, n, f) == n; };
	bool found = false;
	uint8_t head[10];
	if (read(head, 4) && std::memcmp(head, "ID3", 3) == 0 && read(head + 4, 6)) {
		// An ID3 tag in front, which some programs write: passed over.
		const uint64_t length = (uint64_t)(((head[6] & 0x7F) << 21) | ((head[7] & 0x7F) << 14) | ((head[8] & 0x7F) << 7) | (head[9] & 0x7F)) + ((head[5] & 0x10) ? 20 : 10);
		if (!seek_to(f, length) || !read(head, 4)) head[0] = 0;
	}
	if (std::memcmp(head, "fLaC", 4) == 0) {
		uint32_t rate = 0;
		std::vector<uint8_t> block;
		for (int blocks = 0; blocks < 1000; ++blocks) {
			uint8_t h[4];
			if (!read(h, 4)) break;
			const size_t length = (size_t)be(h + 1, 3);
			const unsigned type = h[0] & 0x7F;
			if (type == 0 || type == 5) {
				block.resize(length);
				if (!read(block.data(), length)) break;
				if (type == 0 && length >= 18) rate = (uint32_t)(be(block.data() + 10, 3) >> 4);
				if (type == 5) {
					found = parse_flac_cue_block(block.data(), block.size(), rate, path, sheet);
					break;
				}
			} else if (!seek_on(f, length)) {
				break;
			}
			if (h[0] & 0x80) break;   // the last block before the audio
		}
	}
	std::fclose(f);
	return found;
}

bool may_hold_chapters(const std::string& audio_path) {
	const std::string e = ending_of(audio_path);
	return e == ".m4a" || e == ".m4b" || e == ".mka" || e == ".ogg" || e == ".oga" || e == ".opus" || e == ".mp3" || e == ".wv";
}

bool read_chapters(const std::string& path, CueSheet& sheet) {
	sheet = CueSheet{};
	if (!may_hold_chapters(path)) return false;
	double seconds = 0;
	std::vector<FileChapter> chapters = file_chapters(path, &seconds);
	if (chapters.size() < 2 || seconds < kChaptersFrom) return false;
	std::stable_sort(chapters.begin(), chapters.end(), [](const FileChapter& a, const FileChapter& b) { return a.from < b.from; });
	std::vector<FileChapter> kept;
	for (FileChapter& c : chapters) {
		// Inside the file, and after the one before (two at one place are one).
		if (c.from >= seconds - 0.5 || (!kept.empty() && c.from < kept.back().from + 0.5)) continue;
		kept.push_back(std::move(c));
	}
	if (kept.size() < 2) return false;
	for (size_t i = 0; i < kept.size(); ++i) {
		CueTrack t;
		t.number = (int)i + 1;
		t.title = kept[i].title;
		t.performer = kept[i].artist;
		t.file = path;
		t.from = i == 0 ? 0 : kept[i].from;
		t.to = i + 1 < kept.size() ? kept[i + 1].from : 0;
		sheet.tracks.push_back(std::move(t));
	}
	return true;
}

bool may_hold_parts(const std::string& audio_path) { return may_hold_cue(audio_path) || may_hold_chapters(audio_path); }

bool read_embedded_cue(const std::string& audio_path, CueSheet& sheet) {
	sheet = CueSheet{};
	if (may_hold_cue(audio_path)) {
		std::string text = file_tag(audio_path, "cuesheet");
		if (!text.empty() && parse_cue(std::move(text), fs::path(audio_path).parent_path().generic_string(), sheet, audio_path)) return true;
	}
	return read_flac_cue_block(audio_path, sheet) || read_chapters(audio_path, sheet);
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
		std::string there;
		if (!listed_name(it->path().filename(), there)) continue;
		if (there == name) return file;
		if (found.empty() && same(there, name)) found = (wanted.parent_path() / there).generic_string();
	}
	return found.empty() ? file : found;
#else
	return file;
#endif
}

// What lies in the folders a sheet's files are looked for in, each folder gone through once: a sheet
// is read under every code page there is where its files are not found, and one left over in a
// folder of thousands of files had the folder gone through hundreds of times for each of them.
class Folders {
public:
	struct File {
		std::string path, name, stem, ending;      // the last three in small letters
	};
	const std::vector<File>& in(const fs::path& folder) {
		const auto [at, fresh] = folders_.try_emplace(folder.generic_string());
		if (fresh) {
			std::error_code ec;
			for (fs::directory_iterator it(folder, ec), none; !ec && it != none; it.increment(ec)) {
				std::string text;
				if (!listed_name(it->path(), text)) continue;
				const fs::path there = it->path();
				at->second.push_back({there.generic_string(), low(there.filename().generic_string()), low(there.stem().generic_string()), low(there.extension().generic_string())});
			}
		}
		return at->second;
	}
	static std::string low(std::string text) {
		for (char& c : text) c = (char)std::tolower((unsigned char)c);
		return text;
	}

private:
	std::map<std::string, std::vector<File>> folders_;
};

std::string there_or_alike(const std::string& file, Folders& folders) {
	static const char* const kEndings[] = {".flac", ".wv", ".ape", ".m4a", ".tta", ".tak", ".wav", ".aiff", ".aif", ".dsf", ".dff", ".ogg", ".opus", ".mp3"};
	std::error_code ec;
	if (fs::exists(file, ec)) return as_written(file);
	const fs::path wanted(file);
	const std::vector<Folders::File>& there = folders.in(wanted.parent_path());
	for (const char* ending : kEndings) {
		fs::path other = wanted;
		other.replace_extension(ending);
		const std::string path = other.generic_string();
		if (std::any_of(there.begin(), there.end(), [&](const Folders::File& f) { return f.path == path; })) return path;
	}
	const std::string name = Folders::low(wanted.filename().generic_string()), stem = Folders::low(wanted.stem().generic_string());
	const Folders::File *by_name = nullptr, *by_stem = nullptr;
	int names = 0, stems = 0;
	for (const Folders::File& f : there) {
		if (f.name == name) {
			by_name = &f;
			++names;
		} else if (f.stem == stem && std::any_of(std::begin(kEndings), std::end(kEndings), [&](const char* known) { return f.ending == known; })) {
			by_stem = &f;
			++stems;
		}
	}
	if (names == 1) return by_name->path;
	if (names == 0 && stems == 1) return by_stem->path;
	return file;
}

}  // namespace

namespace {
bool parse_utf8(const std::string& all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file, Folders& folders);
}

bool parse_cue(std::string all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file) {
	// Sheets are older than UTF-8 on many disks, and many were written on other systems:
	// whatever this one is written in, it is UTF-8 from here on (see text_in.h), the names of
	// its files included, which is how the files are named on a disk of today. Where it is
	// in doubt what a sheet is written in, the reading under which its files are there is
	// the right one.
	Folders folders;
	const std::string text = text_to_utf8(all, [&](const std::string& reading) {
		std::vector<std::string> files;
		CueSheet read;
		if (only_file.empty() && parse_utf8(reading, folder_name, read, only_file, folders))
			for (const CueTrack& track : read.tracks)
				if (files.empty() || files.back() != track.file) files.push_back(track.file);
		return files;
	});
	return parse_utf8(text, folder_name, sheet, only_file, folders);
}

namespace {

bool parse_utf8(const std::string& all, const std::string& folder_name, CueSheet& sheet, const std::string& only_file, Folders& folders) {
	sheet = CueSheet{};
	const fs::path folder(folder_name);
	std::string file, beside;
	std::vector<std::string> named;                // the files the sheet names, as it writes them
	CueTrack* track = nullptr;
	bool in_tracks = false;                        // a track has been named: what follows is a track's, also a data track's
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
			else if (what == "DISCNUMBER" || what == "TOTALDISCS") (what == "DISCNUMBER" ? sheet.disc : sheet.discs) = std::clamp(std::atoi(word(line, at).c_str()), 0, 999);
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
			std::string named_place;
			// (A set's sheet lies above the folders of its discs: FILE "CD1\01 One.flac". Below the sheet's
			// folder only.)
			if (const fs::path below = as_named.lexically_normal(); as_named.is_relative() && below.has_parent_path() && !below.has_root_path() && *below.begin() != "..") {
				std::error_code ec;
				const std::string there = there_or_alike((folder / below).generic_string(), folders);
				if (fs::exists(there, ec)) named_place = there;
			}
			if (named_place.empty()) named_place = there_or_alike((folder / as_named.filename()).generic_string(), folders);
			// (Never a name of another computer than the sheet's: on Windows looking it up signs in there.)
			beside.clear();
			if (as_named.is_absolute() && !names_another_computer(name, folder_name)) {
				std::error_code ec;
				const std::string there = there_or_alike(as_named.generic_string(), folders);
				if (fs::exists(there, ec)) {
					if (there != named_place && fs::exists(named_place, ec)) beside = named_place;
					named_place = there;
				}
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
			in_tracks = true;
			if (kind != "AUDIO" || file.empty()) continue;
			sheet.tracks.emplace_back();
			track = &sheet.tracks.back();
			track->number = std::atoi(number.c_str());
			track->file = file;
			track->beside = beside;
			track->from = -1;
		} else if (command == "TITLE") {
			if (track || !in_tracks) (track ? track->title : sheet.title) = clean_disc_text(rest(line, at));
		} else if (command == "PERFORMER") {
			if (track || !in_tracks) (track ? track->performer : sheet.performer) = clean_disc_text(rest(line, at));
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
				track->beside = beside;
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
	std::map<std::string, std::vector<double>> starts;      // in each file (a sheet may come back to one it has left)
	for (const CueTrack& t : sheet.tracks) starts[t.file].push_back(t.from);
	for (auto& [name, all_starts] : starts) std::sort(all_starts.begin(), all_starts.end());
	for (CueTrack& t : sheet.tracks) {
		const std::vector<double>& all_starts = starts[t.file];
		if (all_starts.size() == 1) t.from = 0;
		else if (const auto next = std::upper_bound(all_starts.begin(), all_starts.end(), t.from); next != all_starts.end()) t.to = *next;
	}
	return !sheet.tracks.empty();
}

}  // namespace

bool in_file(const CueTrack& track, const std::string& audio_path) {
	const auto same = [&](const std::string& named) {
		if (named.empty()) return false;
		if (named == audio_path) return true;
		const fs::path a(named), b(audio_path);
		if (a.lexically_normal() == b.lexically_normal()) return true;
		// (Spelt otherwise, or come to by a link: asked only where the names are alike.)
		if (Folders::low(a.filename().generic_string()) != Folders::low(b.filename().generic_string())) return false;
		std::error_code ec;
		return fs::equivalent(a, b, ec) && !ec;
	};
	return same(track.file) || same(track.beside);
}

namespace {

using SheetAsked = std::function<bool(const std::string& cue_path, const CueSheet& sheet)>;

bool ask_sheet(const fs::path& cue, const std::string& audio_path, const SheetAsked& is_it) {
	CueSheet sheet;
	const std::string path = cue.generic_string();
	return read_cue(path, sheet) && std::any_of(sheet.tracks.begin(), sheet.tracks.end(), [&](const CueTrack& t) { return in_file(t, audio_path); }) && is_it(path, sheet);
}

// The sheet called like the file.
bool own_sheet(const std::string& audio_path, const SheetAsked& is_it) {
	std::error_code ec;
	for (const fs::path& candidate : {fs::path(audio_path).replace_extension(".cue"), fs::path(audio_path + ".cue")})
		if (fs::is_regular_file(candidate, ec) && ask_sheet(candidate, audio_path, is_it)) return true;
	return false;
}

// The sheets in a folder that have a track in this file, by their names. `most`: names of the folder looked at (0: all).
bool sheets_in(const fs::path& folder, const std::string& audio_path, size_t most, const SheetAsked& is_it) {
	constexpr size_t kMostSheets = 16;     // of a folder are read
	std::vector<fs::path> sheets;
	size_t names = 0;
	std::error_code ec;
	for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
		if (most > 0 && ++names > most) return false;
		std::string text;
		if (!listed_name(it->path(), text)) continue;
		std::string ending = it->path().extension().generic_string();
		for (char& c : ending) c = (char)std::tolower((unsigned char)c);
		if (ending == ".cue") sheets.push_back(it->path());
	}
	std::sort(sheets.begin(), sheets.end());
	if (sheets.size() > kMostSheets) sheets.resize(kMostSheets);
	return std::any_of(sheets.begin(), sheets.end(), [&](const fs::path& cue) { return ask_sheet(cue, audio_path, is_it); });
}

}  // namespace

std::string cue_beside(const std::string& audio_path) {
	std::string found;
	const auto take = [&](const std::string& cue, const CueSheet&) {
		const bool another = !found.empty();
		found = another ? std::string() : cue;
		return another;
	};
	if (own_sheet(audio_path, [&](const std::string& cue, const CueSheet&) { found = cue; return true; })) return found;
	// A sheet under another name that names this file, if it is the only such one.
	sheets_in(fs::path(audio_path).parent_path(), audio_path, 0, take);
	return found;
}

bool any_cue_about(const std::string& audio_path, const std::function<bool(const CueSheet&)>& is_it) {
	const SheetAsked ask = [&](const std::string&, const CueSheet& sheet) { return is_it(sheet); };
	const fs::path folder = fs::path(audio_path).parent_path();
	if (own_sheet(audio_path, ask) || sheets_in(folder, audio_path, 0, ask)) return true;
	// (A folder of thousands is a whole collection's, not a set's: it is not gone through for each song played.)
	constexpr size_t kMostNames = 1000;
	return folder.has_parent_path() && folder.has_filename() && sheets_in(folder.parent_path(), audio_path, kMostNames, ask);
}

std::vector<TrackRef> cue_tracks(const std::string& cue_path) {
	std::vector<TrackRef> out;
	CueSheet sheet;
	if (!read_cue(cue_path, sheet)) return out;
	// Counted per file, as the library counts the tracks of a file.
	std::map<std::string, int> counted;
	for (const CueTrack& t : sheet.tracks) {
		TrackRef ref;
		ref.path = t.file;
		ref.subtrack = counted[t.file]++;
		ref.from = t.from;
		ref.to = t.to;
		ref.sheet = cue_path;
		out.push_back(std::move(ref));
	}
	return out;
}

}  // namespace arietta
