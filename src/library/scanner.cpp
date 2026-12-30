// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/scanner.h"

#ifdef __linux__
#include <sys/stat.h>
#include <sys/vfs.h>
#endif
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "engine/game_music.h"
#include "engine/m3u.h"
#include "engine/path_text.h"
#include "library/file_signature.h"
#include "library/playlist_file.h"
#include "library/probe.h"
#include "library/bluray.h"
#include "library/probe_pool.h"
#include "library/walk.h"
#include "library/watch.h"
#include "library/whereabouts.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

constexpr int64_t kForgetAfter = 30 * 86400;   // s: a file that is gone stays known for this long

struct Found {
	std::string path;                  // inside the root
	int64_t size = 0, mtime = 0;
	std::string unsure = {};           // a sheet beside it (inside the root) that could not be looked at: `mtime` is without it
};

// What the system says of a file that a folder lists. Where it says nothing (an error of the disk, a share that does not
// answer, no permission) the file may be there all the same.
enum class Look { There, Gone, Nothing };

// A file's size and time with one question to the system (std::filesystem asks one for each, and
// on a share a question is a journey over the network). The time is what std::filesystem gives,
// since libraries hold it.
Look look_at(const fs::directory_entry& entry, int64_t& size, int64_t& time) {
#ifdef __linux__
	struct stat st;
	if (::stat(entry.path().c_str(), &st) != 0) return errno == ENOENT || errno == ENOTDIR ? Look::Gone : Look::Nothing;
	size = (int64_t)st.st_size;
	const std::chrono::sys_time<std::chrono::nanoseconds> at{std::chrono::seconds(st.st_mtim.tv_sec) + std::chrono::nanoseconds(st.st_mtim.tv_nsec)};
	time = (int64_t)std::chrono::time_point_cast<fs::file_time_type::duration>(fs::file_time_type::clock::from_sys(at)).time_since_epoch().count();
	return Look::There;
#else
	std::error_code e;
	size = (int64_t)entry.file_size(e);
	if (!e) time = (int64_t)entry.last_write_time(e).time_since_epoch().count();
	if (!e) return Look::There;
	return e == std::errc::no_such_file_or_directory || e == std::errc::not_a_directory ? Look::Gone : Look::Nothing;
#endif
}

// What a sheet or a list beside the music adds to the time of the files it speaks of.
uint64_t mark_of(int64_t size, int64_t time) { return (uint64_t)size * 1000003u + (uint64_t)time + 1; }

// When anything last happened to a file or to one of the folders it lies in, up to `root`, in seconds since 1970: a new name
// for any of them counts, which leaves the file's time of writing as it is. The highest number there is where nobody can say
// (a system or a kind of disk that does not note it). `root`: "" for "/".
int64_t last_touched(const std::string& root, const std::string& inside, std::unordered_map<std::string, int64_t>& folders) {
#ifdef __linux__
	const auto touched = [](const std::string& path) -> int64_t {
		struct statfs disk;
		struct stat link, there;
		if (::statfs(path.c_str(), &disk) != 0 || ::lstat(path.c_str(), &link) != 0 || ::stat(path.c_str(), &there) != 0) return INT64_MAX;
		switch ((uint32_t)disk.f_type) {
		case 0xef53: case 0x9123683e: case 0x58465342: case 0x01021994: case 0xf2f52010: case 0xca451a4e: case 0x2fc12fc1: break;      // ext, btrfs, XFS, tmpfs, F2FS, bcachefs, ZFS
		default: return INT64_MAX;
		}
		return std::max((int64_t)link.st_ctim.tv_sec, (int64_t)there.st_ctim.tv_sec);
	};
	int64_t last = 0;
	for (std::string folder = inside; !folder.empty() && last != INT64_MAX;) {
		const size_t slash = folder.rfind('/');
		folder.resize(slash == std::string::npos ? 0 : slash);
		const auto [at, first] = folders.emplace(root + "\n" + folder, 0);
		if (first) at->second = touched(!folder.empty() ? root + "/" + folder : root.empty() ? "/" : root);
		last = std::max(last, at->second);
	}
	return last == INT64_MAX ? last : std::max(last, touched(root + "/" + inside));
#else
	(void)root, (void)inside, (void)folders;
	return INT64_MAX;
#endif
}

// Every audio file under a folder (walk.h says which folders are gone into), and the images and
// playlist files beside them. `unseen`: files a folder lists of which the system says nothing.
void list_files(const fs::path& root, const std::set<std::string>& other_roots, std::vector<Found>& out, std::vector<Library::FolderImage>& images,
                std::vector<Library::FolderImage>& documents, std::vector<FoundPlaylistFile>& playlists, std::vector<std::string>& unlisted, std::vector<std::string>& unseen, std::vector<std::string>& nameless,
                const std::function<bool(const std::string&)>& tick) {
	walk_folders(root, other_roots, [&](const WalkedFolder& folder) {
		if (!tick(folder.inside)) return false;
		for (const auto& [name, is_folder] : folder.nameless)
			if (is_folder || is_audio_file(name)) nameless.push_back(folder.inside.empty() ? name : folder.inside + "/" + name);
		bool unsure_of_clips = false;
		const auto clips = bluray_tracks(folder.dir, &unsure_of_clips);
		const size_t first_here = out.size();
		std::string shut_sheet;            // one of them that could not be looked at
		std::map<std::string, std::string> shut_lists;   // the same of the lists below
		uint64_t sheets = 0;               // the cue sheets of this folder, as a number that changes when one of them does
		std::map<std::string, uint64_t> lists;   // the same for the lists of a game's songs, by the name before the ending
		const size_t first_list = playlists.size();
		for (const fs::directory_entry& entry : folder.entries) {
			const std::string name = entry.path().filename().generic_string();
			const std::string inside = folder.inside.empty() ? name : folder.inside + "/" + name;
			std::error_code e;
			if (!entry.is_regular_file(e)) {
				// (The disk stumbled: what it is nobody can say just now. A link that leads nowhere is walk_folders' to say.)
				if (e && e != std::errc::no_such_file_or_directory && e != std::errc::not_a_directory && (is_audio_file(name) || clips.contains(name) || is_playlist_file(name))) unseen.push_back(inside);
				else if (e && is_cue_file(name) && e != std::errc::no_such_file_or_directory) shut_sheet = inside;
				continue;
			}
			if (is_audio_file(name) || clips.contains(name)) {
				Found f;
				f.path = inside;
				const Look look = look_at(entry, f.size, f.mtime);
				if (look == Look::Nothing) unseen.push_back(inside);
				if (look != Look::There) continue;
				if (const auto clip = clips.find(name); clip != clips.end()) {
					const auto& t = clip->second;
					f.mtime ^= (std::stoll(t.playlist) << 16) | (t.number << 8) | t.total;
				}
				out.push_back(std::move(f));
			} else if (is_cue_file(name)) {
				int64_t size = -1, time = 0;
				if (look_at(entry, size, time) == Look::Nothing) shut_sheet = inside;
				sheets += mark_of(size, time);
			} else if (is_playlist_file(name)) {
				int64_t size = 0, time = 0;
				const Look look = look_at(entry, size, time);
				const bool of_a_game = name.size() > 4 && (name.ends_with(".m3u") || name.ends_with(".M3U"));
				if (look == Look::Nothing) {
					unseen.push_back(inside);
					if (of_a_game) shut_lists[name.substr(0, name.size() - 4)] = inside;
				}
				if (look != Look::There) continue;
				if (of_a_game) lists[name.substr(0, name.size() - 4)] = mark_of(size, time);
				playlists.push_back({inside, size, time});
			} else if (is_image_file(name)) {
				// Pictures that lie beside the music: an album's cover is chosen among them.
				int64_t size = 0, time = 0;
				if (look_at(entry, size, time) == Look::There) images.push_back({folder.inside, name, size, time});
			} else if (name.size() > 4 && (name.ends_with(".pdf") || name.ends_with(".PDF") || name.ends_with(".Pdf"))) {
				// A booklet beside the music, opened only when the listener asks (Library::booklets_of).
				int64_t size = 0, time = 0;
				if (look_at(entry, size, time) == Look::There) documents.push_back({folder.inside, name, size, time});
			} else if (unsure_of_clips) {
				unseen.push_back(inside);
			}
		}
		// (sheets_in() gives the same number to whoever asks later.)
		if (sheets != 0)
			for (size_t i = first_here; i < out.size(); ++i) out[i].mtime = (int64_t)((uint64_t)out[i].mtime + sheets);
		if (!shut_sheet.empty())
			for (size_t i = first_here; i < out.size(); ++i) out[i].unsure = shut_sheet;
		// A list of a game's songs beside its file (game_music.h) says which songs it holds and what
		// they are called: the same, for that file alone.
		if (!lists.empty() || !shut_lists.empty()) {
			std::set<std::string> of_games;    // such a list is no playlist: by the name before the ending
			for (size_t i = first_here; i < out.size(); ++i) {
				if (!is_game_music(out[i].path)) continue;
				const std::string name = out[i].path.substr(out[i].path.rfind('/') + 1);   // (npos + 1: from the beginning)
				const size_t dot = name.rfind('.');
				if (const auto shut = shut_lists.find(name.substr(0, dot)); shut != shut_lists.end()) out[i].unsure = shut->second;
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
// Or as it was known to be one, and is gone altogether: where disks are mounted by themselves
// their place goes with them.
class Away {
public:
	explicit Away(const std::set<std::string>& disks) : disks_(&disks) {}
	bool operator()(const std::string& root, const std::string& folder) {
		const std::string here = folder.empty() ? root : (root == "/" ? std::string() : root) + "/" + folder;
		const auto [at, unknown] = known_.emplace(here, true);
		if (!unknown) return at->second;
		std::error_code ec;
		const fs::file_type is = fs::status(here, ec).type();
		if (is == fs::file_type::directory) at->second = holds_nothing(here);
		else if (is != fs::file_type::none && !folder.empty()) at->second = disks_->count(here) != 0 || (*this)(root, folder_of(folder));
		// (Else the library folder itself is away, or nobody can say.)
		return at->second;
	}

private:
	const std::set<std::string>* disks_;   // whole paths where one was mounted, as the library noted them
	std::map<std::string, bool> known_;    // by the whole path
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

std::optional<uint64_t> sheets_in(const std::string& folder) {
	std::error_code ec;
	uint64_t sheets = 0;
	fs::directory_iterator at(folder, ec);
	for (; !ec && at != fs::directory_iterator(); at.increment(ec)) {
		std::string name;
		std::error_code e;
		if (!listed_name(at->path().filename(), name) || name.starts_with(".") || !is_cue_file(name) || !at->is_regular_file(e)) continue;
		int64_t size = -1, time = 0;
		if (look_at(*at, size, time) == Look::Nothing) return {};
		sheets += mark_of(size, time);
	}
	if (ec) return {};
	return sheets;
}

namespace {

using Row = Whereabouts::Row;
using File = Whereabouts::File;
using Is = Row::Is;

class Scan {
public:
	Scan(Library& library, const ScanOptions& options)
		: library_(library), options_(options), known_again_(library, {[this] { return cancelled(); },
	                                                                   [this](const std::string& file) {
		                                                                   progress_.current = file;
		                                                                   report();
	                                                                   },
	                                                                   [this](const std::string& root, const std::string& folder) { return away_(root, folder); },
	                                                                   {}, {}, {}}) {}
	ScanResult run();

private:
	bool cancelled() const { return options_.cancelled && options_.cancelled(); }
	void report() {
		if (options_.progress) options_.progress(progress_);
	}
	bool went_on(bool whole) {
		if (!whole) result_.cancelled = true;
		return whole;
	}
	std::string whole(int64_t root, const std::string& inside) const {
		const std::string& at = known_again_.with.root_paths.at(root);
		return (at == "/" ? std::string() : at) + "/" + inside;
	}
	void find_disks();
	void look_through(const Library::Root& root);
	void as_it_was(const Library::KnownFile& known);
	Row row_of(const Library::KnownFile& known, int64_t root, const std::string& path);
	void to_be_read(const Library::KnownFile& known, const Found& found, int64_t root, bool doubtful);
	bool look_again();
	bool move_unread();
	void read_files();
	void answer(File& file, FileRecord&& record);
	void enqueue(File& file);
	void store_waiting();
	void put_where_they_are();
	void go_over_to_copies();
	void came_now();
	void finish();

	Library& library_;
	const ScanOptions& options_;
	ScanResult result_;
	ScanProgress progress_;
	std::set<std::string> disks_;                      // where a disk is mounted in a library folder, or was, and its place is gone with it or empty: whole paths,
	std::map<int64_t, std::set<std::string>> disks_of_;    // and by the library folder, inside it
	Away away_{disks_};
	Whereabouts known_again_;
	std::vector<Library::Root> all_roots_;
	std::set<std::pair<int64_t, int64_t>> alike_;      // sizes and times that files of different bytes share
	int64_t began_ = 0;
	std::vector<int64_t> scanned_roots_;
	std::set<int64_t> gone_roots_;                     // library folders that went while their files were read
	std::set<int64_t> partly_;                         // those of which not everything could be looked at
	bool unseen_ = false;                              // a file of which not even the size could be learnt
	std::unordered_set<int64_t> back_;                 // files that are at their place again
	std::unordered_map<int64_t, bool> elsewhere_;      // those that are at a new path, and whether they had been gone before this scan
	struct FoundLists {
		std::string root_path;
		std::vector<FoundPlaylistFile> files;
		std::vector<std::string> unlisted;             // folders that could not be listed: the lists in them are kept as they are
	};
	std::map<int64_t, FoundLists> found_lists_;        // by root
	// Files whose size and time are as they were, and whose bytes are to be looked at all the same.
	struct Doubtful {
		Library::KnownFile known;
		int64_t root = 0;
		Found found;
		std::string full;
		bool anew = false;                             // to be signed anew
		FileSignature is{}, today{};
	};
	std::vector<Doubtful> doubtful_;
	// What the helpers have read waits here and goes into the library a hundred files at a time,
	// or a quarter of a second after the first of them came: the library is never held for
	// writing while a helper is waited for (a file can keep one busy for seconds_per_file), so
	// what the window writes meanwhile (a rating, a play) goes in at once.
	std::vector<File*> waiting_;
	std::chrono::steady_clock::time_point first_waiting_, step_began_ = std::chrono::steady_clock::now();
	size_t in_step_ = 0;
	int64_t gone_root_ = 0;                            // a library folder that was found to be gone just now
};

void Scan::find_disks() {
	for (const Library::Root& r : all_roots_) {
		const std::string base = r.path == "/" ? std::string() : r.path;
		std::error_code ec;
		if (!fs::is_directory(r.path, ec)) continue;
		std::set<std::string>& now = disks_of_[r.id] = disks_mounted_in(r.path);
		for (const std::string& known : library_.disks_in(r.id))
			if (!fs::exists(base + "/" + known, ec) || holds_nothing(base + "/" + known)) now.insert(known);
		for (const std::string& inside : now) disks_.insert(base + "/" + inside);
	}
}

void Scan::as_it_was(const Library::KnownFile& k) {
	if (k.missing) {
		library_.mark_present(k.id);
		back_.insert(k.id);
		++result_.back;
		return;
	}
	if (k.shut) library_.mark_as_it_was(k.id);
	++result_.unchanged;
}

Row Scan::row_of(const Library::KnownFile& k, int64_t root, const std::string& path) {
	Row r;
	r.id = k.id;
	r.size = k.size;
	r.mtime = k.mtime;
	r.root = root;
	r.path = Library::place_before(path);
	r.print = k.fingerprint;
	r.signature = k.signature;
	if (const int64_t signed_size = take_signed_size(r.signature); signed_size >= 0) r.size = signed_size;
	r.came = k.came;
	r.added = k.added;
	r.again = k.again;
	r.unread = k.unread;
	r.was_missing = k.missing;
	return r;
}

// A known path that holds something else now, or the same written to or to be read again.
void Scan::to_be_read(const Library::KnownFile& k, const Found& found, int64_t root, bool doubtful) {
	Row& row = known_again_.rows.emplace_back(row_of(k, root, found.path));
	File& file = known_again_.files.emplace_back();
	file.root = root;
	file.path = found.path;
	file.full = whole(root, found.path);
	file.size = found.size;
	file.mtime = found.mtime;
	file.row = &row;
	file.doubtful = doubtful || k.missing || alike_.count({k.size, k.mtime}) != 0;
	file.was_shut = k.shut || k.mtime == -1;
	row.here = &file;
}

// --- What is there -----------------------------------------------------------------------------------
void Scan::look_through(const Library::Root& root) {
	std::error_code ec;
	if (!fs::is_directory(root.path, ec)) {
		result_.skipped_roots.emplace_back(root.path, "the folder cannot be reached");
		return;
	}
	std::vector<Found> found;
	std::vector<Library::FolderImage> images, documents;
	std::vector<FoundPlaylistFile> lists;
	std::set<std::string> others;
	for (const Library::Root& other : all_roots_)
		if (other.path != root.path) others.insert(other.path);
	std::vector<std::string> unlisted, unseen, nameless;
	bool go_on = true;
	list_files(root.path, others, found, images, documents, lists, unlisted, unseen, nameless, [&](const std::string& folder) {
		progress_.current = folder;
		progress_.found = result_.found + found.size();
		report();
		return go_on = !cancelled();
	});
	if (!went_on(go_on)) return;
	for (const std::string& name : nameless) result_.nameless.push_back(whole(root.id, name));
	std::unordered_map<std::string, Library::KnownFile> known = library_.known_files(root.id);
	size_t present = 0;
	for (const auto& [path, file] : known) present += !file.missing;
	if (found.empty() && unseen.empty() && present > 0) {
		// Most likely a drive that is not mounted. Marking thousands of files as missing is the
		// one thing not to do here.
		result_.skipped_roots.emplace_back(root.path, "the folder is empty now, where the library knows " + std::to_string(present) + " files: left as it is");
		return;
	}
	result_.found += found.size();
	scanned_roots_.push_back(root.id);
	library_.set_folder_images(root.id, images);
	library_.set_folder_documents(root.id, documents);
	const std::string base = root.path == "/" ? std::string() : root.path;
	found_lists_[root.id] = {root.path, std::move(lists), unlisted};
	found_lists_[root.id].unlisted.insert(found_lists_[root.id].unlisted.end(), unseen.begin(), unseen.end());
	unseen_ = unseen_ || !unseen.empty();
	// The library has looked for a new name of any of its files up to here; a day on top, since clocks are set. (A look that lies
	// ahead of today was made by a wrong clock.)
	const int64_t looked = library_.looked_at(root.id) > began_ ? 0 : library_.looked_at(root.id) - 86400;
	std::unordered_map<std::string, int64_t> folders_touched;
	// (Of two that are alike there now the library may know only one so far: in the scan that meets the other, they are looked at.)
	if (!known.empty())
		for (const Found& f : found)
			if (const auto it = known.find(f.path); it == known.end() || it->second.size != f.size || it->second.mtime != f.mtime) alike_.emplace(f.size, f.mtime);
	std::set<std::string> left;            // what is named among the files left as they were
	size_t signed_anew = 0;
	for (Found& f : found) {
		const auto it = known.find(f.path);
		if (it == known.end()) {
			File& file = known_again_.files.emplace_back();
			file.root = root.id;
			file.path = f.path;
			file.full = base + "/" + f.path;
			file.size = f.size;
			file.mtime = f.mtime;
			continue;
		}
		const Library::KnownFile& k = it->second;
		if (!f.unsure.empty()) {
			// Which tracks it holds cannot be said just now.
			left.insert(f.unsure);
			if (!k.missing) ++result_.unchanged;
		} else if (k.size == f.size && k.mtime == f.mtime && !k.again) {
			// Of a small file the kinds before today's hold the tags too, and once those are written to nothing tells its music any more: it is
			// signed anew while it is as it was. (A few at each scan; larger ones are compared as they are, whatever is written into them.)
			const bool anew = !k.signature.empty() && signature_kind(k.signature) != kSignatureKind && k.size < kSignedWhole && !k.unread && !k.missing && ++signed_anew <= 1000;
			// (Nor is what comes to the place of one that is gone that one for its size and time.)
			const bool look = !k.signature.empty() && !k.unread && (k.missing || alike_.count({k.size, k.mtime})) && last_touched(base, f.path, folders_touched) >= looked;
			if (look || anew) doubtful_.push_back({k, root.id, f, base + "/" + f.path, anew});
			else as_it_was(k);
			if (k.unread && !k.missing && !k.shut && !k.signature.empty()) {
				// (What another program left there is no music. What was there before may turn up elsewhere.)
				Row& row = known_again_.rows.emplace_back(row_of(k, root.id, f.path));
				row.spoilt = row.was_missing = true;
			}
		} else {
			to_be_read(k, f, root.id, false);
		}
		known.erase(it);
	}
	// What is left was not found. In a folder that could not be listed it may still be there: left
	// as it is, and the folder named (one in which the library knows nothing, such as a disk's
	// lost+found, is no news).
	std::set<std::string> holding;
	const std::set<std::string> not_seen(unseen.begin(), unseen.end());
	for (const auto& [path, k] : known) {
		if (not_seen.count(path)) {
			left.insert(path);
			continue;
		}
		if (const auto in = std::find_if(unlisted.begin(), unlisted.end(), [&](const std::string& folder) { return lies_within(path, folder); }); in != unlisted.end()) {
			holding.insert(*in);
			continue;
		}
		known_again_.rows.push_back(row_of(k, root.id, path));
	}
	// (More than three in one folder: the folder.)
	std::map<std::string, std::vector<std::string>> by_folder;
	for (const std::string& path : left) by_folder[folder_of(path)].push_back(path);
	for (const auto& [folder, files] : by_folder) {
		if (files.size() > 3) holding.insert(folder);
		else for (const std::string& path : files) result_.unseen.push_back(base + "/" + path);
	}
	for (const std::string& folder : holding) result_.unlisted.push_back(folder.empty() ? root.path : base + "/" + folder);
	if (!holding.empty() || !left.empty() || !unseen.empty()) partly_.insert(root.id);
}

// Two of one length that were written at one moment can have changed names: their bytes decide.
bool Scan::look_again() {
	if (doubtful_.empty()) return true;
	const auto look = [&](size_t i) {
		Doubtful& d = doubtful_[i];
		d.is = sign_file(d.full, signature_kind(d.known.signature));
		if (d.anew && d.is.text == d.known.signature) d.today = sign_file(d.full);
	};
	if (!in_parallel(doubtful_.size(), look, [&](size_t i) -> const std::string& { return doubtful_[i].full; }, known_again_.with.cancelled, known_again_.with.looking_at)) return false;
	Turns turns(library_, [this] { report(); });
	for (const Doubtful& d : doubtful_) {
		// (One that cannot be read just now is left as it is, and looked at by the next scan. Whether one that was gone is back is not known then.)
		if (d.is.text.empty()) partly_.insert(d.root);
		if (d.is.text.empty() ? d.known.missing : d.is.text != d.known.signature) {
			to_be_read(d.known, d.found, d.root, true);
			continue;
		}
		if (!d.today.text.empty()) {
			turns.next();
			library_.sign_anew(d.known.id, d.today.text);
		}
		as_it_was(d.known);
	}
	turns.done();
	return true;
}

// --- Moved and renamed files ------------------------------------------------------------------------
// Those with the bytes of one that is gone are moved without being read, but for those that were written to since, and for those
// whose names come from where they lie (guess.h) and are others there.
bool Scan::move_unread() {
	if (!known_again_.by_bytes()) return false;
	Turns turns(library_, [this] { report(); });
	for (File& f : known_again_.files) {
		if (!f.holds) continue;
		if (cancelled()) return false;
		Row& r = *f.holds;
		if (r.mtime != f.mtime || r.again || r.unread || library_.called_otherwise_at(r.id, f.path)) continue;
		turns.next();
		library_.move_file(r.id, f.root, f.path);
		elsewhere_[r.id] = r.was_missing;
		r.done = f.answered = true;
		++*(f.counted = &result_.moved);
	}
	turns.done();
	return true;
}

// --- Reading ----------------------------------------------------------------------------------------
// Whether a file that was found again by its music alone, under another name and written to, is of another album than it was.
bool on_another_album(Library& library, const Row& row, const File& file) {
	if (row.mtime == file.mtime || name_of(row.path) == name_of(file.path)) return false;
	const std::string was = library.what_it_said(row.id).album, is = Library::what_it_says(file.record).album;
	return !was.empty() && !is.empty() && was != is;
}

// Whether the music of a file that goes on as another, by what both say of it, is certainly another recording (another mastering, a
// recording of another evening): what was put right was said of the one that went.
bool another_recording(const Row& row, const std::string& signature) {
	return strong_signature(row.signature) && strong_signature(signature) && signature_kind(row.signature) == signature_kind(signature) && row.signature != signature;
}

void Scan::store_waiting() {
	if (waiting_.empty()) return;
	Library::Together change(library_);
	for (File* f : waiting_) {
		Row* const r = f->holds;
		if (r && r->is == Is::Found && !r->done) {
			if (another_recording(*r, f->record.signature)) library_.typed_for_another(r->id);
			else if (on_another_album(library_, *r, *f)) library_.typed_for_another(r->id, true);
			library_.move_file(r->id, f->root, f->path);
			elsewhere_[r->id] = r->was_missing;
		}
		if (r) r->done = true;
		if (r && r->is == Is::Here && r->was_missing) back_.insert(r->id);
		library_.store(f->root, f->path, f->record);
		if (!f->record.problem.empty()) result_.unreadable.emplace_back(f->full, f->record.problem);
		if (!f->counted) ++*(f->counted = !r ? &result_.added : r->is == Is::Found ? &result_.moved : &result_.changed);
		std::string signature = std::move(f->record.signature);        // (known_again_ goes by it)
		f->record = {};
		f->record.signature = std::move(signature);
	}
	in_step_ += waiting_.size();
	waiting_.clear();
	// In steps, so that an interrupted scan keeps what it has and a long one has something to show.
	const bool step = in_step_ >= 500 || std::chrono::duration<double>(std::chrono::steady_clock::now() - step_began_).count() >= options_.step_seconds;
	if (step) {
		const std::vector<int64_t> albums = library_.finish_changes(-1);
		if (!albums.empty()) library_.refresh_covers(&albums);
	}
	change.done();
	if (step) {
		if (options_.step) options_.step();
		in_step_ = 0;
		step_began_ = std::chrono::steady_clock::now();
	}
}

void Scan::enqueue(File& file) {
	const auto now = std::chrono::steady_clock::now();
	if (waiting_.empty()) first_waiting_ = now;
	waiting_.push_back(&file);
	if (waiting_.size() >= 100 || options_.step_seconds <= 0 || std::chrono::duration<double>(now - first_waiting_).count() >= 0.25) store_waiting();
}

void Scan::answer(File& f, FileRecord&& record) {
	record.size = f.size;
	record.mtime = f.mtime;
	++progress_.read;
	progress_.current = f.full;
	report();
	if (!record.problem.empty()) {
		// Not read, or out of reach? A library folder that went meanwhile (a disk pulled out, a
		// share that stopped answering) says nothing about its files.
		if (holds_nothing(known_again_.with.root_paths.at(f.root))) {
			gone_root_ = f.root;
			f.answered = false;
			return;
		}
		if (!can_be_opened(f.full)) {
			// What is known of the file stays as it was, its size and time too, so the next scan
			// asks for it again; a new one is noted as one that is always to be read. Either is named.
			partly_.insert(f.root);
			known_again_.with.shut_sizes.insert(f.size);
			if (!f.was_shut) known_again_.with.unseen = true;
			if (Row* r = std::exchange(f.holds, nullptr)) r->is = Is::Sought, r->now = nullptr;
			if (f.row) f.row->is = Is::Left;
			std::error_code ec;
			if (!fs::exists(f.full, ec) || !f.only_if.empty()) return;
			if (f.row) {
				result_.unreadable.emplace_back(f.full, record.problem);
				library_.mark_shut(f.root, f.path, record.problem);
				return;
			}
			record.mtime = -1;
			f.record = std::move(record);
			enqueue(f);
			return;
		}
	}
	if (!f.only_if.empty()) {
		// (Read for the corrections that came to it. Should another have taken its place meanwhile, the next scan sees to that.)
		f.record = std::move(record);
		if (f.record.signature == f.only_if) enqueue(f);
		return;
	}
	if (known_again_.read(f, std::move(record))) enqueue(f);
}

void Scan::read_files() {
	std::vector<File*> all;
	for (File& f : known_again_.files)
		if (!f.answered && !gone_roots_.count(f.root)) all.push_back(&f);
	if (all.empty()) return;
	progress_.stage = ScanProgress::Stage::Reading;
	progress_.found = result_.found;
	progress_.to_read = progress_.read + all.size();
	progress_.current.clear();
	report();
	ProbePool::Options pool_options;
	pool_options.helper = options_.helper;
	pool_options.workers = options_.workers;
	pool_options.seconds_per_file = options_.seconds_per_file;
	ProbePool pool(pool_options);
	result_.isolated = pool.isolated();
	// All of them; and where a library folder goes meanwhile, those of the others.
	for (;;) {
		std::erase_if(all, [&](const File* f) { return f->answered || gone_roots_.count(f->root); });
		if (all.empty()) break;
		std::vector<std::string> paths;
		for (const File* f : all) paths.push_back(f->full);
		gone_root_ = 0;
		const bool complete = pool.run(paths, [&](size_t i, FileRecord&& record) {
			all[i]->answered = true;
			answer(*all[i], std::move(record));
		}, [&] { return gone_root_ != 0 || cancelled(); });
		if (gone_root_ != 0) {
			gone_roots_.insert(gone_root_);
			result_.skipped_roots.emplace_back(known_again_.with.root_paths.at(gone_root_), "the folder went out of reach while its files were read: what was not read yet is left as it is");
		} else if (!complete) {
			result_.cancelled = true;
		}
		if (gone_root_ == 0 || cancelled()) break;
	}
	store_waiting();
	if (cancelled()) result_.cancelled = true;
}

// --- What was decided goes into the library -------------------------------------------------------------
// A scan that ends in the middle of this leaves files at their new places that are to be read again, and known paths
// that hold something else still: the next one goes on from there.
void Scan::put_where_they_are() {
	// Files that change places among themselves do it in one step; the others a few at a time, so that the library is not held.
	struct Step {
		std::vector<Library::Place> places;
		std::vector<int64_t> displaced, forgotten, on_other_albums, recorded_anew;
	};
	std::unordered_map<int64_t, int64_t> with;           // a file: another of its step
	const auto step_of = [&](int64_t file) {
		for (auto at = with.find(file); at != with.end(); at = with.find(file)) file = at->second;
		return file;
	};
	std::vector<Row*> found, displaced, others;
	for (Row& r : known_again_.rows) {
		if (r.done) continue;
		if (r.is == Is::Found) found.push_back(&r);
		else if (r.is == Is::Here && r.another) others.push_back(&r);
		if ((r.is == Is::Gone || r.is == Is::Copied) && r.here) displaced.push_back(&r);
	}
	for (const Row* r : found)
		if (r->now->row)
			if (const int64_t one = step_of(r->id), other = step_of(r->now->row->id); one != other) with.emplace(one, other);
	std::map<int64_t, Step> steps;
	for (Row* r : found) {
		Step& step = steps[step_of(r->id)];
		step.places.push_back({r->id, r->now->root, r->now->path});
		if (another_recording(*r, r->now->record.signature)) step.recorded_anew.push_back(r->id);
		else if (on_another_album(library_, *r, *r->now)) step.on_other_albums.push_back(r->id);
		elsewhere_[r->id] = r->was_missing;
		r->done = true;
	}
	for (Row* r : displaced) {
		// Half of what lies there now, which an earlier scan met while it was copied, is nothing that could be missed. Any other is gone, under
		// a path of its own, so that it is not what comes to its path later, and is known when it turns up.
		Step& step = steps[step_of(r->id)];
		if (r->is == Is::Gone && !r->signature.empty() && r->size < r->here->size && !library_.said_something(r->id) &&
		    signature_of_beginning(r->here->full, r->size, signature_kind(r->signature)) == r->signature) {
			step.forgotten.push_back(r->id);
			r->done = true;
		} else step.displaced.push_back(r->id);
	}
	Turns turns(library_, [this] { report(); });
	for (const auto& [any, step] : steps) {
		turns.next();
		for (const int64_t file : step.forgotten) library_.forget_file(file);
		library_.rearrange_files(step.places, step.displaced);
		for (const int64_t file : step.on_other_albums) library_.typed_for_another(file, true);
		for (const int64_t file : step.recorded_anew) library_.typed_for_another(file);
	}
	for (const Row* r : others) {
		turns.next();
		library_.typed_for_another(r->id);
	}
	turns.done();
}

// What is gone and was copied before: what the listener said of it goes to the copy.
void Scan::go_over_to_copies() {
	std::unordered_map<int64_t, const Row*> rows;
	std::vector<Row*> order;
	for (Row& r : known_again_.rows) {
		rows.emplace(r.id, &r);
		if (r.is == Is::Copied && !gone_roots_.count(r.root)) order.push_back(&r);
	}
	if (order.empty()) return;
	// The copy made last first: where the listener said different things of several, its word counts.
	std::stable_sort(order.begin(), order.end(), [](const Row* a, const Row* b) { return a->came != b->came ? a->came > b->came : a->added > b->added; });
	std::unordered_set<int64_t> into;
	for (const Row* r : order) into.insert(r->into);
	std::unordered_map<int64_t, Library::FileThere> there;
	for (Library::FileThere& f : library_.files_like({}, {}))
		if (into.count(f.id)) there.emplace(f.id, std::move(f));
	std::unordered_map<int64_t, int64_t> now;             // a file there: the number it has since something went to it
	std::unordered_set<int64_t> asked_again;
	Turns turns(library_, [this] { report(); });
	for (Row* r : order) {
		if (cancelled()) {
			result_.cancelled = true;
			break;
		}
		const auto to = there.find(r->into);
		if (to == there.end()) {
			r->is = Is::Gone;
			continue;
		}
		const Library::FileThere& f = to->second;
		const auto [id, first] = now.emplace(f.id, f.id);
		turns.next();
		bool again = false;
		if (another_recording(*r, f.signature)) library_.typed_for_another(r->id);
		const int64_t is = library_.take_over(r->id, id->second, again, r->other_album);
		if (is == 0) {
			r->is = Is::Gone;                             // (the listener said different things of the two)
			continue;
		}
		id->second = is;
		r->done = true;
		const auto row = rows.find(f.id);
		File* const read = row != rows.end() ? row->second->now : nullptr;
		if (first) {
			// The file counts as moved, and as nothing else.
			size_t* as = read ? read->counted : back_.count(f.id) ? &result_.back : std::find(scanned_roots_.begin(), scanned_roots_.end(), f.root) != scanned_roots_.end() ? &result_.unchanged : nullptr;
			if (as && *as > 0) --*as;
			if (read) read->counted = &result_.moved;
			++result_.moved;
		}
		// (One that is still to be stored gets the corrections then.)
		if (!again || (read && !read->record.tracks.empty()) || !asked_again.insert(f.id).second) continue;
		File& file = known_again_.files.emplace_back();
		file.root = f.root;
		file.path = f.inside;
		file.full = whole(f.root, f.inside);
		file.size = f.size;
		file.mtime = f.mtime;
		file.counted = &result_.moved;
		file.only_if = file_signature(file.full);
		if (file.only_if.empty()) file.answered = true;       // (it cannot be read now, and is to be at the next scan)
	}
	turns.done();
}

// A file that is there again after it had gone, or a new one that was taken for one that went, can be the
// copy of another that is there; it came now then, and not when the gone one did. (Not where that other
// is the copy: a disk that is mounted again holds the originals still, at the place where they were. And of two that were found elsewhere at once
// the one that was there until now is the older.)
void Scan::came_now() {
	if (back_.empty() && elsewhere_.empty()) return;
	struct Alike {
		int64_t last = -1;             // the last that came of those with the same bytes,
		int all = 0, stayed = 0;       // how many they are, and how many of them were there all along
	};
	std::unordered_map<std::string, Alike> alike;
	std::vector<std::pair<std::string, Library::FileThere>> again;
	std::unordered_set<int64_t> gone;
	for (const Row& r : known_again_.rows)
		if (!r.done) gone.insert(r.id);
	for (Library::FileThere& f : library_.files_like({}, {})) {
		if (f.signature.empty() || gone.count(f.id)) continue;
		Alike& a = alike[f.signature];
		a.last = std::max(a.last, f.came);
		++a.all;
		if (back_.count(f.id) || elsewhere_.count(f.id)) again.emplace_back(f.signature, std::move(f));
		else ++a.stayed;
	}
	Turns turns(library_, [this] { report(); });
	for (const auto& [bytes, f] : again) {
		const Alike& a = alike.at(bytes);
		const auto moved = elsewhere_.find(f.id);
		const bool had_gone = moved == elsewhere_.end() || moved->second;
		if (a.all < 2 || (!had_gone && a.stayed == 0)) continue;
		// (One of which nothing was said, put to another place after it had gone, has nothing to lose there and may take over.)
		if (a.last > f.came && (moved == elsewhere_.end() || !moved->second || library_.said_something(f.id))) continue;
		turns.next();
		library_.came_now(f.id);
	}
	turns.done();
}

// --- What is gone -----------------------------------------------------------------------------------
void Scan::finish() {
	progress_.stage = ScanProgress::Stage::Finishing;
	report();
	Library::Together change(library_);
	std::unordered_set<int64_t> keep;                  // gone, and perhaps in a file that could not be looked at
	if (!result_.cancelled) {
		// Only now: a file that was found elsewhere is not missing.
		for (const Row& r : known_again_.rows) {
			if (r.done || r.is == Is::Left || r.is == Is::Here || gone_roots_.count(r.root)) continue;
			if (r.unsure || known_again_.with.shut_sizes.count(r.size)) keep.insert(r.id);
			if (r.unsure) partly_.insert(scanned_roots_.begin(), scanned_roots_.end());
			if (r.was_missing) continue;
			library_.mark_missing(r.id);
			++result_.missing;
		}
		for (const int64_t file : known_again_.stale) library_.read_file_again(file);
		// A folder of which not everything could be looked at counts as looked at when that was done last.
		for (const int64_t root : scanned_roots_)
			if (!gone_roots_.count(root)) {
				library_.scanned(root);
				library_.set_looked_at(root, began_, !partly_.count(root));
			}
		library_.end_scan();
		library_.look_at_disc_folders();
		library_.look_at_corrections();
	}
	for (const auto& [root, inside] : disks_of_) library_.set_disks_in(root, inside);
	// A scan that has not looked everywhere forgets nothing, also what has been missing for long.
	// (Nor one that left out a library folder a file may have been moved to, or could not open a file, which may be any that is gone.)
	if (result_.cancelled || unseen_ || !known_again_.with.shut_sizes.empty() || !result_.unlisted.empty() || !result_.unseen.empty() || !result_.skipped_roots.empty() || options_.only_root) library_.finish_changes(-1);
	// Nor what may be away and not deleted.
	else library_.finish_changes(kForgetAfter, [this](const std::string& root, const std::string& folder) { return away_(root, folder); }, keep);
	if (!scanned_roots_.empty()) library_.refresh_covers();
	change.done();
	// Playlists in the folders, now that the tracks they name are known; and only now that all of the
	// scan's own is kept, which no list anybody put there may undo.
	std::string fault;
	if (!result_.cancelled)
		for (const auto& [root, lists] : found_lists_) {
			if (gone_roots_.count(root)) continue;
			if (const std::string said = keep_found_playlists(library_, root, lists.root_path, lists.files, lists.unlisted); fault.empty()) fault = said;
		}
	if (!fault.empty()) throw DbError(fault);
}

ScanResult Scan::run() {
	const auto started = std::chrono::steady_clock::now();
	const Library::Bulk bulk(library_);
	library_.reread_without_artist();
	library_.begin_scan();
	began_ = (int64_t)std::time(nullptr);
	all_roots_ = library_.roots();
	for (const Library::Root& r : all_roots_) {
		known_again_.with.root_paths[r.id] = r.path;
		if (library_.partly_looked_at(r.id) || library_.looked_at(r.id) == 0) known_again_.with.roots_partly.insert(r.id);
	}
	alike_ = library_.sizes_and_times_of_several();
	find_disks();
	for (const Library::Root& root : all_roots_)
		if (!result_.cancelled && (!options_.only_root || root.id == options_.only_root)) look_through(root);
	if (!result_.cancelled && went_on(look_again())) {
		// Files that went missing in folders not scanned this time can turn up in the scanned ones too.
		std::unordered_set<int64_t> have;
		for (const Row& r : known_again_.rows) have.insert(r.id);
		for (const Library::MissingFile& m : library_.missing_files()) {
			if (have.count(m.id)) continue;
			Library::KnownFile k;
			k.id = m.id, k.size = m.size, k.mtime = m.mtime, k.missing = true, k.fingerprint = m.fingerprint, k.signature = m.signature, k.came = m.came, k.added = m.added, k.again = m.again;
			known_again_.rows.push_back(row_of(k, m.root, m.folder.empty() ? m.name : m.folder + "/" + m.name));
		}
		went_on(move_unread());
	}
	if (!result_.cancelled) {
		known_again_.begin_reading();
		read_files();
	}
	if (!result_.cancelled) {
		away_ = Away(disks_);                 // (reading takes its time, and folders come and go)
		for (Row& r : known_again_.rows)
			if (gone_roots_.count(r.root) && r.is == Is::Sought) r.is = Is::Left;
		if (unseen_ || !result_.unlisted.empty() || !result_.unseen.empty()) known_again_.with.unseen = true;
		known_again_.with.came_now = back_;
		for (const auto& [file, had_gone] : elsewhere_)
			if (had_gone) known_again_.with.came_now.insert(file);
		if (went_on(known_again_.decide())) {
			put_where_they_are();
			go_over_to_copies();
			for (File* f : known_again_.kept()) enqueue(*f);
			store_waiting();
			read_files();                         // (what corrections came to)
		}
	}
	if (!result_.cancelled) came_now();
	finish();
	result_.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	return std::move(result_);
}

}  // namespace

ScanResult scan(Library& library, const ScanOptions& options) { return Scan(library, options).run(); }

}  // namespace arietta
