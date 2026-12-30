// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/playlist_file.h"
#include "library/walk.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <set>
#include <unordered_set>

#include "engine/m3u.h"
#include "engine/path_text.h"
#include "engine/radio.h"
#include "library/probe.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

// What the entries of a playlist file come to in the library. A file the library holds is the
// library's tracks of it (of a disc image, those of the area the entry names, else the other).
// A file it does not hold: for a list the listener hands over, what the player would make of it
// (one track, or the tracks of a disc image or of an album in one file); for a list found in the
// music folders, which anybody may have put there, the line as it is: such a list makes the scan
// open nothing (it runs in the program's own process, and a damaged file could take it down).
// A name of another computer than the list's is never looked up (on Windows that signs in to it):
// a found list's is passed over, a list handed over keeps it as it is.
std::vector<PlaylistAddition> additions_of(Library& library, const PlaylistFile& list, const std::string& list_file, bool found, int& passed_over) {
	std::vector<PlaylistAddition> additions;
	for (const PlaylistFileEntry& e : list.entries) {
		// A station is no entry of a playlist of the library (those are tracks of files).
		if (is_stream_url(e.ref.path)) {
			++passed_over;
			continue;
		}
		if (is_playlist_file(e.ref.path)) continue;
		PlaylistAddition a;
		a.ref = e.ref;
		a.title = e.title;
		a.artist = e.artist;
		a.album = e.album;
		a.seconds = e.seconds;
		const bool whole = e.ref.subtrack < 0 && e.ref.from == 0 && e.ref.to == 0;
		const auto add_all = [&](const std::vector<TrackRef>& parts) {
			if (parts.size() <= 1) {
				if (!parts.empty()) a.ref = parts[0];
				additions.push_back(std::move(a));
				return;
			}
			for (const TrackRef& part : parts) {
				PlaylistAddition one;
				one.ref = part;
				additions.push_back(std::move(one));
			}
		};
		if (whole) {
			std::vector<TrackRow> rows = library.file_tracks(e.ref.path);
			if (!rows.empty()) {
				const int area = e.ref.area == TrackRef::Area::Multichannel ? 1 : 0;
				if (std::any_of(rows.begin(), rows.end(), [&](const TrackRow& t) { return t.area == area; }))
					std::erase_if(rows, [&](const TrackRow& t) { return t.area != area; });
				std::vector<TrackRef> parts;
				for (const TrackRow& t : rows) parts.push_back(t.ref());
				add_all(parts);
				continue;
			}
		}
		if (names_another_computer(e.ref.path, list_file)) {
			if (found) ++passed_over;
			else additions.push_back(std::move(a));
			continue;
		}
		std::error_code ec;
		if (found || !whole || !fs::exists(e.ref.path, ec)) {
			additions.push_back(std::move(a));
			continue;
		}
		add_all(expand_path(e.ref.path, e.ref.area == TrackRef::Area::Multichannel));
	}
	return additions;
}

// Whether a list names the files of its own folder (and those below it) and no others, every
// one of them: an album's list. A folder of more than this many files is no album.
constexpr int kMostInAnAlbum = 1000;

bool an_albums_list(const std::string& folder, const std::vector<PlaylistAddition>& entries) {
	std::unordered_set<std::string> named;
	for (const PlaylistAddition& a : entries) {
		const std::string& path = a.ref.path;
		if (path.size() <= folder.size() + 1 || path.compare(0, folder.size(), folder) != 0 || path[folder.size()] != '/') return false;
		named.insert(path);
	}
	int files = 0;
	std::vector<fs::path> folders{fs::path(folder)};
	while (!folders.empty()) {
		const fs::path here = folders.back();
		folders.pop_back();
		std::error_code ec;
		for (fs::directory_iterator it(here, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
			std::string name;
			if (!listed_name(it->path().filename(), name) || name.empty() || name[0] == '.') continue;
			std::error_code e;
			if (it->is_directory(e)) {
				if (!it->is_symlink(e)) folders.push_back(it->path());
				continue;
			}
			if (!is_audio_file(name)) continue;
			if (++files > kMostInAnAlbum || !named.count(it->path().generic_string())) return false;
		}
	}
	return files > 0;
}

}  // namespace

bool import_playlist(Library& library, const std::string& file, const std::string& name, PlaylistImport& out, std::string* error) {
	out = PlaylistImport{};
	PlaylistFile list;
	if (!read_playlist(file, list, error)) return false;
	out.passed_over = list.passed_over;
	const std::vector<PlaylistAddition> additions = additions_of(library, list, file, false, out.passed_over);
	if (additions.empty()) {
		if (error) *error = "the playlist names no files: " + file;
		return false;
	}
	Library::Together change(library);
	out.playlist = library.add_playlist(!name.empty() ? name : !list.name.empty() ? list.name : fs::path(file).stem().generic_string());
	library.add_to_playlist(out.playlist, additions);
	change.done();
	PlaylistRow row;
	if (library.playlist(out.playlist, row)) out.name = row.name;
	for (const PlaylistEntry& e : library.playlist_entries(out.playlist)) {
		++out.entries;
		out.in_library += e.in_library;
		out.not_there += !e.there;
	}
	return true;
}

namespace {

// Whether what lies there can be a playlist (or nothing yet): text, and under a name that is no playlist's only what
// begins as one.
bool is_a_list(const fs::path& path) {
	std::string start(4096, '\0');
	{
		std::FILE* f = std::fopen(path.generic_string().c_str(), "rb");
		if (!f) return false;
		start.resize(std::fread(start.data(), 1, start.size(), f));
		const bool failed = std::ferror(f);
		std::fclose(f);
		if (failed) return false;
	}
	if (start.empty()) return true;
	const bool wide = start.starts_with("\xff\xfe") || start.starts_with("\xfe\xff");
	if (!wide && start.find('\0') != std::string::npos) return false;
	if (is_playlist_file(path.filename().generic_string())) return true;
	const std::string_view text = std::string_view(start).substr(start.starts_with("\xef\xbb\xbf") ? 3 : 0);
	return text.starts_with("#EXTM3U") || text.starts_with("[playlist]") || (text.starts_with("<?xml") && text.find("xspf") != std::string_view::npos);
}

// Why no playlist may be written there; empty where one may. A playlist is written over a playlist and over nothing else, and
// never gets the name of music, of a picture or of a sheet, which the scan would take it for.
std::string why_no_list_at(const std::string& file) {
	std::string name = fs::path(file).filename().generic_string();
	while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();       // (Windows leaves those away)
	if (is_audio_file(name) || is_video_file(name) || is_cue_file(name) || is_image_file(name))
		return "a playlist cannot be called " + name + ": its name ends in .m3u8, .m3u, .pls or .xspf";
	std::error_code ec;
	const fs::file_status there = fs::symlink_status(file, ec);
	if (there.type() == fs::file_type::not_found) return {};
	if (ec || !fs::is_regular_file(file, ec) || !is_a_list(file)) return "there is something of that name that is no playlist, and it is left as it is: " + file;
	return {};
}

}  // namespace

bool export_playlist(Library& library, int64_t playlist, const std::string& file, std::string* error) {
	if (const std::string why = why_no_list_at(file); !why.empty()) {
		if (error) *error = why;
		return false;
	}
	std::error_code ec;
	const bool free = fs::symlink_status(file, ec).type() == fs::file_type::not_found;
	PlaylistRow row;
	if (!library.playlist(playlist, row)) {
		if (error) *error = "there is no such playlist";
		return false;
	}
	PlaylistFile list;
	list.name = row.name;
	int left_out = 0;
	for (const PlaylistEntry& e : library.playlist_entries(playlist)) {
		// (Another player would play what lies there now, by this one's name.)
		left_out += e.taken;
		if (e.taken) continue;
		PlaylistFileEntry out;
		out.ref = e.track.ref();
		out.artist = !e.track.artist.empty() ? e.track.artist : e.track.album_artist;
		out.title = e.track.title;
		out.album = e.track.album;
		out.seconds = e.track.seconds;
		list.entries.push_back(std::move(out));
	}
	if (!write_playlist(file, list, error, free)) return false;      // M3U, PLS or XSPF by the file's ending
	if (left_out > 0 && error)
		*error = (left_out == 1 ? "one entry was" : std::to_string(left_out) + " entries were") + " left out: another song lies where the file was";
	return true;
}

namespace {

// Part of the mark of a list that was read, beside its size and time: another number, and every list
// is read again once. Raise it whenever a list comes to other entries than before for the same
// file. 2: names written percent-encoded.
constexpr uint64_t kListReading = 2;

// A list that cannot be kept is that list's trouble; so many of them are the library's (a full disk,
// another program that holds it), and each further one would wait for it again.
constexpr int kMostRefused = 3;

}  // namespace

std::string keep_found_playlists(Library& library, int64_t root, const std::string& root_path, const std::vector<FoundPlaylistFile>& files,
                                 const std::vector<std::string>& unlisted) {
	std::unordered_map<std::string, Library::FoundPlaylist> known = library.found_playlists(root);
	const std::string base = root_path == "/" ? std::string() : root_path;
	std::string fault;
	int refused = 0;
	const auto keep = [&](const auto& what) {
		try {
			what();
		} catch (const DbError& e) {
			if (fault.empty()) fault = e.what();
			++refused;
		}
	};
	for (const FoundPlaylistFile& f : files) {
		const int64_t mark = (int64_t)((uint64_t)f.size * 1000003u + (uint64_t)f.mtime + kListReading);
		if (const auto it = known.find(f.path); it != known.end()) {
			const bool same = it->second.mark == mark;
			known.erase(it);
			if (same) continue;
		}
		const std::string full = base + "/" + f.path;
		keep([&] {
			std::string name;
			std::vector<PlaylistAddition> entries;
			try {
				PlaylistFile list;
				int passed_over = 0;
				// One that cannot be read just now (another program writes it, a share that stumbled) stays
				// what it was, and is looked at again by the next scan.
				if (!read_playlist(full, list) && !list.too_long) return;
				// (One longer than any list of music is none: passed over, and not read again until it changes.)
				if (!list.too_long) entries = additions_of(library, list, full, true, passed_over);
				// Only what names music: a list of anything else is no playlist (an import keeps a line
				// for a file that is not there; here it must at least be a kind Arietta plays).
				std::erase_if(entries, [](const PlaylistAddition& a) {
					const bool part = a.ref.subtrack >= 0 || a.ref.from != 0 || a.ref.to != 0;
					return !part && !is_audio_file(fs::path(a.ref.path).filename().generic_string());
				});
				if (!entries.empty() && an_albums_list(full.substr(0, full.rfind('/')), entries)) entries.clear();
				name = !list.name.empty() ? list.name : fs::path(f.path).stem().generic_string();
			} catch (const DbError&) {
				throw;
			} catch (const std::exception&) {
				entries.clear();       // nothing can be made of it: no playlist, until the file changes
			}
			if (entries.empty()) library.pass_over_list(root, f.path, mark);
			else library.keep_found_playlist(root, f.path, mark, name, entries);
		});
		if (refused >= kMostRefused) return fault;
	}
	for (const auto& [path, gone] : known)
		if (std::none_of(unlisted.begin(), unlisted.end(), [&](const std::string& folder) { return lies_within(path, folder); })) {
			keep([&] { library.forget_found_list(root, path); });
			if (refused >= kMostRefused) return fault;
		}
	return fault;
}

}  // namespace arietta
