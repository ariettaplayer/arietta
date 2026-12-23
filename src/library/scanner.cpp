// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/scanner.h"

#ifdef __linux__
#include <sys/stat.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <thread>
#include <unordered_map>

#include "engine/game_music.h"
#include "engine/m3u.h"
#include "library/file_signature.h"
#include "library/playlist_file.h"
#include "library/probe.h"
#include "library/bluray.h"
#include "library/probe_pool.h"
#include "library/walk.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

struct Found {
	std::string path;                  // inside the root
	int64_t size = 0, mtime = 0;
};

// A file's size and time with one question to the system (std::filesystem asks one for each, and
// on a share a question is a journey over the network). The time is what std::filesystem gives,
// since libraries hold it.
bool size_and_time(const fs::directory_entry& entry, int64_t& size, int64_t& time) {
#ifdef __linux__
	struct stat st;
	if (::stat(entry.path().c_str(), &st) != 0) return false;
	size = (int64_t)st.st_size;
	const std::chrono::sys_time<std::chrono::nanoseconds> at{std::chrono::seconds(st.st_mtim.tv_sec) + std::chrono::nanoseconds(st.st_mtim.tv_nsec)};
	time = (int64_t)std::chrono::time_point_cast<fs::file_time_type::duration>(fs::file_time_type::clock::from_sys(at)).time_since_epoch().count();
	return true;
#else
	std::error_code e;
	size = (int64_t)entry.file_size(e);
	if (e) return false;
	time = (int64_t)entry.last_write_time(e).time_since_epoch().count();
	return !e;
#endif
}

// Every audio file under a folder (walk.h says which folders are gone into), and the images and
// playlist files beside them.
void list_files(const fs::path& root, const std::set<std::string>& other_roots, std::vector<Found>& out, std::vector<Library::FolderImage>& images,
                std::vector<Library::FolderImage>& documents, std::vector<FoundPlaylistFile>& playlists, std::vector<std::string>& unlisted, const std::function<bool(const std::string&)>& tick) {
	walk_folders(root, other_roots, [&](const WalkedFolder& folder) {
		if (!tick(folder.inside)) return false;
		const auto clips = bluray_tracks(folder.dir);
		const size_t first_here = out.size();
		uint64_t sheets = 0;               // the cue sheets of this folder, as a number that changes when one of them does
		std::map<std::string, uint64_t> lists;   // the same for the lists of a game's songs, by the name before the ending
		const size_t first_list = playlists.size();
		for (const fs::directory_entry& entry : folder.entries) {
			const std::string name = entry.path().filename().generic_string();
			std::error_code e;
			if (!entry.is_regular_file(e)) continue;
			if (is_audio_file(name) || clips.contains(name)) {
				Found f;
				f.path = folder.inside.empty() ? name : folder.inside + "/" + name;
				if (!size_and_time(entry, f.size, f.mtime)) continue;
				if (const auto clip = clips.find(name); clip != clips.end()) {
					const auto& t = clip->second;
					f.mtime ^= (std::stoll(t.playlist) << 16) | (t.number << 8) | t.total;
				}
				out.push_back(std::move(f));
			} else if (is_cue_file(name)) {
				int64_t size = -1, time = 0;
				size_and_time(entry, size, time);
				sheets += (uint64_t)size * 1000003u + (uint64_t)time + 1;
			} else if (is_playlist_file(name)) {
				int64_t size = 0, time = 0;
				if (!size_and_time(entry, size, time)) continue;
				if (name.size() > 4 && (name.ends_with(".m3u") || name.ends_with(".M3U"))) lists[name.substr(0, name.size() - 4)] = (uint64_t)size * 1000003u + (uint64_t)time + 1;
				playlists.push_back({folder.inside.empty() ? name : folder.inside + "/" + name, size, time});
			} else if (is_image_file(name)) {
				// Pictures that lie beside the music: an album's cover is chosen among them.
				int64_t size = 0, time = 0;
				if (size_and_time(entry, size, time)) images.push_back({folder.inside, name, size, time});
			} else if (name.size() > 4 && (name.ends_with(".pdf") || name.ends_with(".PDF") || name.ends_with(".Pdf"))) {
				// A booklet beside the music, opened only when the listener asks (Library::booklets_of).
				int64_t size = 0, time = 0;
				if (size_and_time(entry, size, time)) documents.push_back({folder.inside, name, size, time});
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
	std::string name;
	int64_t root = 0;
	std::string folder;                // inside its root
	std::string fingerprint;           // Library::fingerprint()
	std::string signature;             // file_signature(); empty for a file read before there were any
	bool was_missing = false;          // before this scan already
	bool claimed = false;              // found elsewhere
};

// A path the library does not know.
struct New {
	int64_t root = 0;
	Found file;
	std::string full;
	FileSignature signatures[kSignatureKind + 1];   // [kind], only where a gone file of its size has one of that kind
	Lost* moved = nullptr;             // the same bytes: moved, and read because it was written to since
	Lost* unread_alike = nullptr;      // see "Files read before" in scan()
	bool done = false;                 // moved without being read
};

}  // namespace

ScanResult scan(Library& library, const ScanOptions& options) {
	const auto started = std::chrono::steady_clock::now();
	const Library::Bulk bulk(library);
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
		Lost* moved = nullptr;
		Lost* unread_alike = nullptr;
	};
	std::vector<ToRead> to_read;
	std::vector<Lost> lost;
	std::vector<New> fresh;
	std::vector<int64_t> scanned_roots;
	struct FoundLists {
		std::string root_path;
		std::vector<FoundPlaylistFile> files;
		std::vector<std::string> unlisted;   // folders that could not be listed: the lists in them are kept as they are
	};
	std::map<int64_t, FoundLists> found_lists;   // by root

	// --- What is there -----------------------------------------------------------------------------
	for (const Library::Root& root : all_roots) {
		if (options.only_root && root.id != options.only_root) continue;
		std::error_code ec;
		if (!fs::is_directory(root.path, ec)) {
			result.skipped_roots.emplace_back(root.path, "the folder cannot be reached");
			continue;
		}
		std::vector<Found> found;
		std::vector<Library::FolderImage> images, documents;
		std::vector<FoundPlaylistFile> lists;
		std::set<std::string> others = root_paths;
		others.erase(root.path);
		bool go_on = true;
		std::vector<std::string> unlisted;
		list_files(root.path, others, found, images, documents, lists, unlisted, [&](const std::string& folder) {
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
		library.set_folder_documents(root.id, documents);
		found_lists[root.id] = {root.path, std::move(lists), unlisted};
		const std::string base = root.path == "/" ? std::string() : root.path;
		for (Found& f : found) {
			const auto it = known.find(f.path);
			if (it == known.end()) {
				fresh.push_back({root.id, f, base + "/" + f.path, {}, nullptr, nullptr, false});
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
			l.signature = k.signature;
			l.was_missing = k.missing;
			lost.push_back(std::move(l));
		}
	}
	// Files that went missing in folders not scanned this time can turn up in the scanned ones too.
	{
		std::set<int64_t> have;
		for (const Lost& l : lost) have.insert(l.id);
		for (const Library::MissingFile& m : library.missing_files())
			if (!have.count(m.id)) lost.push_back({m.id, m.size, m.mtime, m.name, m.root, m.folder, m.fingerprint, m.signature, true, false});
	}

	// --- Moved and renamed files ----------------------------------------------------------------------
	// A new path is taken for a file that went away only where nothing else in the whole scan could
	// be either of them: one gone file, one new path. Different recordings can share a size, a time
	// and a name like 01.flac, and a file taken for another keeps that one's names, rating, counts
	// and places in playlists. Three ways, each only for what the one before left:
	// - The same bytes (file_signature.h) and size, and the same time or name. Moved as it is, unread;
	//   a file with another time was written to since and is read too. Where the signature says
	//   little (mostly silence, or a kind that looked at one passage or two) it can tell two recordings apart
	//   and never that they are one: of a file with tags those decide, after reading; one without
	//   must have the same time and the same name.
	// - Files read before there were signatures that say nothing of their music (no tags): the same
	//   size and time and the same name or folder, once reading shows that the new path says nothing
	//   of its music either.
	// - After reading: the same fingerprint, what a file says of its music (in the reading below).
	if (!result.cancelled && !lost.empty() && !fresh.empty()) {
		std::map<int64_t, std::set<int>> sizes;      // which kinds of signature the gone files of a size have
		for (const Lost& l : lost)
			if (!l.signature.empty()) sizes[l.size].insert(signature_kind(l.signature));
		// Four at a time: on a share each piece is a question over the network.
		std::vector<New*> to_sign;
		for (New& n : fresh)
			if (sizes.count(n.file.size)) to_sign.push_back(&n);
		std::atomic<size_t> next{0};
		std::atomic<bool> stop{false};
		const size_t threads = std::min<size_t>(4, to_sign.size());
		std::atomic<size_t> working{threads};
		std::vector<std::thread> workers;
		for (size_t i = 0; i < threads; ++i)
			workers.emplace_back([&] {
				for (size_t k; !stop && (k = next++) < to_sign.size();)
					for (const int kind : sizes.at(to_sign[k]->file.size)) to_sign[k]->signatures[kind] = sign_file(to_sign[k]->full, kind);
				--working;
			});
		while (working > 0) {
			if (cancelled()) stop = true;
			if (const size_t at = std::min(next.load(), to_sign.size())) {
				progress.current = to_sign[at - 1]->full;
				report();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		for (std::thread& w : workers) w.join();
		if (stop) result.cancelled = true;
	}
	if (!result.cancelled && !lost.empty() && !fresh.empty()) {
		using Bytes = std::pair<int64_t, std::string>;
		std::map<Bytes, std::vector<Lost*>> gone;
		std::map<Bytes, std::vector<New*>> come;
		for (Lost& l : lost)
			if (!l.signature.empty()) gone[{l.size, l.signature}].push_back(&l);
		for (New& n : fresh)
			for (const FileSignature& signature : n.signatures)
				if (!signature.text.empty()) come[{n.file.size, signature.text}].push_back(&n);
		// A new path that is the bytes of two gone files, one with a signature of either kind, is
		// taken for neither.
		std::map<New*, int> fits;
		for (const auto& [bytes, news] : come)
			if (const auto old = gone.find(bytes); old != gone.end())
				for (New* n : news) fits[n] += (int)old->second.size();
		Library::Together change(library);
		for (const auto& [bytes, news] : come) {
			const auto old = gone.find(bytes);
			if (old == gone.end() || old->second.size() != 1 || news.size() != 1 || fits[news.front()] != 1) continue;
			Lost& l = *old->second.front();
			New& n = *news.front();
			const bool same_time = l.mtime == n.file.mtime, same_name = l.name == name_of(n.file.path);
			if (!same_time && !same_name) continue;
			if (!n.signatures[signature_kind(bytes.second)].strong) {
				// Only where neither says anything of its music, which reading the new one shows.
				if (same_time && same_name && l.fingerprint.empty()) n.unread_alike = &l;
				continue;
			}
			l.claimed = true;
			if (l.mtime != n.file.mtime) {
				n.moved = &l;
				continue;
			}
			library.move_file(l.id, n.root, n.file.path);
			++result.moved;
			n.done = true;
		}
		change.done();

		// Files read before: by size and time, and the same name or folder, one on either side.
		std::map<std::pair<int64_t, int64_t>, std::vector<Lost*>> by_stat;
		for (Lost& l : lost)
			if (!l.claimed && l.signature.empty() && l.fingerprint.empty()) by_stat[{l.size, l.mtime}].push_back(&l);
		std::map<Lost*, int> asked;
		std::vector<std::pair<New*, std::vector<Lost*>>> could;
		for (New& n : fresh) {
			if (n.done || n.moved || n.unread_alike) continue;
			const auto same = by_stat.find({n.file.size, n.file.mtime});
			if (same == by_stat.end()) continue;
			std::vector<Lost*> these;
			for (Lost* l : same->second)
				if (l->name == name_of(n.file.path) || (l->root == n.root && l->folder == folder_of(n.file.path))) these.push_back(l);
			for (Lost* l : these) ++asked[l];
			if (!these.empty()) could.emplace_back(&n, std::move(these));
		}
		for (auto& [n, these] : could)
			if (these.size() == 1 && asked[these.front()] == 1) n->unread_alike = these.front();
	}
	for (New& n : fresh)
		if (!n.done) to_read.push_back({n.root, n.file.path, n.full, n.file.size, n.file.mtime, true, n.moved, n.unread_alike});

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
		// What a file says of its music, among the gone files not found by their bytes. A fingerprint
		// two gone files share is no one's.
		std::unordered_map<std::string, Lost*> by_print;
		for (Lost& l : lost) {
			if (l.fingerprint.empty() || l.claimed) continue;
			auto [it, inserted] = by_print.emplace(l.fingerprint, &l);
			if (!inserted) it->second = nullptr;
		}
		size_t in_step = 0;
		auto step_began = std::chrono::steady_clock::now();
		// What the helpers have read waits here and goes into the library a hundred files at a time,
		// or a quarter of a second after the first of them came: the library is never held for
		// writing while a helper is waited for (a file can keep one busy for seconds_per_file), so
		// what the window writes meanwhile (a rating, a play) goes in at once.
		struct Read {
			size_t index;
			FileRecord record;
			Lost* move;
		};
		std::vector<Read> waiting;
		std::unordered_map<Lost*, Read> pending;
		auto first_waiting = std::chrono::steady_clock::now();
		const auto store_waiting = [&] {
			if (waiting.empty()) return;
			Library::Together change(library);
			for (auto& [index, record, move] : waiting) {
				const ToRead& t = to_read[index];
				if (move) {
					library.move_file(move->id, t.root, t.path);
					move->claimed = true;
				}
				library.store(t.root, t.path, record);
				if (!record.problem.empty()) result.unreadable.emplace_back(t.full, record.problem);
				if (move) ++result.moved;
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
		const auto enqueue = [&](Read&& item) {
			const auto now = std::chrono::steady_clock::now();
			if (waiting.empty()) first_waiting = now;
			waiting.push_back(std::move(item));
			if (waiting.size() >= 100 || options.step_seconds <= 0 || std::chrono::duration<double>(now - first_waiting).count() >= 0.25) store_waiting();
		};
		const bool complete = pool.run(paths, [&](size_t index, FileRecord&& record) {
			const ToRead& t = to_read[index];
			record.size = t.size;
			record.mtime = t.mtime;
			++progress.read;
			progress.current = t.full;
			report();
			if (t.moved) {
				enqueue({index, std::move(record), t.moved});
				return;
			}
			if (t.unread_alike && record.problem.empty() && Library::fingerprint(record).empty()) {
				enqueue({index, std::move(record), t.unread_alike});
				return;
			}
			// A second new copy can arrive in a later batch. Hold only possible moves
			// until all probes finish. On a tie, release both as new files and rule
			// out the same fingerprint for the rest of the scan.
			if (t.is_new && record.problem.empty() && !by_print.empty()) {
				const auto same = by_print.find(Library::fingerprint(record));
				if (same != by_print.end() && same->second) {
					Lost* old = same->second;
					const auto first = pending.find(old);
					if (first == pending.end()) {
						pending.emplace(old, Read{index, std::move(record), old});
						return;
					}
					same->second = nullptr;
					first->second.move = nullptr;
					enqueue(std::move(first->second));
					pending.erase(first);
				}
			}
			enqueue({index, std::move(record), nullptr});
		}, options.cancelled);
		store_waiting();
		result.cancelled = !complete || cancelled();
		if (!result.cancelled) {
			for (auto& [old, item] : pending) {
				if (cancelled()) {
					result.cancelled = true;
					break;
				}
				enqueue(std::move(item));
			}
			store_waiting();
			if (cancelled()) result.cancelled = true;
		}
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
