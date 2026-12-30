// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/net.h"

#include <chrono>

#include <cerrno>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace arietta::net {

namespace {

void say(std::string* error, const std::string& what) {
	if (error) *error = what;
}

bool wait_for(Socket fd, short what, int timeout_ms) {
	pollfd p{(int)fd, what, 0};
	for (int left = timeout_ms; !given_up();) {
		const int now = one_wait(left);
		const int r = ::poll(&p, 1, now);
		if (r < 0 && errno == EINTR) continue;
		if (r == 0 && now != left) {
			if (left > 0) left -= now;
			continue;
		}
		return r > 0 && (p.revents & (what | POLLHUP | POLLERR)) != 0;
	}
	return false;
}

std::string text_of(const sockaddr_in& a) {
	char text[INET_ADDRSTRLEN] = "";
	::inet_ntop(AF_INET, &a.sin_addr, text, sizeof text);
	return text;
}

}  // namespace

Stream& Stream::operator=(Stream&& other) noexcept {
	if (this != &other) {
		close();
		fd_ = other.fd_;
		other.fd_ = -1;
	}
	return *this;
}

void Stream::close() {
	if (fd_ >= 0) ::close((int)fd_);
	fd_ = -1;
}

void Stream::hang_up() const {
	if (fd_ >= 0) ::shutdown((int)fd_, SHUT_RDWR);
}

void Stream::finish(int timeout_ms) {
	if (fd_ < 0) return;
	::shutdown((int)fd_, SHUT_WR);
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	char away[4096];
	for (size_t taken = 0; taken < (64u << 10);) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		if (left <= 0) break;
		const long n = read(away, sizeof away, (int)left);
		if (n <= 0) break;
		taken += (size_t)n;
	}
	close();
}

long Stream::read(void* to, size_t n, int timeout_ms) {
	if (fd_ < 0) return -1;
	if (!wait_for(fd_, POLLIN, timeout_ms)) return -1;
	for (;;) {
		const ssize_t got = ::recv(fd_, to, n, 0);
		if (got < 0 && errno == EINTR) continue;
		return got < 0 ? -1 : (long)got;
	}
}

bool Stream::readable(int timeout_ms) const { return fd_ >= 0 && wait_for(fd_, POLLIN, timeout_ms); }

bool Stream::ended() const {
	if (fd_ < 0) return true;
	char one;
	ssize_t got;
	do got = ::recv(fd_, &one, 1, MSG_PEEK | MSG_DONTWAIT);
	while (got < 0 && errno == EINTR);
	return got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK);
}

size_t Stream::unconfirmed() const {
	int bytes = 0;
#if defined(__linux__)
	if (fd_ < 0 || ::ioctl(fd_, TIOCOUTQ, &bytes) != 0) return 0;      // (a socket's SIOCOUTQ)
#elif defined(FIONWRITE)
	if (fd_ < 0 || ::ioctl(fd_, FIONWRITE, &bytes) != 0) return 0;
#elif defined(SO_NWRITE)
	socklen_t length = sizeof bytes;
	if (fd_ < 0 || ::getsockopt(fd_, SOL_SOCKET, SO_NWRITE, &bytes, &length) != 0) return 0;
#endif
	return bytes > 0 ? (size_t)bytes : 0;
}

bool Stream::write_all(const void* from, size_t n, int timeout_ms) {
	const char* at = (const char*)from;
	while (n > 0) {
		if (fd_ < 0 || !wait_for(fd_, POLLOUT, timeout_ms)) return false;
		const ssize_t sent = ::send(fd_, at, n, MSG_NOSIGNAL);
		if (sent < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		if (sent <= 0) return false;
		at += sent;
		n -= (size_t)sent;
	}
	return true;
}

long Stream::write_some(const void* from, size_t n, int timeout_ms) {
	if (fd_ < 0) return -1;
	pollfd p{(int)fd_, POLLOUT, 0};
	int r;
	do r = ::poll(&p, 1, timeout_ms);
	while (r < 0 && errno == EINTR);
	if (r == 0) return 0;
	if (r < 0 || (p.revents & (POLLHUP | POLLERR))) return -1;
	const ssize_t sent = ::send(fd_, from, n, MSG_NOSIGNAL);
	if (sent < 0) return errno == EINTR || errno == EAGAIN ? 0 : -1;
	return (long)sent;
}

std::string Stream::own_address() const {
	sockaddr_in a{};
	socklen_t length = sizeof a;
	return fd_ >= 0 && ::getsockname(fd_, (sockaddr*)&a, &length) == 0 ? text_of(a) : std::string();
}

std::string Stream::peer_address() const {
	sockaddr_in a{};
	socklen_t length = sizeof a;
	return fd_ >= 0 && ::getpeername(fd_, (sockaddr*)&a, &length) == 0 ? text_of(a) : std::string();
}

Stream connect_to(const std::string& host, uint16_t port, int timeout_ms, std::string* error) {
	if (given_up()) {
		say(error, host + " was asked no longer");
		return Stream();
	}
	addrinfo hints{};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* found = nullptr;
	if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || !found) {
		say(error, "there is no computer called " + host);
		return Stream();
	}
	const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		::freeaddrinfo(found);
		say(error, std::strerror(errno));
		return Stream();
	}
	const int r = ::connect(fd, found->ai_addr, found->ai_addrlen);
	::freeaddrinfo(found);
	bool ok = r == 0;
	if (!ok && errno == EINPROGRESS && wait_for(fd, POLLOUT, timeout_ms)) {
		int failed = 0;
		socklen_t length = sizeof failed;
		ok = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &failed, &length) == 0 && failed == 0;
		if (!ok) errno = failed;
	} else if (!ok && errno == EINPROGRESS) {
		errno = ETIMEDOUT;
	}
	if (!ok) {
		say(error, host + " did not answer (" + std::strerror(errno) + ")");
		::close(fd);
		return Stream();
	}
	const int on = 1;
	::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
	return Stream(fd);
}

bool Listener::listen(uint16_t port, std::string* error, bool only_here) {
	close();
	const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		say(error, std::strerror(errno));
		return false;
	}
	const int on = 1;
	::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(only_here ? INADDR_LOOPBACK : INADDR_ANY);
	if (::bind(fd, (sockaddr*)&a, sizeof a) != 0 || ::listen(fd, 8) != 0) {
		say(error, std::string("port ") + std::to_string(port) + " of this computer cannot be used (" + std::strerror(errno) + ")");
		::close(fd);
		return false;
	}
	socklen_t length = sizeof a;
	::getsockname(fd, (sockaddr*)&a, &length);
	fd_ = fd;
	port_ = ntohs(a.sin_port);
	return true;
}

Stream Listener::accept(int timeout_ms) {
	if (fd_ < 0 || !wait_for(fd_, POLLIN, timeout_ms)) return Stream();
	const int fd = ::accept4((int)fd_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (fd < 0) return Stream();
	const int on = 1;
	::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
	return Stream(fd);
}

void Listener::close() {
	if (fd_ >= 0) ::close((int)fd_);
	fd_ = -1;
	port_ = 0;
}

bool Packets::open(uint16_t port, std::string* error, bool shared, bool alone) {
	close();
	const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		say(error, std::strerror(errno));
		return false;
	}
	const int on = 1;
	if (!alone) ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
	if (shared) ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if (::bind(fd, (sockaddr*)&a, sizeof a) != 0) {
		say(error, std::string("port ") + std::to_string(port) + " of this computer cannot be used (" + std::strerror(errno) + ")");
		::close(fd);
		return false;
	}
	const unsigned char hops = 2;
	::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &hops, sizeof hops);
	fd_ = fd;
	return true;
}

uint16_t Packets::port() const {
	sockaddr_in a{};
	socklen_t length = sizeof a;
	return fd_ >= 0 && ::getsockname(fd_, (sockaddr*)&a, &length) == 0 ? ntohs(a.sin_port) : 0;
}

bool Packets::join(const std::string& group, const std::string& through) {
	if (fd_ < 0) return false;
	ip_mreq m{};
	if (::inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr) != 1) return false;
	if (through.empty()) m.imr_interface.s_addr = htonl(INADDR_ANY);
	else if (::inet_pton(AF_INET, through.c_str(), &m.imr_interface) != 1) return false;
	return ::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) == 0;
}

bool Packets::send(const std::string& to, uint16_t port, const std::string& data, const std::string& through) {
	if (fd_ < 0) return false;
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	if (::inet_pton(AF_INET, to.c_str(), &a.sin_addr) != 1) return false;
	if (!through.empty()) {
		in_addr out{};
		if (::inet_pton(AF_INET, through.c_str(), &out) == 1) ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &out, sizeof out);
	}
	return ::sendto(fd_, data.data(), data.size(), 0, (sockaddr*)&a, sizeof a) == (ssize_t)data.size();
}

bool Packets::receive(std::string& data, std::string& from, int timeout_ms, uint16_t* from_port) {
	if (fd_ < 0 || !wait_for(fd_, POLLIN, timeout_ms)) return false;
	char buffer[8192];
	sockaddr_in a{};
	socklen_t length = sizeof a;
	const ssize_t got = ::recvfrom(fd_, buffer, sizeof buffer, 0, (sockaddr*)&a, &length);
	if (got < 0) return false;
	data.assign(buffer, (size_t)got);
	from = text_of(a);
	if (from_port) *from_port = ntohs(a.sin_port);
	return true;
}

void Packets::close() {
	if (fd_ >= 0) ::close((int)fd_);
	fd_ = -1;
}

std::string outward_address() {
	// A socket for packets that is told where they would go: the system chooses the address they would leave
	// from. (192.0.2.1 is set aside for examples, and nobody's.)
	const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return {};
	sockaddr_in to{};
	to.sin_family = AF_INET;
	to.sin_port = htons(9);
	::inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
	sockaddr_in mine{};
	socklen_t length = sizeof mine;
	const bool known = ::connect(fd, (const sockaddr*)&to, sizeof to) == 0 && ::getsockname(fd, (sockaddr*)&mine, &length) == 0;
	::close(fd);
	return known ? text_of(mine) : std::string();
}

std::vector<std::string> own_addresses() {
	std::vector<std::string> out;
	ifaddrs* all = nullptr;
	if (::getifaddrs(&all) != 0) return out;
	for (const ifaddrs* i = all; i; i = i->ifa_next) {
		if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
		out.push_back(text_of(*(const sockaddr_in*)i->ifa_addr));
	}
	::freeifaddrs(all);
	return out;
}

}  // namespace arietta::net
