// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/open_paths.h"

#include "engine/radio.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_map>

#include "engine/cue.h"
#include "engine/m3u.h"
#include "library/guess.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/walk.h"

namespace fs = std::filesystem;

namespace arietta {

QueueItem queue_item(const TrackRow& t) {
	QueueItem q;
	q.ref = t.ref();
	q.library_track = t.id;
	q.title = t.title;
	q.artist = !t.artist.empty() ? t.artist : t.album_artist;
	q.album = t.album;
	q.seconds = t.seconds;
	q.loudness = t.loudness;
	if (t.album_id != 0) q.group = "album " + std::to_string(t.album_id);     // what it stays with when albums are shuffled
	return q;
}

namespace {

// One thing to play: a file with all its tracks, or one track of a file (a playlist can say that).
struct Wanted {
	std::string file;                  // or a station's address (`station`)
	bool station = false;
	bool whole = true;
	TrackRef part;
	std::string title;                 // what a playlist or a sheet says about it
	std::string artist, album;         // what a sheet says
	double seconds = 0;
};

// Whether a part named from outside is this track of the file: the same track of the same
// form, and, where both say from where to where, the same stretch (a sheet handed over may
// cut a file up otherwise than the sheet the library read).
template <typename Track>
bool is_part(const Track& t, const TrackRef& part) {
	if (t.subtrack != part.subtrack || (t.area == 1) != (part.area == TrackRef::Area::Multichannel)) return false;
	const bool stretch = part.from > 0 || part.to > 0 || t.from > 0 || t.to > 0;
	return !stretch || (std::abs(t.from - part.from) < 0.05 && std::abs(t.to - part.to) < 0.05);
}

std::string full_path(const std::string& path) {
	std::error_code ec;
	fs::path full = fs::absolute(fs::path(path), ec);
	if (ec) full = path;
	std::string text = full.lexically_normal().generic_string();
	while (text.size() > 1 && text.back() == '/') text.pop_back();
	return text;
}

// The file with the two folders above it: what its place says about it (guess.h reads names of
// folders as "artist - album", and the folder above as the artist).
std::string place_of(const std::string& file) {
	size_t from = file.size();
	for (int parts = 0; parts < 3 && from != std::string::npos && from > 0; ++parts) from = file.rfind('/', from - 1);
	return from == std::string::npos ? file : file.substr(from + 1);
}

std::string stem_of_file(const std::string& file) { return fs::path(file).stem().generic_string(); }

// A track as the helper read it, as an entry of the queue: named as the library would name it.
QueueItem item_of(const std::string& file, const TrackRecord& record) {
	Tags tags = record.tags;
	fill_from_path(place_of(file), record.subtrack >= 0, tags);
	QueueItem q;
	q.ref.path = file;
	q.ref.subtrack = record.subtrack;
	q.ref.area = record.area == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
	q.ref.from = record.from;
	q.ref.to = record.to;
	q.title = !tags.title.empty() ? tags.title : record.subtrack >= 0 ? "Track " + std::to_string(record.subtrack + 1) : stem_of_file(file);
	q.artist = tags.artist_text();
	if (q.artist.empty()) q.artist = tags.album_artist_text();
	int disc = 0;
	q.album = without_disc_suffix(tags.album, disc);
	q.seconds = record.audio.seconds;
	return q;
}

}  // namespace

// A station as an entry of the queue: named by the list it came from, else by its address (it
// says its own name and what it plays once it is heard).
QueueItem station_item(const std::string& url, const std::string& name) {
	QueueItem q;
	q.ref.path = url;
	q.title = !name.empty() ? name : station_name_of(url);
	q.album = "Internet radio";
	q.group = "station " + url;
	return q;
}

namespace {

struct Collector {
	const OpenOptions& options;
	OpenedPaths& out;
	std::vector<Wanted> wanted;

	bool cancelled() const { return options.cancelled && options.cancelled(); }

	void file(const std::string& path) {
		Wanted w;
		w.file = path;
		wanted.push_back(std::move(w));
	}

	void folder(const std::string& path) {
		walk_folders(fs::path(path), {}, [&](const WalkedFolder& folder) {
			if (cancelled()) return false;
			for (const fs::directory_entry& entry : folder.entries) {
				std::error_code ec;
				if (!entry.is_regular_file(ec)) continue;
				const std::string name = entry.path().filename().generic_string();
				if (is_audio_file(name)) file(entry.path().generic_string());
			}
			return true;
		});
	}

	void station(const std::string& url, const std::string& title) {
		wanted.emplace_back();
		wanted.back().file = url;
		wanted.back().station = true;
		wanted.back().title = title;
	}

	void stations(const std::string& path) {
		std::vector<StationEntry> list;
		std::string error;
		if (!read_pls(path, list, &error)) {
			out.problems.emplace_back(path, error.empty() ? "the station file could not be read" : error);
			return;
		}
		if (list.empty()) out.problems.emplace_back(path, "names no station");
		for (const StationEntry& e : list) station(e.url, e.title);
	}

	void playlist(const std::string& path) {
		PlaylistFile list;
		std::string error;
		if (!read_m3u(path, list, &error)) {
			out.problems.emplace_back(path, error.empty() ? "the playlist could not be read" : error);
			return;
		}
		out.passed_over += (size_t)list.passed_over;
		for (const PlaylistFileEntry& e : list.entries) {
			if (is_stream_url(e.ref.path)) {
				station(e.ref.path, e.title);
				continue;
			}
			if (is_playlist_file(e.ref.path)) continue;       // lists of lists are not followed
			std::error_code ec;
			if (!fs::exists(e.ref.path, ec)) {
				out.problems.emplace_back(e.ref.path, "is not there");
				continue;
			}
			Wanted w;
			w.file = full_path(e.ref.path);
			w.whole = e.ref.subtrack < 0 && e.ref.from == 0 && e.ref.to == 0;
			w.part = e.ref;
			w.part.path = w.file;
			w.title = e.title;
			w.seconds = e.seconds;
			wanted.push_back(std::move(w));
		}
	}

	void sheet(const std::string& path) {
		CueSheet sheet;
		std::string error;
		if (!read_cue(path, sheet, &error)) {
			out.problems.emplace_back(path, error.empty() ? "the cue sheet could not be read" : error);
			return;
		}
		// The tracks of the sheet in its order. A file that is one track is that file, named by
		// its own tags; a file of several is the stretches the sheet says, whatever the library
		// or the file's reader make of that file (it may be known as one long track, from a
		// time before the sheet was there).
		std::unordered_map<std::string, int> tracks_in, missing;
		for (const CueTrack& t : sheet.tracks) ++tracks_in[t.file];
		std::unordered_map<std::string, int> next_in;
		for (const CueTrack& t : sheet.tracks) {
			std::error_code ec;
			if (!fs::is_regular_file(t.file, ec)) {
				if (missing[t.file]++ == 0) out.problems.emplace_back(t.file, "is not there");
				continue;
			}
			if (tracks_in[t.file] == 1) {
				file(full_path(t.file));
				continue;
			}
			Wanted w;
			w.file = full_path(t.file);
			w.whole = false;
			w.part.path = w.file;
			w.part.subtrack = next_in[t.file]++;
			w.part.from = t.from;
			w.part.to = t.to;
			w.title = !t.title.empty() ? t.title : "Track " + std::to_string(t.number > 0 ? t.number : w.part.subtrack + 1);
			w.artist = !t.performer.empty() ? t.performer : sheet.performer;
			w.album = sheet.title;
			wanted.push_back(std::move(w));
		}
	}

	void take(const std::string& given) {
		if (is_stream_url(given)) {
			station(given, {});
			return;
		}
		const std::string path = full_path(given);
		std::error_code ec;
		const fs::file_status status = fs::status(path, ec);
		if (ec || !fs::exists(status)) {
			out.problems.emplace_back(path, "is not there");
		} else if (fs::is_directory(status)) {
			folder(path);
		} else if (is_playlist_file(path)) {
			playlist(path);
		} else if (is_pls_file(path)) {
			stations(path);
		} else if (is_cue_file(path)) {
			sheet(path);
		} else if (is_audio_file(path) || is_video_file(path)) {
			file(path);               // a film named by itself: its sound (folders give music only)
		} else {
			++out.passed_over;
		}
	}
};

}  // namespace

OpenedPaths open_paths(Library* library, const std::vector<std::string>& paths, const OpenOptions& options) {
	OpenedPaths out;
	Collector collect{options, out, {}};
	for (const std::string& path : paths) {
		if (collect.cancelled()) break;
		collect.take(path);
	}
	const std::vector<Wanted>& wanted = collect.wanted;

	// What the library knows of each file, asked once per file.
	std::unordered_map<std::string, std::vector<TrackRow>> known;
	std::vector<std::string> to_read;
	std::unordered_map<std::string, size_t> read_at;
	for (const Wanted& w : wanted) {
		if (w.station || known.count(w.file) || read_at.count(w.file)) continue;
		std::vector<TrackRow> rows;
		if (library) {
			try {
				rows = library->file_tracks(w.file);
			} catch (const std::exception&) {
				rows.clear();                              // a library that cannot be asked is no reason not to play
			}
		}
		if (!rows.empty()) {
			known.emplace(w.file, std::move(rows));
		} else {
			read_at.emplace(w.file, to_read.size());
			to_read.push_back(w.file);
		}
	}

	std::vector<FileRecord> records(to_read.size());
	if (!to_read.empty() && !collect.cancelled()) {
		ProbePool::Options helpers;
		helpers.helper = options.helper;
		// One file needs one helper, not as many as the computer has processors.
		helpers.workers = options.workers ? options.workers : to_read.size() < 4 ? (unsigned)to_read.size() : 0;
		helpers.seconds_per_file = options.seconds_per_file;
		ProbePool pool(helpers);
		pool.run(to_read, [&](size_t at, FileRecord&& record) { records[at] = std::move(record); }, options.cancelled);
	}
	if (collect.cancelled()) {
		out.cancelled = true;
		return out;
	}

	std::unordered_map<std::string, bool> complained;
	for (const Wanted& w : wanted) {
		if (w.station) {
			out.items.push_back(station_item(w.file, w.title));
			continue;
		}
		if (const auto rows = known.find(w.file); rows != known.end()) {
			bool any = false;
			for (const TrackRow& t : rows->second) {
				const bool match = w.whole ? !t.alternate : is_part(t, w.part);
				if (!match) continue;
				out.items.push_back(queue_item(t));
				++out.in_library;
				any = true;
			}
			if (any) continue;
			if (w.whole) {
				// Every track of it is "the other form" of something: then that is what there is.
				for (const TrackRow& t : rows->second) {
					out.items.push_back(queue_item(t));
					++out.in_library;
				}
				continue;
			}
		} else if (const auto at = read_at.find(w.file); at != read_at.end()) {
			const FileRecord& record = records[at->second];
			if (record.tracks.empty()) {
				if (!complained[w.file]) out.problems.emplace_back(w.file, record.problem.empty() ? "nothing could be read from it" : record.problem);
				complained[w.file] = true;
				continue;
			}
			bool any = false;
			for (const TrackRecord& t : record.tracks) {
				const bool match = w.whole ? !t.alternate : is_part(t, w.part);
				if (!match) continue;
				out.items.push_back(item_of(w.file, t));
				any = true;
			}
			if (any) continue;
			if (w.whole) {
				for (const TrackRecord& t : record.tracks) out.items.push_back(item_of(w.file, t));
				continue;
			}
		}
		// A part of a file that neither the library nor the file's reader knows as a track (a
		// playlist that names a stretch of a file by its seconds): played as the list says.
		QueueItem q;
		q.ref = w.part;
		q.title = !w.title.empty() ? w.title : stem_of_file(w.file);
		q.artist = w.artist;
		q.album = w.album;
		q.seconds = w.part.to > w.part.from ? w.part.to - w.part.from : w.seconds;
		// A stretch that runs to the end of its file is as long as what is left of the file.
		if (q.seconds <= 0 && w.part.to <= 0) {
			double whole = 0;
			if (const auto rows = known.find(w.file); rows != known.end())
				for (const TrackRow& t : rows->second) whole = std::max(whole, t.to > 0 ? t.to : t.from + t.seconds);
			if (const auto at = read_at.find(w.file); at != read_at.end())
				for (const TrackRecord& t : records[at->second].tracks) whole = std::max(whole, t.to > 0 ? t.to : t.from + t.audio.seconds);
			q.seconds = std::max(0.0, whole - w.part.from);
		}
		out.items.push_back(std::move(q));
	}
	return out;
}

}  // namespace arietta
