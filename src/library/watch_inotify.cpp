// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The folder watch for Linux, on inotify.
#include "library/watch.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_set>

#include "library/probe.h"
#include "library/walk.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

// A file being written is "modified" until it is closed: that keeps the quiet moment from coming
// while a long copy is still under way.
constexpr uint32_t kMask = IN_CLOSE_WRITE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

}  // namespace

struct FolderWatch::Impl {
	std::function<void()> changed;
	Options options;
	int fd = -1, wake = -1, mounts = -1;
	std::thread thread;

	mutable std::mutex mutex;
	std::condition_variable settled;
	std::vector<std::string> roots;
	uint64_t asked = 0, done = 0;      // set_roots() calls, and how many of them the thread has acted on
	std::atomic<bool> stop{false};
	State state;

	// The thread's own.
	std::unordered_set<int> watches;
	std::vector<std::string> watched_roots, unreachable;
	std::string on;                    // mounted() when it was last looked at
	size_t refused = 0;

	void poke() {
		const uint64_t one = 1;
		[[maybe_unused]] const ssize_t n = ::write(wake, &one, sizeof one);
	}

	// Puts a watch on every folder of the roots and takes away the ones on folders that are no
	// longer among them.
	void walk() {
		std::unordered_set<int> now;
		unreachable.clear();
		refused = 0;
		const std::set<std::string> all(watched_roots.begin(), watched_roots.end());
		for (const std::string& root : watched_roots) {
			if (stop) return;
			std::error_code ec;
			if (!fs::is_directory(root, ec)) {
				unreachable.push_back(root);
				continue;
			}
			std::set<std::string> others = all;
			others.erase(root);
			bool root_gone = false;
			walk_folders(root, others, [&](const WalkedFolder& folder) {
				const int wd = inotify_add_watch(fd, folder.dir.c_str(), kMask);
				if (wd >= 0) now.insert(wd);
				else if (errno == ENOSPC || errno == ENOMEM) ++refused;
				// The folder went away in this very moment: nothing will say so later, since the
				// watch that would is the one that could not be placed.
				else if (folder.inside.empty()) root_gone = true;
				return !stop;
			});
			if (root_gone) unreachable.push_back(root);
		}
		for (const int wd : watches)
			if (!now.count(wd)) inotify_rm_watch(fd, wd);
		watches = std::move(now);
		const std::lock_guard<std::mutex> lock(mutex);
		state.folders = watches.size();
		state.refused = refused;
		state.unreachable = unreachable.size();
	}

	// The mounts the library's folders have to do with, as they are now.
	std::string mounted() {
		if (mounts < 0) return {};
		std::vector<std::string> folders;
		for (const std::string& root : watched_roots) {
			std::error_code ec;
			const fs::path real = fs::canonical(root, ec);
			folders.push_back(ec ? root : real.string());
		}
		std::string text;
		char piece[8192];
		::lseek(mounts, 0, SEEK_SET);
		for (ssize_t got; (got = ::read(mounts, piece, sizeof piece)) > 0;) text.append(piece, (size_t)got);
		return mounts_about(folders, text);
	}

	// Reads what the system has to say. `again`: the folders have to be gone through anew.
	bool read_events(bool& again) {
		bool counts = false;
		alignas(inotify_event) char buffer[16384];
		for (;;) {
			const ssize_t got = ::read(fd, buffer, sizeof buffer);
			if (got <= 0) break;
			for (ssize_t at = 0; at + (ssize_t)sizeof(inotify_event) <= got;) {
				const inotify_event* event = (const inotify_event*)(buffer + at);
				at += (ssize_t)sizeof(inotify_event) + event->len;
				if (event->mask & IN_Q_OVERFLOW) {
					// More happened than the system kept note of.
					again = counts = true;
					continue;
				}
				if (event->mask & IN_IGNORED) {
					watches.erase(event->wd);
					continue;
				}
				if (!watches.count(event->wd)) continue;      // from a watch that has been taken away since
				if (event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) {
					again = counts = true;
					continue;
				}
				const std::string_view name = event->len ? std::string_view(event->name) : std::string_view();
				if (name.empty() || name[0] == '.') continue;
				if (event->mask & IN_ISDIR) {
					// A folder came, went or was renamed: the watches have to follow.
					if (event->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)) again = counts = true;
				} else if (watched_name(name)) {
					counts = true;
				}
			}
		}
		return counts;
	}

	void run() {
		bool pending = false;
		Clock::time_point first{}, last{}, looked = Clock::now();
		for (;;) {
			int wait = -1;
			const Clock::time_point now = Clock::now();
			const auto until = [&](Clock::time_point when) {
				const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(when - now).count();
				const int w = ms < 0 ? 0 : ms > 3600000 ? 3600000 : (int)ms + 1;
				if (wait < 0 || w < wait) wait = w;
			};
			if (pending) until(std::min(last + options.quiet, first + options.at_most));
			if (!unreachable.empty()) until(looked + options.look_again);
			pollfd fds[3] = {{fd, POLLIN, 0}, {wake, POLLIN, 0}, {mounts, POLLPRI, 0}};      // (none: left out)
			if (::poll(fds, 3, wait) < 0 && errno != EINTR) break;

			bool again = false;
			uint64_t acting_on = 0;
			if (fds[1].revents & POLLIN) {
				uint64_t count;
				[[maybe_unused]] const ssize_t n = ::read(wake, &count, sizeof count);
				const std::lock_guard<std::mutex> lock(mutex);
				if (stop) break;
				if (asked != done) {
					watched_roots = roots;
					acting_on = asked;
					again = true;
				}
			}
			bool counts = false;
			if (fds[2].revents & (POLLPRI | POLLERR))
				if (std::string now_mounted = mounted(); now_mounted != on) {
					on = std::move(now_mounted);
					again = counts = true;
				}
			if (fds[0].revents & POLLIN) counts = read_events(again);
			if (!unreachable.empty() && Clock::now() - looked >= options.look_again) {
				looked = Clock::now();
				for (const std::string& root : unreachable) {
					std::error_code ec;
					if (fs::is_directory(root, ec)) again = counts = true;
				}
			}
			if (again) {
				if (acting_on) on = mounted();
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
				changed();
			}
		}
	}
};

FolderWatch::FolderWatch(std::function<void()> changed, Options options) : impl_(new Impl) {
	impl_->changed = std::move(changed);
	impl_->options = options;
	impl_->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	impl_->mounts = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
	impl_->wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (impl_->fd >= 0 && impl_->wake >= 0) impl_->thread = std::thread([this] { impl_->run(); });
	else impl_->state.failed = true;   // (the user's inotify instances used up, or no descriptors left)
}

FolderWatch::~FolderWatch() {
	stop();
	if (impl_->thread.joinable()) impl_->thread.join();
	if (impl_->mounts >= 0) ::close(impl_->mounts);
	if (impl_->fd >= 0) ::close(impl_->fd);
	if (impl_->wake >= 0) ::close(impl_->wake);
}

void FolderWatch::stop() {
	{
		const std::lock_guard<std::mutex> lock(impl_->mutex);
		impl_->stop = true;
		impl_->settled.notify_all();
	}
	if (impl_->wake >= 0) impl_->poke();
}

bool FolderWatch::available() { return true; }

void FolderWatch::set_roots(std::vector<std::string> roots) {
	if (!impl_->thread.joinable()) return;
	{
		const std::lock_guard<std::mutex> lock(impl_->mutex);
		impl_->roots = std::move(roots);
		++impl_->asked;
	}
	impl_->poke();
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
