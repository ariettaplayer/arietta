// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/playlist_file.h"

#include <filesystem>
#include <set>
#include <unordered_set>

#include "engine/m3u.h"
#include "engine/radio.h"
#include "library/probe.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

// What the entries of a playlist file come to in the library: a file named whole is what the
// player would make of it (one track, or the tracks of a disc image or of an album in one file).
std::vector<PlaylistAddition> additions_of(const PlaylistFile& list, int& passed_over) {
	std::vector<PlaylistAddition> additions;
	for (const PlaylistFileEntry& e : list.entries) {
		// A station is no entry of a playlist of the library (those are tracks of files).
		if (is_stream_url(e.ref.path)) {
			++passed_over;
			continue;
		}
		PlaylistAddition a;
		a.ref = e.ref;
		a.title = e.title;
		a.artist = e.artist;
		a.album = e.album;
		a.seconds = e.seconds;
		const bool whole = e.ref.subtrack < 0 && e.ref.from == 0 && e.ref.to == 0;
		std::error_code ec;
		if (!whole || is_playlist_file(e.ref.path) || !fs::exists(e.ref.path, ec)) {
			if (!is_playlist_file(e.ref.path)) additions.push_back(std::move(a));
			continue;
		}
		// A file named whole: what the player would make of it (one track, or the tracks of a
		// disc image or of an album in one file).
		const std::vector<TrackRef> parts = expand_path(e.ref.path, e.ref.area == TrackRef::Area::Multichannel);
		if (parts.size() <= 1) {
			if (!parts.empty()) a.ref = parts[0];
			additions.push_back(std::move(a));
		} else {
			for (const TrackRef& part : parts) {
				PlaylistAddition one;
				one.ref = part;
				additions.push_back(std::move(one));
			}
		}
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
			const std::string name = it->path().filename().generic_string();
			if (name.empty() || name[0] == '.') continue;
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
	const std::vector<PlaylistAddition> additions = additions_of(list, out.passed_over);
	if (additions.empty()) {
		if (error) *error = "the playlist names no files: " + file;
		return false;
	}
	library.begin();
	out.playlist = library.add_playlist(!name.empty() ? name : !list.name.empty() ? list.name : fs::path(file).stem().generic_string());
	library.add_to_playlist(out.playlist, additions);
	library.commit();
	PlaylistRow row;
	if (library.playlist(out.playlist, row)) out.name = row.name;
	for (const PlaylistEntry& e : library.playlist_entries(out.playlist)) {
		++out.entries;
		out.in_library += e.in_library;
		out.not_there += !e.there;
	}
	return true;
}

bool export_playlist(Library& library, int64_t playlist, const std::string& file, std::string* error) {
	PlaylistRow row;
	if (!library.playlist(playlist, row)) {
		if (error) *error = "there is no such playlist";
		return false;
	}
	PlaylistFile list;
	list.name = row.name;
	for (const PlaylistEntry& e : library.playlist_entries(playlist)) {
		PlaylistFileEntry out;
		out.ref = e.track.ref();
		out.artist = !e.track.artist.empty() ? e.track.artist : e.track.album_artist;
		out.title = e.track.title;
		out.album = e.track.album;
		out.seconds = e.track.seconds;
		list.entries.push_back(std::move(out));
	}
	return write_playlist(file, list, error);   // M3U, PLS or XSPF by the file's ending
}

void keep_found_playlists(Library& library, int64_t root, const std::string& root_path, const std::vector<FoundPlaylistFile>& files) {
	std::unordered_map<std::string, Library::FoundPlaylist> known = library.found_playlists(root);
	const std::string base = root_path == "/" ? std::string() : root_path;
	library.begin();
	for (const FoundPlaylistFile& f : files) {
		const int64_t mark = (int64_t)((uint64_t)f.size * 1000003u + (uint64_t)f.mtime + 1);
		if (const auto it = known.find(f.path); it != known.end()) {
			const bool same = it->second.mark == mark;
			known.erase(it);
			if (same) continue;
		}
		const std::string full = base + "/" + f.path;
		PlaylistFile list;
		int passed_over = 0;
		std::vector<PlaylistAddition> entries;
		if (read_playlist(full, list)) entries = additions_of(list, passed_over);
		// Only what names music: a list of anything else is no playlist (an import keeps a line
		// for a file that is not there; here it must at least be a kind Arietta plays).
		std::erase_if(entries, [](const PlaylistAddition& a) {
			const bool part = a.ref.subtrack >= 0 || a.ref.from != 0 || a.ref.to != 0;
			return !part && !is_audio_file(fs::path(a.ref.path).filename().generic_string());
		});
		const std::string folder = full.substr(0, full.rfind('/'));
		if (entries.empty() || an_albums_list(folder, entries)) library.pass_over_list(root, f.path, mark);
		else library.keep_found_playlist(root, f.path, mark, !list.name.empty() ? list.name : fs::path(f.path).stem().generic_string(), entries);
	}
	for (const auto& [path, gone] : known) library.forget_found_list(root, path);
	library.commit();
}

}  // namespace arietta
