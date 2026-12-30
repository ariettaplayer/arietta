// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/open_paths.h"

#include "engine/radio.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include "engine/cue.h"
#include "engine/m3u.h"
#include "library/guess.h"
#include "library/probe.h"
#include "library/bluray.h"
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
	bool one = false;                  // the file as one track, whatever other sheets make of it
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

// What of a file is wanted: of one that a sheet has as one track nothing but the file itself.
template <typename Track>
bool wants(const Wanted& w, const Track& t) {
	if (w.one) return t.subtrack < 0 && t.from <= 0 && t.to <= 0;
	return w.whole ? !t.alternate : is_part(t, w.part);
}

// The part a sheet names is as that sheet cuts it: what the library or another sheet has as this track may begin a sector or two off.
void cut_as(QueueItem& q, const Wanted& w) {
	q.ref.sheet = w.part.sheet;
	if (w.whole || w.part.sheet.empty()) return;
	q.ref.from = w.part.from;
	q.ref.to = w.part.to;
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
	std::unordered_set<std::string> left_out;          // of what is handed over: what the rest says already (all_at_once)
	std::unordered_set<std::string> sheets_named;      // by a playlist, taken once

	bool cancelled() const { return options.cancelled && options.cancelled(); }

	void file(const std::string& path, const std::string& sheet = {}) {
		Wanted w;
		w.file = path;
		w.part.sheet = sheet;
		wanted.push_back(std::move(w));
	}

	void folder(const std::string& path) {
		walk_folders(fs::path(path), {}, [&](const WalkedFolder& folder) {
			if (cancelled()) return false;
			for (const auto& clip : ordered_bluray_tracks(folder.dir)) file(clip);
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

	void playlist(const std::string& path) {
		PlaylistFile list;
		std::string error;
		if (!read_playlist(path, list, &error)) {
			out.problems.emplace_back(path, error.empty() ? "the playlist could not be read" : error);
			return;
		}
		if (list.entries.empty()) out.problems.emplace_back(path, "names nothing Arietta plays");
		out.passed_over += (size_t)list.passed_over;
		for (const PlaylistFileEntry& e : list.entries) {
			if (is_stream_url(e.ref.path)) {
				station(e.ref.path, e.title);
				continue;
			}
			if (is_playlist_file(e.ref.path)) continue;       // lists of lists are not followed
			if (is_cue_file(e.ref.path) && fs::exists(e.ref.path)) {
				// An album kept in one file, named by its sheet: its tracks, once.
				if (sheets_named.insert(full_path(e.ref.path)).second) sheet(full_path(e.ref.path));
				continue;
			}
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
			w.artist = e.artist;
			w.album = e.album;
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
				file(full_path(t.file), path);
				Wanted& w = wanted.back();
				w.one = true;
				w.title = t.title;
				w.artist = !t.performer.empty() ? t.performer : sheet.performer;
				w.album = sheet.title;
				continue;
			}
			Wanted w;
			w.file = full_path(t.file);
			w.whole = false;
			w.part.path = w.file;
			w.part.subtrack = next_in[t.file]++;
			w.part.from = t.from;
			w.part.to = t.to;
			w.part.sheet = path;
			w.title = !t.title.empty() ? t.title : "Track " + std::to_string(t.number > 0 ? t.number : w.part.subtrack + 1);
			w.artist = !t.performer.empty() ? t.performer : sheet.performer;
			w.album = sheet.title;
			wanted.push_back(std::move(w));
		}
	}

	// Everything in an album's folder may be handed over at once: a sheet or a playlist that names nothing but
	// music that comes along by itself is left out (each song was in the queue three times). Of a file that
	// a sheet cuts into tracks the sheet is what counts, and the file is left out.
	void all_at_once(const std::vector<std::string>& paths) {
		std::unordered_set<std::string> music;
		for (const std::string& given : paths)
			if (!is_stream_url(given) && is_audio_file(given)) music.insert(full_path(given));
		if (music.empty()) return;
		for (const std::string& given : paths) {
			if (is_stream_url(given)) continue;
			const std::string path = full_path(given);
			std::error_code ec;
			if (is_cue_file(path) && fs::is_regular_file(path, ec)) {
				CueSheet s;
				if (!read_cue(path, s)) continue;
				std::unordered_map<std::string, int> in;
				for (const CueTrack& t : s.tracks) ++in[full_path(t.file)];
				if (std::any_of(in.begin(), in.end(), [&](const auto& f) { return !music.count(f.first); })) continue;
				if (std::all_of(in.begin(), in.end(), [](const auto& f) { return f.second == 1; })) left_out.insert(path);
				else
					for (const auto& [file, tracks] : in) left_out.insert(file);
			}
		}
		for (const std::string& given : paths) {
			if (is_stream_url(given) || !is_playlist_file(given)) continue;
			const std::string path = full_path(given);
			PlaylistFile list;
			std::error_code ec;
			if (!fs::is_regular_file(path, ec) || !read_playlist(path, list) || list.entries.empty()) continue;
			if (std::all_of(list.entries.begin(), list.entries.end(), [&](const PlaylistFileEntry& e) {
				    return !is_stream_url(e.ref.path) && e.ref.subtrack < 0 && e.ref.from == 0 && e.ref.to == 0 && music.count(full_path(e.ref.path));
			    }))
				left_out.insert(path);
		}
	}

	void take(const std::string& given) {
		if (is_stream_url(given)) {
			station(given, {});
			return;
		}
		const std::string path = full_path(given);
		if (left_out.count(path)) return;
		std::error_code ec;
		const fs::file_status status = fs::status(path, ec);
		if (ec || !fs::exists(status)) {
			out.problems.emplace_back(path, "is not there");
		} else if (fs::is_directory(status)) {
			folder(path);
		} else if (is_playlist_file(path)) {
			playlist(path);                    // M3U, PLS, XSPF: files and stations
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
	Collector collect{options, out, {}, {}, {}};
	if (paths.size() > 1) collect.all_at_once(paths);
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
				if (!wants(w, t)) continue;
				out.items.push_back(queue_item(t));
				cut_as(out.items.back(), w);
				++out.in_library;
				any = true;
			}
			if (any) continue;
			if (w.whole && !w.one) {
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
				if (!wants(w, t)) continue;
				QueueItem q = item_of(w.file, t);
				cut_as(q, w);
				if (!w.whole && !w.part.sheet.empty()) {      // (cut so by another sheet as well: named as the one opened names it)
					q.title = w.title;
					if (!w.artist.empty()) q.artist = w.artist;
					if (!w.album.empty()) q.album = w.album;
				}
				out.items.push_back(std::move(q));
				any = true;
			}
			if (any) continue;
			if (w.whole && !w.one) {
				for (const TrackRecord& t : record.tracks) out.items.push_back(item_of(w.file, t));
				continue;
			}
		}
		// A part of a file that neither the library nor the file's reader knows as a track (a
		// playlist that names a stretch of a file by its seconds): played as the list says.
		QueueItem q;
		q.ref = w.part;
		if (w.one) q.ref.path = w.file;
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
