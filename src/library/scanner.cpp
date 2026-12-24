// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/scanner.h"

#ifdef __linux__
#include <sys/stat.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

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

constexpr int64_t kForgetAfter = 30 * 86400;   // s: a file that is gone stays known for this long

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
                std::vector<Library::FolderImage>& documents, std::vector<FoundPlaylistFile>& playlists, std::vector<std::string>& unlisted, std::vector<std::string>& nameless,
                const std::function<bool(const std::string&)>& tick) {
	walk_folders(root, other_roots, [&](const WalkedFolder& folder) {
		if (!tick(folder.inside)) return false;
		for (const auto& [name, is_folder] : folder.nameless)
			if (is_folder || is_audio_file(name)) nameless.push_back(folder.inside.empty() ? name : folder.inside + "/" + name);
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

// A folder that is not there, cannot be listed, or is empty (a disk's mount point without its disk).
bool holds_nothing(const std::string& folder) {
	std::error_code ec;
	const fs::directory_iterator first(folder, ec);
	return ec || first == fs::directory_iterator();
}

bool can_be_opened(const std::string& path) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	const bool reads = std::fgetc(f) != EOF || !std::ferror(f);      // (a file of nothing can be opened)
	std::fclose(f);
	return reads;
}

// Whether files that are gone from a folder may be away and not deleted: the folder, or the nearest one above
// it that is still there, is empty altogether, as the place is where a disk is mounted inside a library folder.
class Away {
public:
	bool operator()(const std::string& root, const std::string& folder) {
		const std::string here = folder.empty() ? root : (root == "/" ? std::string() : root) + "/" + folder;
		const auto [at, unknown] = known_.emplace(here, true);
		if (!unknown) return at->second;
		std::error_code ec;
		const fs::file_type is = fs::status(here, ec).type();
		if (is == fs::file_type::directory) at->second = holds_nothing(here);
		else if (is != fs::file_type::none && !folder.empty()) at->second = (*this)(root, folder_of(folder));
		// (Else the library folder itself is away, or nobody can say.)
		return at->second;
	}

private:
	std::map<std::string, bool> known_;    // by the whole path
};

// A file the library knows and that is not where it was.
struct Lost {
	int64_t id = 0, size = 0, mtime = 0;
	std::string name;
	int64_t root = 0;
	std::string folder;                // inside its root
	std::string fingerprint;           // Library::fingerprint()
	std::string signature;             // file_signature(); empty for a file read before there were any
	int64_t came = 0, added = 0;       // as Library::KnownFile
	bool again = false;                // to be read again wherever it is
	bool was_missing = false;          // before this scan already
	bool claimed = false;              // found elsewhere
	int64_t rather = 0;                // the gone file of the same bytes that was taken for the only new one
};

// Whether a file came by a later scan than another: then it can be a copy of it, where two that came
// together are two. (Of two from before scans were counted only the time says it, and one long scan can take hours.)
template <class A, class B>
bool came_later(const A& file, const B& than) {
	return file.came > than.came || (file.came == 0 && than.came == 0 && file.added - than.added >= 86400);
}

// How many of the last parts of their paths two files share, the file's name first.
int shared_end(const std::string& a, const std::string& b) {
	int parts = 0;
	for (size_t at = 1;; ++at) {
		const bool end_a = at > a.size(), end_b = at > b.size();
		if (end_a || end_b) return parts + ((end_a || a[a.size() - at] == '/') && (end_b || b[b.size() - at] == '/'));
		if (a[a.size() - at] != b[b.size() - at]) return parts;
		parts += a[a.size() - at] == '/';
	}
}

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

// Many files' changes, a few hundred at a time or as many as a twentieth of a second allows, with a moment between in
// which whoever waits for the library (the window, with a rating or a play) gets it.
class Turns {
public:
	Turns(Library& library, std::function<void()> between) : library_(library), between_(std::move(between)) {}
	void next() {
		const auto now = std::chrono::steady_clock::now();
		if (change_ && ++count_ < 250 && now - began_ < std::chrono::milliseconds(50)) return;
		done();
		if (now - rested_ >= std::chrono::milliseconds(50)) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			rested_ = std::chrono::steady_clock::now();
		}
		change_.emplace(library_);
		began_ = std::chrono::steady_clock::now();
		count_ = 0;
	}
	void done() {
		if (!change_) return;
		change_->done();
		change_.reset();
		between_();
	}

private:
	Library& library_;
	std::function<void()> between_;
	std::optional<Library::Together> change_;
	std::chrono::steady_clock::time_point began_, rested_ = std::chrono::steady_clock::now();
	int count_ = 0;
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

	library.begin_scan();
	const std::vector<Library::Root> all_roots = library.roots();
	std::set<std::string> root_paths;
	std::map<int64_t, std::string> path_of;
	for (const Library::Root& r : all_roots) {
		root_paths.insert(r.path);
		path_of[r.id] = r.path;
	}

	struct ToRead {
		int64_t root;
		std::string path;              // inside the root
		std::string full;
		int64_t size, mtime;
		bool is_new;
		Lost* moved = nullptr;
		Lost* unread_alike = nullptr;
		size_t* counted = nullptr;     // the number of the result it is in already
		bool answered = false;
	};
	std::vector<ToRead> to_read;
	std::vector<Lost> lost;
	std::vector<New> fresh;
	std::vector<int64_t> scanned_roots;
	std::unordered_set<int64_t> back;      // files that are back
	std::unordered_map<int64_t, bool> elsewhere;   // those that are at a new path, and whether they had been gone before this scan
	std::set<int64_t> gone_roots;          // library folders that went while their files were read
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
		std::vector<std::string> unlisted, nameless;
		list_files(root.path, others, found, images, documents, lists, unlisted, nameless, [&](const std::string& folder) {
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
		for (const std::string& name : nameless) result.nameless.push_back((root.path == "/" ? std::string() : root.path) + "/" + name);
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
			if (k.size == f.size && k.mtime == f.mtime && !k.again) {
				if (k.missing) {
					library.mark_present(k.id);
					back.insert(k.id);
					++result.back;
				} else {
					if (k.shut) library.mark_as_it_was(k.id);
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
			l.came = k.came;
			l.added = k.added;
			l.again = k.again;
			l.was_missing = k.missing;
			lost.push_back(std::move(l));
		}
	}
	// Files that went missing in folders not scanned this time can turn up in the scanned ones too.
	{
		std::set<int64_t> have;
		for (const Lost& l : lost) have.insert(l.id);
		for (const Library::MissingFile& m : library.missing_files())
			if (!have.count(m.id)) lost.push_back({m.id, m.size, m.mtime, m.name, m.root, m.folder, m.fingerprint, m.signature, m.came, m.added, m.again, true});
	}

	// Four at a time: on a share each piece is a question over the network.
	struct ToSign {
		const std::string* full;
		int kind;
		FileSignature* signature;
	};
	const auto sign = [&](std::vector<ToSign>& to_sign) {
		std::atomic<size_t> next{0};
		std::atomic<bool> stop{false};
		const size_t threads = std::min<size_t>(4, to_sign.size());
		std::atomic<size_t> working{threads};
		std::vector<std::thread> workers;
		for (size_t i = 0; i < threads; ++i)
			workers.emplace_back([&] {
				for (size_t k; !stop && (k = next++) < to_sign.size();) *to_sign[k].signature = sign_file(*to_sign[k].full, to_sign[k].kind);
				--working;
			});
		while (working > 0) {
			if (cancelled()) stop = true;
			if (const size_t at = std::min(next.load(), to_sign.size())) {
				progress.current = *to_sign[at - 1].full;
				report();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		for (std::thread& w : workers) w.join();
		if (stop) result.cancelled = true;
	};

	// --- Moved and renamed files ----------------------------------------------------------------------
	// A new path is taken for a file that went away only where nothing else in the whole scan could
	// be it. Different recordings can share a size, a time and a name like 01.flac, and a file taken
	// for another keeps that one's names, rating, counts and places in playlists. Three ways, each
	// only for what the one before left:
	// - The same bytes (file_signature.h), and the same time or name. Moved as it is, unread;
	//   a file with another time was written to since and is read too, and so is one whose names
	//   come from where it lies (guess.h), where they are others there. Where the signature says
	//   little (mostly silence, or a kind that looked at one passage or two) it can tell two recordings apart
	//   and never that they are one: of a file with tags those decide, after reading; one without
	//   must have the same time and the same name.
	// - Files read before there were signatures that say nothing of their music (no tags): the same
	//   size and time and the same name or folder, once reading shows that the new path says nothing
	//   of its music either.
	// - After reading: the same fingerprint, what a file says of its music (in the reading below).
	// Of two new paths that could be one gone file neither is it. The other way round, several gone files of
	// the same bytes are one recording, and what is known of it must not be lost for there being two: one of
	// them is chosen (the_one), and what was said of the others goes to it (find_later below). Several
	// on both sides (duplicates under a folder that was renamed) are told by the ends of their paths.
	Away away;
	const auto whole = [&](int64_t root, const std::string& inside) {
		const std::string& at = path_of.at(root);
		return (at == "/" ? std::string() : at) + "/" + inside;
	};
	const auto place_of = [](const Lost& l) { return l.folder.empty() ? l.name : l.folder + "/" + l.name; };
	// Which of the gone files that could be at `path` is more likely to be: one that was still there at the
	// last scan before one that had gone already, one that was deleted or moved before one that may only
	// be away with its disk, then the one whose path ends more alike. Less is likelier.
	const auto distance = [&](const Lost& l, const std::string& path) { return (l.was_missing ? 2000 : 0) + (away(path_of.at(l.root), l.folder) ? 1000 : 0) - std::min(shared_end(place_of(l), path), 999); };
	// And of those as likely as each other: the copy that came last, which the listener went on with; of
	// two that came together the one they said something of.
	const auto rather = [&](const Lost& a, const Lost& b) {
		if (came_later(a, b) || came_later(b, a)) return came_later(a, b);
		return library.said_something(a.id) && !library.said_something(b.id);
	};
	const auto the_one = [&](const std::vector<Lost*>& these, const std::string& path) {
		Lost* one = nullptr;
		int nearest = INT_MAX;
		for (Lost* l : these) {
			const int far = these.size() == 1 ? 0 : distance(*l, path);
			if (one && (far > nearest || (far == nearest && !rather(*l, *one)))) continue;
			one = l;
			nearest = far;
		}
		return one;
	};
	// Several gone files and several new ones of the same music: those that lie most alike belong together.
	struct Pair {
		int far;
		Lost* gone;
		size_t come;                   // which of the new ones
	};
	const auto pair_up = [](std::vector<Pair>& pairs) {
		std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.far < b.far; });
		std::set<Lost*> gone;
		std::set<size_t> come;
		std::erase_if(pairs, [&](const Pair& p) {
			if (gone.count(p.gone) || come.count(p.come)) return true;
			gone.insert(p.gone);
			come.insert(p.come);
			return false;
		});
	};
	// One new file, and the likeliest of several gone ones is taken for it: which of those that went
	// together it was nobody can say, and what is known of the others goes to it too.
	const auto rather_this = [](const std::vector<Lost*>& these, const Lost& one) {
		for (Lost* l : these)
			if (l != &one && l->was_missing == one.was_missing) l->rather = one.id;
	};
	if (!result.cancelled && !lost.empty() && !fresh.empty()) {
		std::map<int64_t, std::set<int>> sizes;      // which kinds of signature the gone files of a size have
		for (const Lost& l : lost)
			if (!l.signature.empty()) sizes[l.size].insert(signature_kind(l.signature));
		std::vector<ToSign> to_sign;
		for (New& n : fresh)
			if (const auto kinds = sizes.find(n.file.size); kinds != sizes.end())
				for (const int kind : kinds->second) to_sign.push_back({&n.full, kind, &n.signatures[kind]});
		sign(to_sign);
	}
	if (!result.cancelled && !lost.empty() && !fresh.empty()) {
		std::unordered_map<std::string_view, std::vector<Lost*>> gone;
		std::unordered_map<std::string_view, std::vector<New*>> come;
		for (Lost& l : lost)
			if (!l.signature.empty()) gone[l.signature].push_back(&l);
		for (New& n : fresh)
			for (const FileSignature& signature : n.signatures)
				if (!signature.text.empty() && gone.count(signature.text)) come[signature.text].push_back(&n);
		Turns turns(library, report);
		const auto take = [&](Lost& l, New& n) {
			l.claimed = true;
			if (l.mtime != n.file.mtime || l.again || library.called_otherwise_at(l.id, n.file.path)) {
				n.moved = &l;
				return;
			}
			turns.next();
			library.move_file(l.id, n.root, n.file.path);
			elsewhere[l.id] = l.was_missing;
			++result.moved;
			n.done = true;
		};
		for (New& first : fresh) {
			if (cancelled()) {
				result.cancelled = true;
				break;
			}
			if (first.done || first.moved || first.unread_alike) continue;
			// The gone files it could be, by signatures of any kind, and the new ones that could be the same.
			// (Of a hundred files of the same bytes, silence or a test tone, nobody asks which is which.)
			std::vector<Lost*> old;
			std::vector<New*> news;
			bool many = false;
			for (const FileSignature& signature : first.signatures) {
				if (signature.text.empty()) continue;
				const auto these = gone.find(signature.text);
				if (these == gone.end()) continue;
				const std::vector<New*>& those = come.at(signature.text);
				many = many || these->second.size() > 100 || those.size() > 100;
				if (many) break;
				old.insert(old.end(), these->second.begin(), these->second.end());
				for (New* n : those)
					if (std::find(news.begin(), news.end(), n) == news.end()) news.push_back(n);
			}
			if (many || old.empty()) continue;
			const auto fits = [&](const Lost& l, const New& n, bool strong) {
				const FileSignature& signature = n.signatures[signature_kind(l.signature)];
				return signature.text == l.signature && signature.strong == strong && (l.mtime == n.file.mtime || l.name == name_of(n.file.path));
			};
			if (old.size() == 1 && news.size() == 1 && fits(*old[0], first, false)) {
				// Only where neither says anything of its music, which reading the new one shows.
				if (old[0]->mtime == first.file.mtime && old[0]->name == name_of(first.file.path) && old[0]->fingerprint.empty()) first.unread_alike = old[0];
				continue;
			}
			const std::vector<Lost*> alike = old;
			std::erase_if(old, [&](const Lost* l) { return l->claimed || !std::any_of(news.begin(), news.end(), [&](const New* n) { return fits(*l, *n, true); }); });
			// (One of the new ones may have its name and the other not: both can still be it.)
			if (old.empty() || (old.size() == 1 && news.size() > 1)) continue;
			std::erase_if(news, [&](const New* n) { return n->done || n->moved || !std::any_of(old.begin(), old.end(), [&](const Lost* l) { return fits(*l, *n, true); }); });
			// (The same sound on an album and on a collection, say: reading tells which is which.)
			if (std::any_of(old.begin(), old.end(), [&](const Lost* l) { return l->fingerprint != old[0]->fingerprint; })) continue;
			if (news.size() == 1) {
				Lost* one = the_one(old, news[0]->file.path);
				take(*one, *news[0]);
				rather_this(alike, *one);
				continue;
			}
			std::vector<Pair> pairs;
			for (Lost* l : old)
				for (size_t n = 0; n < news.size(); ++n)
					if (fits(*l, *news[n], true)) pairs.push_back({distance(*l, news[n]->file.path), l, n});
			pair_up(pairs);
			for (const Pair& p : pairs) take(*p.gone, *news[p.come]);
		}
		turns.done();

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

	// - A move to another disk is a copy and then a delete, and a scan in between (the watch asks for
	//   one) took the copy in as a file of its own. So a gone file that is at no new path is looked for
	//   among the files that came by a later scan as well, and what is known of it goes to that one:
	//   by its bytes; and, once everything is read, by what it says of its music, since a tagger may
	//   have written into the copy. Only where nothing else could be it: of two copies that stay
	//   neither is the one that went. Not while it may be away with its disk (Away): it is kept then, and itself when
	//   it is back. Several gone files can have been copied into one.
	// What the library holds of the files decides, and a file is opened only where that one look
	// may be the last step: what can never be joined is met again at every scan.
	const auto find_later = [&](bool everything_read) {
		std::vector<Lost*> gone;
		std::unordered_set<int64_t> not_there;       // (they are marked as missing at the end)
		std::unordered_set<int64_t> sizes;
		std::unordered_set<std::string> prints;
		// A fingerprint that says whose and which album's song it is. ("Track 01" of a disc nobody named is on every
		// such disc, and here it is compared with all that came since.)
		const auto says_enough = [](const std::string& print) {
			if (print.starts_with("mb:")) return true;
			size_t from = 2;
			for (int part = 0; part < (print.starts_with("t:") ? 3 : 2); ++part) {
				const size_t to = print.find('|', from);
				if (to == std::string::npos || to == from) return false;
				from = to + 1;
			}
			return true;
		};
		for (Lost& l : lost) {
			if (l.claimed || gone_roots.count(l.root)) continue;
			gone.push_back(&l);
			not_there.insert(l.id);
			sizes.insert(l.size);
			if (everything_read && says_enough(l.fingerprint)) prints.insert(l.fingerprint);
		}
		if (gone.empty()) return;
		using There = Library::FileThere;
		const std::vector<There> there = library.files_like(sizes, prints);
		if (there.empty()) return;
		// Before the reading: what changed since the last scan is not what the library knows of it, and a
		// new path that could be a gone file is looked at first.
		std::unordered_set<std::string> not_yet;
		std::unordered_set<std::string_view> new_bytes;
		std::unordered_set<const Lost*> new_too;
		if (!everything_read) {
			for (const ToRead& t : to_read) not_yet.insert(t.full);
			for (const New& n : fresh) {
				if (n.moved) not_there.insert(n.moved->id);       // (moved once it is read)
				if (n.done || n.moved) continue;
				if (n.unread_alike) new_too.insert(n.unread_alike);
				for (const FileSignature& signature : n.signatures)
					if (!signature.text.empty()) new_bytes.insert(signature.text);
			}
		}
		std::unordered_map<std::string_view, std::vector<const There*>> of_bytes, of_print;
		std::map<std::pair<int64_t, std::string_view>, std::vector<const There*>> of_name;    // of a size, by name and by time
		std::map<std::pair<int64_t, int64_t>, std::vector<const There*>> of_time;
		for (const There& f : there) {
			if (not_there.count(f.id) || (!not_yet.empty() && not_yet.count(whole(f.root, f.inside)))) continue;
			of_name[{f.size, f.name}].push_back(&f);
			of_time[{f.size, f.mtime}].push_back(&f);
			if (f.unread) continue;
			if (!f.signature.empty()) of_bytes[f.signature].push_back(&f);
			if (!f.fingerprint.empty()) of_print[f.fingerprint].push_back(&f);
		}
		struct Could {
			Lost* gone;
			const There* there;
			std::string path;
			FileSignature signature{};
		};
		std::vector<Could> to_look_at;
		std::unordered_map<const Lost*, std::vector<const There*>> where;
		std::unordered_set<const Lost*> several;
		const auto later = [&](const There& f, const Lost& l) {
			const auto moved = elsewhere.find(f.id);
			return l.rather == f.id || back.count(f.id) || (moved != elsewhere.end() && moved->second) || came_later(f, l);
		};
		const auto may_go_to = [&](const Lost& l, const There& f) { return !away(path_of.at(l.root), l.folder) && !library.said_otherwise(l.id, f.id); };
		for (Lost* l : gone) {
			if (new_too.count(l) || (!l->signature.empty() && new_bytes.count(l->signature))) {
				several.insert(l);
				continue;
			}
			const auto same_print = [&](const There* f) { return !l->fingerprint.empty() && l->fingerprint == f->fingerprint; };
			const auto same_time = [&](const There* f) { return l->mtime == f->mtime; };
			const auto same_name = [&](const There* f) { return l->name == f->name; };
			std::vector<const There*> same;
			const auto known = l->signature.empty() ? of_bytes.end() : of_bytes.find(l->signature);
			if (known != of_bytes.end())
				for (const There* f : known->second)
					if (later(*f, *l) && (same_time(f) || same_name(f) || same_print(f))) same.push_back(f);
			// (Tracks of one album can sound the same and be called differently.)
			if (std::any_of(same.begin(), same.end(), same_print)) std::erase_if(same, [&](const There* f) { return !same_print(f); });
			if (same.size() > 1) {
				several.insert(l);
				continue;
			}
			if (same.size() == 1) {
				// Its bytes say enough, or what both say of their music does, or, where neither says
				// anything, the same time and name.
				const There* f = same.front();
				if (same_print(f) || (l->fingerprint.empty() && f->fingerprint.empty() && same_time(f) && same_name(f))) where[l].push_back(f);
				else if (may_go_to(*l, *f)) to_look_at.push_back({l, f, whole(f->root, f->inside)});
				continue;
			}
			// Those of which the library holds no signature to compare with this one.
			// (By a signature that looked at one passage or two it takes more than that.)
			const bool says_little = !l->signature.empty() && signature_kind(l->signature) != 1 && signature_kind(l->signature) != kSignatureKind;
			const auto unlike = [&](const There* f) {
				if (!later(*f, *l)) return;
				const bool silent = l->fingerprint.empty() && f->fingerprint.empty() && !f->unread && same_time(f) && same_name(f);
				if (l->signature.empty() || (says_little && !silent)) {
					if (silent) where[l].push_back(f);
				} else if ((f->unread || f->signature.empty() || signature_kind(f->signature) != signature_kind(l->signature)) && may_go_to(*l, *f)) {
					to_look_at.push_back({l, f, whole(f->root, f->inside)});
				}
			};
			if (const auto named = of_name.find({l->size, l->name}); named != of_name.end())
				for (const There* f : named->second) unlike(f);
			if (const auto timed = of_time.find({l->size, l->mtime}); timed != of_time.end())
				for (const There* f : timed->second)
					if (!same_name(f)) unlike(f);
		}
		std::vector<ToSign> to_sign;
		for (Could& c : to_look_at) to_sign.push_back({&c.path, signature_kind(c.gone->signature), &c.signature});
		sign(to_sign);
		if (result.cancelled) return;
		for (const Could& c : to_look_at) {
			if (c.signature.text != c.gone->signature) continue;
			const bool silent = c.gone->fingerprint.empty() && c.there->fingerprint.empty() && c.gone->mtime == c.there->mtime && c.gone->name == c.there->name;
			if (c.signature.strong || silent) where[c.gone].push_back(c.there);
		}
		// By what it says of its music: the only file that says the same, or the only one of its name.
		if (everything_read)
			for (Lost* l : gone) {
				if (several.count(l) || where.count(l) || !says_enough(l->fingerprint)) continue;
				const auto same = of_print.find(l->fingerprint);
				if (same == of_print.end()) continue;
				std::vector<const There*> these = same->second;
				std::erase_if(these, [&](const There* f) { return !later(*f, *l); });
				if (these.size() > 1) std::erase_if(these, [&](const There* f) { return f->name != l->name; });
				if (these.size() == 1) where[l] = these;
			}
		if (where.empty()) return;
		// In which number of the result each of these files is.
		std::unordered_map<std::string, size_t> read;          // (an index: more are put there below)
		if (everything_read)
			for (size_t i = 0; i < to_read.size(); ++i) read.emplace(to_read[i].full, i);
		std::unordered_set<std::string> moved_unread;
		for (const New& n : fresh)
			if (n.done) moved_unread.insert(n.full);
		std::unordered_map<int64_t, int64_t> now;             // a file there: the number it has since something went to it
		std::unordered_set<int64_t> asked_again;
		// The copy made last first: where the listener said different things of several, its word counts.
		std::vector<Lost*> order;
		for (Lost* l : gone)
			if (const auto at = where.find(l); at != where.end() && at->second.size() == 1) order.push_back(l);
		std::stable_sort(order.begin(), order.end(), [](const Lost* a, const Lost* b) { return a->came != b->came ? a->came > b->came : a->added > b->added; });
		Turns turns(library, report);
		for (Lost* l : order) {
			if (cancelled()) {
				result.cancelled = true;
				break;
			}
			if (away(path_of.at(l->root), l->folder)) continue;
			const There& f = *where.at(l).front();
			const auto [id, first] = now.emplace(f.id, f.id);
			turns.next();
			bool again = false;
			const int64_t is = library.take_over(l->id, id->second, again);
			if (is == 0) continue;
			id->second = is;
			l->claimed = true;
			const std::string path = whole(f.root, f.inside);
			if (first) {
				// The file counts as moved, and as nothing else.
				const auto at = read.find(path);
				const bool looked_at = std::find(scanned_roots.begin(), scanned_roots.end(), f.root) != scanned_roots.end();
				size_t* as = at != read.end() ? to_read[at->second].counted : moved_unread.count(path) ? &result.moved : back.count(f.id) ? &result.back : looked_at ? &result.unchanged : nullptr;
				if (as && *as > 0) --*as;
				if (at != read.end()) to_read[at->second].counted = &result.moved;
				++result.moved;
			}
			if (again && asked_again.insert(f.id).second) to_read.push_back({f.root, f.inside, path, f.size, f.mtime, false, nullptr, nullptr, &result.moved});
		}
		turns.done();
	};
	if (!result.cancelled) find_later(false);
	for (New& n : fresh)
		if (!n.done) to_read.push_back({n.root, n.file.path, n.full, n.file.size, n.file.mtime, true, n.moved, n.unread_alike});

	// --- Reading ------------------------------------------------------------------------------------
	const auto read_files = [&] {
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
		// What a file says of its music, among the gone files not found by their bytes.
		std::unordered_map<std::string, std::vector<Lost*>> by_print;
		for (Lost& l : lost)
			if (!l.fingerprint.empty() && !l.claimed) by_print[l.fingerprint].push_back(&l);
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
		int64_t gone_root = 0;             // a library folder that was found to be gone just now
		// The new files that say of their music what a gone one says: held until all are read, since another
		// that says the same can come last.
		std::unordered_map<std::string, std::vector<Read>> pending;
		auto first_waiting = std::chrono::steady_clock::now();
		const auto store_waiting = [&] {
			if (waiting.empty()) return;
			Library::Together change(library);
			for (auto& [index, record, move] : waiting) {
				ToRead& t = to_read[index];
				if (move) {
					library.move_file(move->id, t.root, t.path);
					move->claimed = true;
					elsewhere[move->id] = move->was_missing;
				}
				library.store(t.root, t.path, record);
				if (!record.problem.empty()) result.unreadable.emplace_back(t.full, record.problem);
				if (!t.counted) ++*(t.counted = move ? &result.moved : t.is_new ? &result.added : &result.changed);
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
		const auto read = [&](size_t index, FileRecord&& record) {
			ToRead& t = to_read[index];
			record.size = t.size;
			record.mtime = t.mtime;
			++progress.read;
			progress.current = t.full;
			report();
			if (!record.problem.empty()) {
				// Not read, or out of reach? A library folder that went meanwhile (a disk pulled out, a
				// share that stopped answering) says nothing about its files.
				const std::string& root = path_of.at(t.root);
				if (holds_nothing(root)) {
					gone_root = t.root;
					if (t.moved) t.moved->claimed = false;
					return;
				}
				if (!can_be_opened(t.full)) {
					// What is known of the file stays as it was, its size and time too, so the next scan
					// asks for it again; a new one is noted as one that is always to be read. Either is named.
					std::error_code ec;
					if (t.moved) t.moved->claimed = false;
					if (!fs::exists(t.full, ec)) return;
					if (!t.is_new) {
						result.unreadable.emplace_back(t.full, record.problem);
						library.mark_shut(t.root, t.path, record.problem);
						return;
					}
					record.mtime = -1;
					enqueue({index, std::move(record), nullptr});
					return;
				}
			}
			if (t.moved) {
				enqueue({index, std::move(record), t.moved});
				return;
			}
			if (t.unread_alike && record.problem.empty() && Library::fingerprint(record).empty()) {
				enqueue({index, std::move(record), t.unread_alike});
				return;
			}
			if (t.is_new && record.problem.empty() && !by_print.empty())
				if (std::string print = Library::fingerprint(record); by_print.count(print)) {
					pending[std::move(print)].push_back({index, std::move(record), nullptr});
					return;
				}
			enqueue({index, std::move(record), nullptr});
		};
		// All of them; and where a library folder goes meanwhile, those of the others.
		for (;;) {
			std::vector<size_t> which;
			std::vector<std::string> paths;
			for (size_t i = 0; i < to_read.size(); ++i) {
				if (to_read[i].answered || gone_roots.count(to_read[i].root)) continue;
				which.push_back(i);
				paths.push_back(to_read[i].full);
			}
			if (paths.empty()) break;
			gone_root = 0;
			const bool complete = pool.run(paths, [&](size_t i, FileRecord&& record) {
				to_read[which[i]].answered = true;
				read(which[i], std::move(record));
			}, [&] { return gone_root != 0 || cancelled(); });
			if (gone_root != 0) {
				gone_roots.insert(gone_root);
				result.skipped_roots.emplace_back(path_of.at(gone_root), "the folder went out of reach while its files were read: what was not read yet is left as it is");
			} else if (!complete) {
				result.cancelled = true;
			}
			if (gone_root == 0 || cancelled()) break;
		}
		store_waiting();
		if (cancelled()) result.cancelled = true;
		// Which of the gone files each of them is. A fingerprint that two recordings share is no one's.
		const auto which_went = [&](std::vector<Lost*> old, std::vector<Read>& news) {
			if (news.size() == 1) {
				// One of its bytes, else the likeliest where all of them are of the same bytes.
				const std::string& bytes = news[0].record.signature;
				if (std::any_of(old.begin(), old.end(), [&](const Lost* l) { return l->signature == bytes; })) std::erase_if(old, [&](const Lost* l) { return l->signature != bytes; });
				if (std::any_of(old.begin(), old.end(), [](const Lost* l) { return !l->was_missing; })) std::erase_if(old, [](const Lost* l) { return l->was_missing; });
				if (old.size() > 1 && std::any_of(old.begin(), old.end(), [&](const Lost* l) { return l->signature != old[0]->signature || l->signature.empty(); })) return;
				news[0].move = the_one(old, to_read[news[0].index].path);
				rather_this(old, *news[0].move);
				return;
			}
			if (old.size() == 1 || old.size() > 100 || news.size() > 100) return;
			std::vector<Pair> pairs;
			for (Lost* l : old)
				for (size_t n = 0; n < news.size(); ++n)
					if (!l->signature.empty() && l->signature == news[n].record.signature) pairs.push_back({distance(*l, to_read[news[n].index].path), l, n});
			// (One of its bytes and two new ones that have them: neither.)
			std::map<std::string, std::pair<std::set<Lost*>, std::set<size_t>>> alike;
			for (const Pair& p : pairs) {
				alike[p.gone->signature].first.insert(p.gone);
				alike[p.gone->signature].second.insert(p.come);
			}
			std::erase_if(pairs, [&](const Pair& p) { return alike[p.gone->signature].first.size() == 1 && alike[p.gone->signature].second.size() > 1; });
			pair_up(pairs);
			for (const Pair& p : pairs) news[p.come].move = p.gone;
		};
		if (!result.cancelled) {
			for (auto& [print, news] : pending) {
				if (cancelled()) {
					result.cancelled = true;
					break;
				}
				which_went(by_print.at(print), news);
				for (Read& item : news) enqueue(std::move(item));
			}
			store_waiting();
			if (cancelled()) result.cancelled = true;
		}
	};
	if (!result.cancelled && !to_read.empty()) read_files();
	if (!result.cancelled) {
		away = Away();                      // (reading takes its time, and folders come and go)
		const size_t so_far = to_read.size();
		find_later(true);
		if (!result.cancelled && to_read.size() > so_far) read_files();
	}
	// A file that is there again after it had gone, or a new one that was taken for one that went, can be the
	// copy of another that is there; it came now then, and not when the gone one did. (Not where that other
	// is the copy: a disk that is mounted again holds the originals still. And of two that were found elsewhere at once
	// the one that was there until now is the older.)
	if (!result.cancelled && (!back.empty() || !elsewhere.empty())) {
		struct Alike {
			int64_t last = -1;             // the last that came of those with the same bytes,
			int all = 0, stayed = 0;       // how many they are, and how many of them were there all along
		};
		std::unordered_map<std::string, Alike> alike;
		std::vector<std::pair<std::string, Library::FileThere>> again;
		std::unordered_set<int64_t> gone;
		for (const Lost& l : lost)
			if (!l.claimed) gone.insert(l.id);
		for (Library::FileThere& f : library.files_like({}, {})) {
			if (f.signature.empty() || gone.count(f.id)) continue;
			Alike& a = alike[f.signature];
			a.last = std::max(a.last, f.came);
			++a.all;
			if (back.count(f.id) || elsewhere.count(f.id)) again.emplace_back(f.signature, std::move(f));
			else ++a.stayed;
		}
		Turns turns(library, report);
		for (const auto& [bytes, f] : again) {
			const Alike& a = alike.at(bytes);
			const auto moved = elsewhere.find(f.id);
			const bool had_gone = moved == elsewhere.end() || moved->second;
			if (a.last > f.came || a.all < 2 || (!had_gone && a.stayed == 0)) continue;
			turns.next();
			library.came_now(f.id);
		}
		turns.done();
	}

	// --- What is gone --------------------------------------------------------------------------------
	progress.stage = ScanProgress::Stage::Finishing;
	report();
	Library::Together change(library);
	if (!result.cancelled) {
		// Only now: a file that was found elsewhere is not missing.
		for (const Lost& l : lost)
			if (!l.claimed && !l.was_missing && !gone_roots.count(l.root)) {
				library.mark_missing(l.id);
				++result.missing;
			}
		for (const int64_t root : scanned_roots)
			if (!gone_roots.count(root)) library.scanned(root);
		library.end_scan();
		library.look_at_disc_folders();
		library.look_at_corrections();
	}
	// A scan that has not looked everywhere forgets nothing, also what has been missing for long.
	if (result.cancelled || !result.unlisted.empty() || !gone_roots.empty()) library.finish_changes(-1);
	// Nor what may be away and not deleted.
	else library.finish_changes(kForgetAfter, [&](const std::string& root, const std::string& folder) { return away(root, folder); });
	if (!scanned_roots.empty()) library.refresh_covers();
	change.done();
	// Playlists in the folders, now that the tracks they name are known; and only now that all of the
	// scan's own is kept, which no list anybody put there may undo.
	std::string fault;
	if (!result.cancelled)
		for (const auto& [root, lists] : found_lists) {
			if (gone_roots.count(root)) continue;
			if (const std::string said = keep_found_playlists(library, root, lists.root_path, lists.files, lists.unlisted); fault.empty()) fault = said;
		}
	if (!fault.empty()) throw DbError(fault);
	result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	return result;
}

}  // namespace arietta
