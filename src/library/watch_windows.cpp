// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The folder watch for Windows, on ReadDirectoryChangesW. Unlike inotify, one watch takes in a
// folder with everything under it, so each library folder has one; the folders under it are
// still gone through (walk.h) when folders come and go, to count them as the Linux watch does.
// A system call cannot say of something removed whether it was a folder: a name that is not a
// file the scan reads counts as a change then (a scan too many is cheap).
#include "library/watch.h"

#include <windows.h>

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include "engine/windows_text.h"
#include "engine/m3u.h"
#include "library/probe.h"
#include "library/walk.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

constexpr DWORD kWhat = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
// WaitForMultipleObjects takes 64 at most; one is the wake-up.
constexpr size_t kMostRoots = MAXIMUM_WAIT_OBJECTS - 1;

// One library folder and everything under it.
struct Watched {
	std::string root;
	HANDLE folder = INVALID_HANDLE_VALUE;
	HANDLE done = nullptr;
	OVERLAPPED asked{};
	alignas(DWORD) char buffer[64 * 1024];

	~Watched() {
		if (folder != INVALID_HANDLE_VALUE) {
			CancelIoEx(folder, &asked);
			DWORD ignored = 0;
			GetOverlappedResult(folder, &asked, &ignored, TRUE);
			CloseHandle(folder);
		}
		if (done) CloseHandle(done);
	}

	bool open() {
		folder = CreateFileW(windows::wide(root).c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
		if (folder == INVALID_HANDLE_VALUE) return false;
		done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		return done && ask();
	}

	bool ask() {
		ResetEvent(done);
		asked = OVERLAPPED{};
		asked.hEvent = done;
		return ReadDirectoryChangesW(folder, buffer, sizeof buffer, TRUE, kWhat, nullptr, &asked, nullptr);
	}
};

// Whether a name the system reported (inside the library folder, with backslashes) matters to
// the scan; `folder_maybe`: it may be a folder that came, went or got another name.
bool matters(const std::wstring& inside, bool& folder_maybe, const std::string& root, DWORD action) {
	folder_maybe = false;
	const std::string path = windows::narrow(inside);
	size_t from = 0;
	for (;;) {
		const size_t end = path.find('\\', from);
		if (path[from] == '.') return false;      // a dot name, or something inside one
		if (end == std::string::npos) break;
		from = end + 1;
	}
	const std::string name = path.substr(from);
	std::error_code ec;
	if (is_audio_file(name) || is_image_file(name) || is_cue_file(name) || is_playlist_file(name)) {
		// What came or changed is there to be read (a watch may report a folder by the name it had
		// before it was moved out of the library).
		return action == FILE_ACTION_REMOVED || action == FILE_ACTION_RENAMED_OLD_NAME || fs::exists(fs::path(root) / fs::path(path), ec);
	}
	if (action == FILE_ACTION_REMOVED || action == FILE_ACTION_RENAMED_OLD_NAME) {
		folder_maybe = true;
		return true;
	}
	folder_maybe = fs::is_directory(fs::path(root) / fs::path(path), ec);
	return folder_maybe && action != FILE_ACTION_MODIFIED;
}

}  // namespace

struct FolderWatch::Impl {
	std::function<void()> changed;
	Options options;
	HANDLE wake = nullptr;
	std::thread thread;

	mutable std::mutex mutex;
	std::condition_variable settled;
	std::vector<std::string> roots;
	uint64_t asked = 0, done = 0;
	bool stop = false;
	State state;

	// The thread's own.
	std::vector<std::unique_ptr<Watched>> watched;
	std::vector<std::string> watched_roots, unreachable;

	// Opens a watch for every library folder that has none (and closes those of folders that are
	// no longer among them), and counts the folders.
	void walk() {
		std::vector<std::unique_ptr<Watched>> now;
		unreachable.clear();
		size_t refused = 0, folders = 0;
		const std::set<std::string> all(watched_roots.begin(), watched_roots.end());
		for (const std::string& root : watched_roots) {
			std::error_code ec;
			if (!fs::is_directory(root, ec)) {
				unreachable.push_back(root);
				continue;
			}
			std::unique_ptr<Watched> w;
			for (auto& old : watched)
				if (old && old->root == root) w = std::move(old);
			if (!w) {
				if (now.size() >= kMostRoots) {
					++refused;
					continue;
				}
				w = std::make_unique<Watched>();
				w->root = root;
				if (!w->open()) {
					unreachable.push_back(root);
					continue;
				}
			}
			now.push_back(std::move(w));
			std::set<std::string> others = all;
			others.erase(root);
			walk_folders(root, others, [&](const WalkedFolder&) {
				++folders;
				return true;
			});
		}
		watched = std::move(now);
		const std::lock_guard<std::mutex> lock(mutex);
		state.folders = folders;
		state.refused = refused;
		state.unreachable = unreachable.size();
	}

	// What one watch has to say. `again`: the folders have to be gone through anew.
	bool read_events(Watched& w, bool& again) {
		DWORD got = 0;
		if (!GetOverlappedResult(w.folder, &w.asked, &got, FALSE)) {
			// The folder itself went away (or its drive did).
			again = true;
			return true;
		}
		bool counts = false;
		if (got == 0) {
			// More happened than fitted into the buffer.
			again = counts = true;
		} else {
			for (DWORD at = 0;;) {
				const auto* event = (const FILE_NOTIFY_INFORMATION*)(w.buffer + at);
				const std::wstring inside(event->FileName, event->FileNameLength / sizeof(wchar_t));
				bool folder_maybe = false;
				if (!inside.empty() && matters(inside, folder_maybe, w.root, event->Action)) {
					counts = true;
					if (folder_maybe) again = true;
				}
				if (event->NextEntryOffset == 0) break;
				at += event->NextEntryOffset;
			}
		}
		if (!w.ask()) again = true;
		return counts;
	}

	void run() {
		bool pending = false;
		Clock::time_point first{}, last{}, looked = Clock::now();
		for (;;) {
			DWORD wait = INFINITE;
			const Clock::time_point now = Clock::now();
			const auto until = [&](Clock::time_point when) {
				const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(when - now).count();
				const DWORD w = ms < 0 ? 0 : ms > 3600000 ? 3600000 : (DWORD)ms + 1;
				if (wait == INFINITE || w < wait) wait = w;
			};
			if (pending) until(std::min(last + options.quiet, first + options.at_most));
			if (!unreachable.empty()) until(looked + options.look_again);
			std::vector<HANDLE> handles{wake};
			for (const auto& w : watched) handles.push_back(w->done);
			const DWORD which = WaitForMultipleObjects((DWORD)handles.size(), handles.data(), FALSE, wait);

			bool again = false, counts = false;
			uint64_t acting_on = 0;
			if (which == WAIT_OBJECT_0) {
				ResetEvent(wake);
				const std::lock_guard<std::mutex> lock(mutex);
				if (stop) break;
				if (asked != done) {
					watched_roots = roots;
					acting_on = asked;
					again = true;
				}
			}
			// Every watch that has something (not only the first the wait names).
			for (auto& w : watched)
				if (WaitForSingleObject(w->done, 0) == WAIT_OBJECT_0 && read_events(*w, again)) counts = true;
			if (!unreachable.empty() && Clock::now() - looked >= options.look_again) {
				looked = Clock::now();
				for (const std::string& root : unreachable) {
					std::error_code ec;
					if (fs::is_directory(root, ec)) again = counts = true;
				}
			}
			if (again) {
				// Folders came, went or got other names: every watch is opened anew. A watch holds
				// its folder open, and a library folder deleted meanwhile is only gone once that
				// is let go of; a watch opened anew also names what it reports by today's names.
				// (What changes in the moment between is seen by the scan this leads to.)
				watched.clear();
				walk();
				looked = Clock::now();
			}
			if (acting_on) {
				const std::lock_guard<std::mutex> lock(mutex);
				done = acting_on;
				settled.notify_all();
			}
			if (counts) {
				last = Clock::now();
				if (!pending) first = last;
				pending = true;
			}
			if (pending && (Clock::now() - last >= options.quiet || Clock::now() - first >= options.at_most)) {
				pending = false;
				// A library folder that was deleted says nothing of itself (what was in it did):
				// before the change is reported, the folders that are gone are known as gone.
				bool gone = false;
				for (auto& w : watched) {
					std::error_code ec;
					if (!fs::is_directory(w->root, ec)) gone = true;
				}
				if (gone) {
					watched.clear();
					walk();
					looked = Clock::now();
				}
				changed();
			}
		}
		watched.clear();
	}
};

FolderWatch::FolderWatch(std::function<void()> changed, Options options) : impl_(new Impl) {
	impl_->changed = std::move(changed);
	impl_->options = options;
	impl_->wake = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (impl_->wake) impl_->thread = std::thread([this] { impl_->run(); });
}

FolderWatch::~FolderWatch() {
	{
		const std::lock_guard<std::mutex> lock(impl_->mutex);
		impl_->stop = true;
	}
	if (impl_->thread.joinable()) {
		SetEvent(impl_->wake);
		impl_->thread.join();
	}
	if (impl_->wake) CloseHandle(impl_->wake);
}

bool FolderWatch::available() { return true; }

void FolderWatch::set_roots(std::vector<std::string> roots) {
	if (!impl_->thread.joinable()) return;
	{
		const std::lock_guard<std::mutex> lock(impl_->mutex);
		impl_->roots = std::move(roots);
		++impl_->asked;
	}
	SetEvent(impl_->wake);
}

void FolderWatch::wait_until_watching() {
	if (!impl_->thread.joinable()) return;
	std::unique_lock<std::mutex> lock(impl_->mutex);
	const uint64_t want = impl_->asked;
	impl_->settled.wait(lock, [&] { return impl_->done >= want || impl_->stop; });
}

FolderWatch::State FolderWatch::state() const {
	const std::lock_guard<std::mutex> lock(impl_->mutex);
	return impl_->state;
}

}  // namespace arietta
