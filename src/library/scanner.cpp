// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/scanner.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

#include "engine/game_music.h"
#include "engine/m3u.h"
#include "library/playlist_file.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/walk.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

struct Found {
	std::string path;                  // inside the root
	int64_t size = 0, mtime = 0;
};

// Every audio file under a folder (walk.h says which folders are gone into), and the images and
// playlist files beside them.
void list_files(const fs::path& root, const std::set<std::string>& other_roots, std::vector<Found>& out, std::vector<Library::FolderImage>& images,
                std::vector<FoundPlaylistFile>& playlists, std::vector<std::string>& unlisted, const std::function<bool(const std::string&)>& tick) {
	walk_folders(root, other_roots, [&](const WalkedFolder& folder) {
		if (!tick(folder.inside)) return false;
		const size_t first_here = out.size();
		uint64_t sheets = 0;               // the cue sheets of this folder, as a number that changes when one of them does
		std::map<std::string, uint64_t> lists;   // the same for the lists of a game's songs, by the name before the ending
		const size_t first_list = playlists.size();
		for (const fs::directory_entry& entry : folder.entries) {
			const std::string name = entry.path().filename().generic_string();
			std::error_code e;
			if (!entry.is_regular_file(e)) continue;
			if (is_audio_file(name)) {
				Found f;
				f.path = folder.inside.empty() ? name : folder.inside + "/" + name;
				f.size = (int64_t)entry.file_size(e);
				if (e) continue;
				f.mtime = (int64_t)entry.last_write_time(e).time_since_epoch().count();
				if (e) continue;
				out.push_back(std::move(f));
			} else if (is_cue_file(name)) {
				const uint64_t size = (uint64_t)entry.file_size(e);
				const uint64_t time = e ? 0 : (uint64_t)entry.last_write_time(e).time_since_epoch().count();
				sheets += size * 1000003u + time + 1;
			} else if (is_playlist_file(name)) {
				const uint64_t size = (uint64_t)entry.file_size(e);
				if (e) continue;
				const uint64_t time = (uint64_t)entry.last_write_time(e).time_since_epoch().count();
				if (e) continue;
				if (name.size() > 4 && (name.ends_with(".m3u") || name.ends_with(".M3U"))) lists[name.substr(0, name.size() - 4)] = size * 1000003u + time + 1;
				playlists.push_back({folder.inside.empty() ? name : folder.inside + "/" + name, (int64_t)size, (int64_t)time});
			} else if (is_image_file(name)) {
				// Pictures that lie beside the music: an album's cover is chosen among them.
				const int64_t size = (int64_t)entry.file_size(e);
				if (e) continue;
				const int64_t time = (int64_t)entry.last_write_time(e).time_since_epoch().count();
				if (!e) images.push_back({folder.inside, name, size, time});
			}
		}
		// A cue sheet says which tracks an audio file beside it holds: when a sheet comes, goes or
		// changes, the audio files of its folder count as changed and are read again.
		if (sheets != 0)
			for (size_t i = first_here; i < out.size(); ++i) out[i].mtime = (int64_t)((uint64_t)out[i].mtime + sheets);
		// A list of a game's songs beside its file (game_music.h) says which songs it holds and what
		// they are called: the same, for that file alone.
		if (!lists.empty()) {
			std::set<std::string> of_games;    // such a list is no playlist: by the name before the ending
			for (size_t i = first_here; i < out.size(); ++i) {
				if (!is_game_music(out[i].path)) continue;
				const std::string name = out[i].path.substr(out[i].path.rfind('/') + 1);   // (npos + 1: from the beginning)
				const size_t dot = name.rfind('.');
				const auto list = lists.find(name.substr(0, dot));
				if (list == lists.end()) continue;
				out[i].mtime = (int64_t)((uint64_t)out[i].mtime + list->second);
				of_games.insert(list->first);
			}
			if (!of_games.empty())
				playlists.erase(std::remove_if(playlists.begin() + (ptrdiff_t)first_list, playlists.end(),
				                               [&](const FoundPlaylistFile& f) {
					                               const std::string name = f.path.substr(f.path.rfind('/') + 1);
					                               return name.size() > 4 && (name.ends_with(".m3u") || name.ends_with(".M3U")) && of_games.count(name.substr(0, name.size() - 4));
				                               }),
				                playlists.end());
		}
		return true;
	}, &unlisted);
}

std::string name_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string folder_of(const std::string& path) {
	const size_t slash = path.rfind('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// A file the library knows and that is not where it was.
struct Lost {
	int64_t id = 0, size = 0, mtime = 0;
	std::string name, fingerprint;
	int64_t root = 0;
	std::string folder;                // inside its root
	bool was_missing = false;          // before this scan already
	bool claimed = false;
};

}  // namespace

ScanResult scan(Library& library, const ScanOptions& options) {
	const auto started = std::chrono::steady_clock::now();
	ScanResult result;
	ScanProgress progress;
	const auto report = [&] {
		if (options.progress) options.progress(progress);
	};
	const auto cancelled = [&] { return options.cancelled && options.cancelled(); };

	const std::vector<Library::Root> all_roots = library.roots();
	std::set<std::string> root_paths;
	for (const Library::Root& r : all_roots) root_paths.insert(r.path);

	struct ToRead {
		int64_t root;
		std::string path;              // inside the root
		std::string full;
		int64_t size, mtime;
		bool is_new;
	};
	std::vector<ToRead> to_read;
	std::vector<Lost> lost;
	std::vector<int64_t> scanned_roots;
	struct FoundLists {
		std::string root_path;
		std::vector<FoundPlaylistFile> files;
		std::vector<std::string> unlisted;   // folders that could not be listed: the lists in them are kept as they are
	};
	std::map<int64_t, FoundLists> found_lists;   // by root
	struct NewFile {
		int64_t root;
		Found file;
		std::string full;
	};
	std::vector<NewFile> fresh;

	// --- What is there -----------------------------------------------------------------------------
	for (const Library::Root& root : all_roots) {
		if (options.only_root && root.id != options.only_root) continue;
		std::error_code ec;
		if (!fs::is_directory(root.path, ec)) {
			result.skipped_roots.emplace_back(root.path, "the folder cannot be reached");
			continue;
		}
		std::vector<Found> found;
		std::vector<Library::FolderImage> images;
		std::vector<FoundPlaylistFile> lists;
		std::set<std::string> others = root_paths;
		others.erase(root.path);
		bool go_on = true;
		std::vector<std::string> unlisted;
		list_files(root.path, others, found, images, lists, unlisted, [&](const std::string& folder) {
			progress.current = folder;
			progress.found = result.found + found.size();
			report();
			go_on = !cancelled();
			return go_on;
		});
		if (!go_on) {
			result.cancelled = true;
			break;
		}
		std::unordered_map<std::string, Library::KnownFile> known = library.known_files(root.id);
		size_t present = 0;
		for (const auto& [path, file] : known) present += !file.missing;
		if (found.empty() && present > 0) {
			// Most likely a drive that is not mounted. Marking thousands of files as missing is the
			// one thing not to do here.
			result.skipped_roots.emplace_back(root.path, "the folder is empty now, where the library knows " + std::to_string(present) + " files: left as it is");
			continue;
		}
		result.found += found.size();
		scanned_roots.push_back(root.id);
		library.set_folder_images(root.id, images);
		found_lists[root.id] = {root.path, std::move(lists), unlisted};
		const std::string base = root.path == "/" ? std::string() : root.path;
		for (Found& f : found) {
			const auto it = known.find(f.path);
			if (it == known.end()) {
				fresh.push_back({root.id, f, base + "/" + f.path});
				continue;
			}
			const Library::KnownFile& k = it->second;
			if (k.size == f.size && k.mtime == f.mtime) {
				if (k.missing) {
					library.mark_present(k.id);
					++result.back;
				} else {
					++result.unchanged;
				}
			} else {
				to_read.push_back({root.id, f.path, base + "/" + f.path, f.size, f.mtime, false});
			}
			known.erase(it);
		}
		// What is left was not found. In a folder that could not be listed it may still be there: left
		// as it is, and the folder named (one in which the library knows nothing, such as a disk's
		// lost+found, is no news).
		std::set<std::string> holding;
		for (auto it = known.begin(); it != known.end();) {
			const auto in = std::find_if(unlisted.begin(), unlisted.end(), [&](const std::string& folder) { return lies_within(it->first, folder); });
			if (in == unlisted.end()) {
				++it;
				continue;
			}
			holding.insert(*in);
			it = known.erase(it);
		}
		for (const std::string& folder : holding) result.unlisted.push_back(folder.empty() ? root.path : base + "/" + folder);
		for (const auto& [path, k] : known) {
			Lost l;
			l.id = k.id;
			l.size = k.size;
			l.mtime = k.mtime;
			l.name = name_of(path);
			l.root = root.id;
			l.folder = folder_of(path);
			l.fingerprint = k.fingerprint;
			l.was_missing = k.missing;
			lost.push_back(std::move(l));
		}
	}
	// Files that went missing in folders not scanned this time can turn up in the scanned ones too.
	{
		std::set<int64_t> have;
		for (const Lost& l : lost) have.insert(l.id);
		for (const Library::MissingFile& m : library.missing_files())
			if (!have.count(m.id)) lost.push_back({m.id, m.size, m.mtime, m.name, m.fingerprint, m.root, m.folder, true, false});
	}

	// --- Moved and renamed files: by size and time ----------------------------------------------------
	// Size and time alone take a file for one that went away only where its name or its folder is
	// the same: two different files can agree in both (tracks of silence cut alike, files copied in
	// one second to a drive that keeps times to the second), and a file taken for another keeps that
	// one's names, rating and counts and is not read. A file moved and renamed at once is read, and
	// found again by what it says about its music (below).
	if (!result.cancelled) {
		std::map<std::pair<int64_t, int64_t>, std::vector<Lost*>> by_stat;
		for (Lost& l : lost) by_stat[{l.size, l.mtime}].push_back(&l);
		Library::Together change(library);
		for (NewFile& n : fresh) {
			const auto candidates = by_stat.find({n.file.size, n.file.mtime});
			Lost* match = nullptr;
			if (candidates != by_stat.end()) {
				// One candidate, or among several the one of the same name.
				std::vector<Lost*> open;
				const std::string name = name_of(n.file.path), folder = folder_of(n.file.path);
				for (Lost* l : candidates->second)
					if (!l->claimed && (l->name == name || (l->root == n.root && l->folder == folder))) open.push_back(l);
				if (open.size() == 1) match = open[0];
				else
					for (Lost* l : open)
						if (l->name == name) {
							match = match ? nullptr : l;
							if (!match) break;
						}
			}
			if (match) {
				match->claimed = true;
				library.move_file(match->id, n.root, n.file.path);
				++result.moved;
			} else {
				to_read.push_back({n.root, n.file.path, n.full, n.file.size, n.file.mtime, true});
			}
		}
		change.done();
	}

	// --- Reading ------------------------------------------------------------------------------------
	if (!result.cancelled && !to_read.empty()) {
		progress.stage = ScanProgress::Stage::Reading;
		progress.found = result.found;
		progress.to_read = to_read.size();
		progress.current.clear();
		report();
		ProbePool::Options pool_options;
		pool_options.helper = options.helper;
		pool_options.workers = options.workers;
		pool_options.seconds_per_file = options.seconds_per_file;
		ProbePool pool(pool_options);
		result.isolated = pool.isolated();
		std::vector<std::string> paths;
		paths.reserve(to_read.size());
		for (const ToRead& t : to_read) paths.push_back(t.full);
		std::unordered_map<std::string, std::vector<Lost*>> by_print;
		for (Lost& l : lost)
			if (!l.fingerprint.empty()) by_print[l.fingerprint].push_back(&l);
		size_t in_step = 0;
		auto step_began = std::chrono::steady_clock::now();
		// What the helpers have read waits here and goes into the library a hundred files at a time,
		// or a quarter of a second after the first of them came: the library is never held for
		// writing while a helper is waited for (a file can keep one busy for seconds_per_file), so
		// what the window writes meanwhile (a rating, a play) goes in at once.
		std::vector<std::pair<size_t, FileRecord>> waiting;
		auto first_waiting = std::chrono::steady_clock::now();
		const auto store_waiting = [&] {
			if (waiting.empty()) return;
			Library::Together change(library);
			for (auto& [index, record] : waiting) {
				const ToRead& t = to_read[index];
				bool moved = false;
				if (t.is_new && record.problem.empty()) {
					// Tagged anew and renamed in one go: the same music as a file that is gone.
					const auto same = by_print.find(Library::fingerprint(record));
					if (same != by_print.end()) {
						std::vector<Lost*> open;
						for (Lost* l : same->second)
							if (!l->claimed) open.push_back(l);
						if (open.size() == 1) {
							open[0]->claimed = true;
							library.move_file(open[0]->id, t.root, t.path);
							moved = true;
						}
					}
				}
				library.store(t.root, t.path, record);
				if (!record.problem.empty()) result.unreadable.emplace_back(t.full, record.problem);
				if (moved) ++result.moved;
				else if (t.is_new) ++result.added;
				else ++result.changed;
			}
			in_step += waiting.size();
			waiting.clear();
			// In steps, so that an interrupted scan keeps what it has and a long one has something to show.
			const bool step = in_step >= 500 || std::chrono::duration<double>(std::chrono::steady_clock::now() - step_began).count() >= options.step_seconds;
			if (step) {
				const std::vector<int64_t> albums = library.finish_changes(-1);
				if (!albums.empty()) library.refresh_covers(&albums);
			}
			change.done();
			if (step) {
				if (options.step) options.step();
				in_step = 0;
				step_began = std::chrono::steady_clock::now();
			}
		};
		const bool complete = pool.run(paths, [&](size_t index, FileRecord&& record) {
			const ToRead& t = to_read[index];
			record.size = t.size;
			record.mtime = t.mtime;
			++progress.read;
			progress.current = t.full;
			report();
			const auto now = std::chrono::steady_clock::now();
			if (waiting.empty()) first_waiting = now;
			waiting.emplace_back(index, std::move(record));
			if (waiting.size() >= 100 || options.step_seconds <= 0 || std::chrono::duration<double>(now - first_waiting).count() >= 0.25) store_waiting();
		}, options.cancelled);
		store_waiting();
		if (!complete) result.cancelled = true;
	}

	// --- What is gone --------------------------------------------------------------------------------
	progress.stage = ScanProgress::Stage::Finishing;
	report();
	Library::Together change(library);
	if (!result.cancelled) {
		// Only now: a file that was found elsewhere is not missing.
		for (const Lost& l : lost)
			if (!l.claimed && !l.was_missing) {
				library.mark_missing(l.id);
				++result.missing;
			}
		for (const int64_t root : scanned_roots) library.scanned(root);
		// Playlists in the folders, now that the tracks they name are known.
		for (const auto& [root, lists] : found_lists) keep_found_playlists(library, root, lists.root_path, lists.files, lists.unlisted);
	}
	// A scan that has not looked everywhere forgets nothing, also what has been missing for long.
	if (result.cancelled || !result.unlisted.empty()) library.finish_changes(-1);
	else library.finish_changes();
	if (!scanned_roots.empty()) library.refresh_covers();
	change.done();
	result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	return result;
}

}  // namespace arietta
