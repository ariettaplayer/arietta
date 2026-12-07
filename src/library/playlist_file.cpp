// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/playlist_file.h"

#include <filesystem>

#include "engine/m3u.h"
#include "engine/radio.h"

namespace fs = std::filesystem;

namespace arietta {

bool import_playlist(Library& library, const std::string& file, const std::string& name, PlaylistImport& out, std::string* error) {
	out = PlaylistImport{};
	PlaylistFile list;
	if (!read_m3u(file, list, error)) return false;
	out.passed_over = list.passed_over;
	std::vector<PlaylistAddition> additions;
	for (const PlaylistFileEntry& e : list.entries) {
		// A station is no entry of a playlist of the library (those are tracks of files).
		if (is_stream_url(e.ref.path)) {
			++out.passed_over;
			continue;
		}
		PlaylistAddition a;
		a.ref = e.ref;
		a.title = e.title;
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
		const std::string& artist = !e.track.artist.empty() ? e.track.artist : e.track.album_artist;
		out.title = artist.empty() ? e.track.title : artist + " - " + e.track.title;
		out.seconds = e.track.seconds;
		list.entries.push_back(std::move(out));
	}
	return write_m3u(file, list, error);
}

}  // namespace arietta
