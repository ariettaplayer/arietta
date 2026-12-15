// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// helper_process.h on POSIX systems: one socket of a pair is the helper's input and output.
#include "engine/helper_process.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>

extern char** environ;

namespace arietta {

struct HelperProcess::Impl {
	pid_t pid = -1;
	int fd = -1;
};

HelperProcess::HelperProcess() : impl_(std::make_unique<Impl>()) {}
HelperProcess::~HelperProcess() {
	if (impl_) stop(true);
}
HelperProcess::HelperProcess(HelperProcess&&) noexcept = default;
HelperProcess& HelperProcess::operator=(HelperProcess&&) noexcept = default;

bool HelperProcess::start(const std::string& program, const std::vector<std::string>& arguments) {
	stop(true);
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return false;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, pair[1], 0);
	posix_spawn_file_actions_adddup2(&actions, pair[1], 1);
	posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);      // libraries talk about odd files there
	std::vector<char*> argv{const_cast<char*>(program.c_str())};
	for (const std::string& a : arguments) argv.push_back(const_cast<char*>(a.c_str()));
	argv.push_back(nullptr);
	pid_t pid = -1;
	const int result = posix_spawnp(&pid, program.c_str(), &actions, nullptr, argv.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	close(pair[1]);
	if (result != 0) {
		close(pair[0]);
		return false;
	}
	impl_->pid = pid;
	impl_->fd = pair[0];
	return true;
}

bool HelperProcess::running() const { return impl_->pid > 0; }

bool HelperProcess::send(const void* data, size_t size) {
	const char* at = static_cast<const char*>(data);
	while (size > 0) {
		const ssize_t n = ::send(impl_->fd, at, size, MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		at += n;
		size -= (size_t)n;
	}
	return true;
}

long HelperProcess::take(char* to, size_t n) {
	if (impl_->fd < 0) return 0;
	pollfd p{impl_->fd, POLLIN, 0};
	if (poll(&p, 1, 0) <= 0 || !(p.revents & (POLLIN | POLLHUP | POLLERR))) return -1;
	const ssize_t got = recv(impl_->fd, to, n, 0);
	if (got < 0 && (errno == EINTR || errno == EAGAIN)) return -1;
	return got <= 0 ? 0 : (long)got;
}

size_t HelperProcess::waiting() const {
	int n = 0;
	return impl_->fd >= 0 && ioctl(impl_->fd, FIONREAD, &n) == 0 && n > 0 ? (size_t)n : 0;
}

void HelperProcess::stop(bool kill_it) {
	if (impl_->fd >= 0) close(impl_->fd);
	impl_->fd = -1;
	if (impl_->pid > 0) {
		int status = 0;
		bool ended = false;
		// A helper at rest ends when its input does; one that has not within two seconds is ended.
		for (int i = 0; !kill_it && i < 200 && !ended; ++i) {
			const pid_t r = waitpid(impl_->pid, &status, WNOHANG);
			if (r == impl_->pid || (r < 0 && errno != EINTR)) ended = true;
			else usleep(10000);
		}
		if (!ended) {
			kill(impl_->pid, SIGKILL);
			while (waitpid(impl_->pid, &status, 0) < 0 && errno == EINTR) {
			}
		}
	}
	impl_->pid = -1;
}

void HelperProcess::wait_any(const std::vector<HelperProcess*>& helpers, int timeout_ms) {
	std::vector<pollfd> waiting;
	for (const HelperProcess* h : helpers)
		if (h->impl_->fd >= 0) waiting.push_back({h->impl_->fd, POLLIN, 0});
	poll(waiting.data(), waiting.size(), timeout_ms);
}

std::string own_program_path() {
	std::error_code ec;
	const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
	return ec ? std::string() : self.generic_string();
}

}  // namespace arietta
