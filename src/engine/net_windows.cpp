// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// net.h on Windows (Winsock). Differences from POSIX that matter here: sockets are not file
// descriptors and must be started for (WSAStartup); "address in use" works another way, so no
// socket here asks to share its port (SO_REUSEADDR on Windows lets one program take another's
// port), and the listener asks for its port alone; a failed connection in progress is seen by
// select() and not by every version of WSAPoll, so select() it is (one socket at a time).
#include "engine/net.h"

#include <chrono>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mswsock.h>

#include <algorithm>
#include <string>

#include "engine/windows_text.h"

namespace arietta::net {

namespace {

void started() {
	static const bool once = [] {
		WSADATA data;
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	(void)once;
}

void say(std::string* error, const std::string& what) {
	if (error) *error = what;
}

std::string last_error() { return windows::error_text((unsigned long)WSAGetLastError()); }

SOCKET s(Socket fd) { return (SOCKET)fd; }

enum Want { Read, Write };

// True when the socket is ready for what is wanted, or has failed (the call that follows says which).
bool wait_for(Socket fd, Want what, int timeout_ms) {
	for (int left = timeout_ms; !given_up();) {
		fd_set ready, failed;
		FD_ZERO(&ready);
		FD_ZERO(&failed);
		FD_SET(s(fd), &ready);
		FD_SET(s(fd), &failed);
		const int now = one_wait(left);
		timeval limit{now / 1000, (now % 1000) * 1000};
		const int r = ::select(0, what == Read ? &ready : nullptr, what == Write ? &ready : nullptr, &failed, now < 0 ? nullptr : &limit);
		if (r == 0 && now != left) {
			if (left > 0) left -= now;
			continue;
		}
		return r > 0;
	}
	return false;
}

bool would_block() {
	const int e = WSAGetLastError();
	return e == WSAEWOULDBLOCK || e == WSAEINTR;
}

std::string text_of(const sockaddr_in& a) {
	char text[INET_ADDRSTRLEN] = "";
	::inet_ntop(AF_INET, &a.sin_addr, text, sizeof text);
	return text;
}

Socket new_socket(int type) {
	started();
	const SOCKET fd = ::WSASocketW(AF_INET, type, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
	if (fd == INVALID_SOCKET) return -1;
	u_long on = 1;
	::ioctlsocket(fd, FIONBIO, &on);
	return (Socket)fd;
}

void no_delay(Socket fd) {
	const BOOL on = TRUE;
	::setsockopt(s(fd), IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof on);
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
	if (fd_ >= 0) ::closesocket(s(fd_));
	fd_ = -1;
}

void Stream::hang_up() const {
	if (fd_ >= 0) ::shutdown(s(fd_), SD_BOTH);
}

void Stream::finish(int timeout_ms) {
	if (fd_ < 0) return;
	::shutdown(s(fd_), SD_SEND);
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
	if (!wait_for(fd_, Read, timeout_ms)) return -1;
	const int got = ::recv(s(fd_), (char*)to, (int)std::min<size_t>(n, 1u << 30), 0);
	return got < 0 ? -1 : (long)got;
}

bool Stream::readable(int timeout_ms) const { return fd_ >= 0 && wait_for(fd_, Read, timeout_ms); }

bool Stream::ended() const {
	if (fd_ < 0) return true;
	char one;                                      // (the socket never blocks: new_socket, accept)
	const int got = ::recv(s(fd_), &one, 1, MSG_PEEK);
	return got == 0 || (got < 0 && !would_block());
}

size_t Stream::unconfirmed() const { return 0; }       // (Windows does not say it in a simple way)

bool Stream::write_all(const void* from, size_t n, int timeout_ms) {
	const char* at = (const char*)from;
	while (n > 0) {
		if (fd_ < 0 || !wait_for(fd_, Write, timeout_ms)) return false;
		const int sent = ::send(s(fd_), at, (int)std::min<size_t>(n, 1u << 30), 0);
		if (sent < 0 && would_block()) continue;
		if (sent <= 0) return false;
		at += sent;
		n -= (size_t)sent;
	}
	return true;
}

long Stream::write_some(const void* from, size_t n, int timeout_ms) {
	if (fd_ < 0) return -1;
	if (!wait_for(fd_, Write, timeout_ms)) return 0;
	const int sent = ::send(s(fd_), (const char*)from, (int)std::min<size_t>(n, 1u << 30), 0);
	if (sent < 0) return would_block() ? 0 : -1;
	return (long)sent;
}

std::string Stream::own_address() const {
	sockaddr_in a{};
	int length = sizeof a;
	return fd_ >= 0 && ::getsockname(s(fd_), (sockaddr*)&a, &length) == 0 ? text_of(a) : std::string();
}

std::string Stream::peer_address() const {
	sockaddr_in a{};
	int length = sizeof a;
	return fd_ >= 0 && ::getpeername(s(fd_), (sockaddr*)&a, &length) == 0 ? text_of(a) : std::string();
}

Stream connect_to(const std::string& host, uint16_t port, int timeout_ms, std::string* error) {
	if (given_up()) {
		say(error, host + " was asked no longer");
		return Stream();
	}
	started();
	addrinfo hints{};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* found = nullptr;
	if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || !found) {
		say(error, "there is no computer called " + host);
		return Stream();
	}
	const Socket fd = new_socket(SOCK_STREAM);
	if (fd < 0) {
		::freeaddrinfo(found);
		say(error, last_error());
		return Stream();
	}
	const int r = ::connect(s(fd), found->ai_addr, (int)found->ai_addrlen);
	::freeaddrinfo(found);
	bool ok = r == 0;
	std::string why;
	if (!ok && WSAGetLastError() == WSAEWOULDBLOCK) {
		if (wait_for(fd, Write, timeout_ms)) {
			// Connected, or failed: select() says "something is wrong" of the latter alone.
			fd_set done;
			FD_ZERO(&done);
			FD_SET(s(fd), &done);
			timeval at_once{0, 0};
			int code = 0;
			int length = sizeof code;
			::getsockopt(s(fd), SOL_SOCKET, SO_ERROR, (char*)&code, &length);
			ok = code == 0 && ::select(0, nullptr, &done, nullptr, &at_once) > 0;
			if (!ok) why = windows::error_text((unsigned long)(code ? code : WSAECONNREFUSED));
		} else {
			why = windows::error_text(WSAETIMEDOUT);
		}
	} else if (!ok) {
		why = last_error();
	}
	if (!ok) {
		say(error, host + " did not answer (" + why + ")");
		::closesocket(s(fd));
		return Stream();
	}
	no_delay(fd);
	return Stream(fd);
}

bool Listener::listen(uint16_t port, std::string* error, bool only_here) {
	close();
	const Socket fd = new_socket(SOCK_STREAM);
	if (fd < 0) {
		say(error, last_error());
		return false;
	}
	const BOOL on = TRUE;
	::setsockopt(s(fd), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&on, sizeof on);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(only_here ? INADDR_LOOPBACK : INADDR_ANY);
	if (::bind(s(fd), (sockaddr*)&a, sizeof a) != 0 || ::listen(s(fd), 8) != 0) {
		say(error, std::string("port ") + std::to_string(port) + " of this computer cannot be used (" + last_error() + ")");
		::closesocket(s(fd));
		return false;
	}
	int length = sizeof a;
	::getsockname(s(fd), (sockaddr*)&a, &length);
	fd_ = fd;
	port_ = ntohs(a.sin_port);
	return true;
}

Stream Listener::accept(int timeout_ms) {
	if (fd_ < 0 || !wait_for(fd_, Read, timeout_ms)) return Stream();
	const SOCKET fd = ::accept(s(fd_), nullptr, nullptr);
	if (fd == INVALID_SOCKET) return Stream();
	// A socket taken from a listener that does not block does not block either; said again all the same.
	u_long on = 1;
	::ioctlsocket(fd, FIONBIO, &on);
	SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0);
	no_delay((Socket)fd);
	return Stream((Socket)fd);
}

void Listener::close() {
	if (fd_ >= 0) ::closesocket(s(fd_));
	fd_ = -1;
	port_ = 0;
}

bool Packets::open(uint16_t port, std::string* error, bool shared, bool) {
	close();
	const Socket fd = new_socket(SOCK_DGRAM);
	if (fd < 0) {
		say(error, last_error());
		return false;
	}
	// (Only for a port that is everybody's: elsewhere it would let one program take another's; so
	// a port is had alone here without asking.)
	if (shared) {
		const BOOL on = TRUE;
		::setsockopt(s(fd), SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof on);
	}
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if (::bind(s(fd), (sockaddr*)&a, sizeof a) != 0) {
		say(error, std::string("port ") + std::to_string(port) + " of this computer cannot be used (" + last_error() + ")");
		::closesocket(s(fd));
		return false;
	}
	const DWORD hops = 2;
	::setsockopt(s(fd), IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&hops, sizeof hops);
	// A packet that finds nobody at the other end must not make the next receive fail.
	BOOL report = FALSE;
	DWORD returned = 0;
	::WSAIoctl(s(fd), SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &returned, nullptr, nullptr);
	fd_ = fd;
	return true;
}

uint16_t Packets::port() const {
	sockaddr_in a{};
	int length = sizeof a;
	return fd_ >= 0 && ::getsockname(s(fd_), (sockaddr*)&a, &length) == 0 ? ntohs(a.sin_port) : 0;
}

bool Packets::join(const std::string& group, const std::string& through) {
	if (fd_ < 0) return false;
	ip_mreq m{};
	if (::inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr) != 1) return false;
	if (through.empty()) m.imr_interface.s_addr = htonl(INADDR_ANY);
	else if (::inet_pton(AF_INET, through.c_str(), &m.imr_interface) != 1) return false;
	return ::setsockopt(s(fd_), IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char*)&m, sizeof m) == 0;
}

bool Packets::send(const std::string& to, uint16_t port, const std::string& data, const std::string& through) {
	if (fd_ < 0) return false;
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	if (::inet_pton(AF_INET, to.c_str(), &a.sin_addr) != 1) return false;
	if (!through.empty()) {
		in_addr out{};
		if (::inet_pton(AF_INET, through.c_str(), &out) == 1) ::setsockopt(s(fd_), IPPROTO_IP, IP_MULTICAST_IF, (const char*)&out, sizeof out);
	}
	return ::sendto(s(fd_), data.data(), (int)data.size(), 0, (sockaddr*)&a, sizeof a) == (int)data.size();
}

bool Packets::receive(std::string& data, std::string& from, int timeout_ms, uint16_t* from_port) {
	if (fd_ < 0 || !wait_for(fd_, Read, timeout_ms)) return false;
	char buffer[8192];
	sockaddr_in a{};
	int length = sizeof a;
	const int got = ::recvfrom(s(fd_), buffer, sizeof buffer, 0, (sockaddr*)&a, &length);
	if (got < 0) return false;
	data.assign(buffer, (size_t)got);
	from = text_of(a);
	if (from_port) *from_port = ntohs(a.sin_port);
	return true;
}

void Packets::close() {
	if (fd_ >= 0) ::closesocket(s(fd_));
	fd_ = -1;
}

std::string outward_address() {
	// A socket for packets that is told where they would go: the system chooses the address they would leave
	// from. (192.0.2.1 is set aside for examples, and nobody's.)
	const SOCKET fd = ::socket(AF_INET, SOCK_DGRAM, 0);
	if (fd == INVALID_SOCKET) return {};
	sockaddr_in to{};
	to.sin_family = AF_INET;
	to.sin_port = htons(9);
	::inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
	sockaddr_in mine{};
	int length = sizeof mine;
	const bool known = ::connect(fd, (const sockaddr*)&to, sizeof to) == 0 && ::getsockname(fd, (sockaddr*)&mine, &length) == 0;
	::closesocket(fd);
	return known ? text_of(mine) : std::string();
}

std::vector<std::string> own_addresses() {
	std::vector<std::string> out;
	ULONG size = 16 * 1024;
	std::string memory;
	for (int tries = 0; tries < 4; ++tries) {
		memory.assign(size, '\0');
		const ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
		                                     (IP_ADAPTER_ADDRESSES*)memory.data(), &size);
		if (r == ERROR_BUFFER_OVERFLOW) continue;
		if (r != NO_ERROR) return out;
		for (auto* a = (const IP_ADAPTER_ADDRESSES*)memory.data(); a; a = a->Next) {
			if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
			for (auto* u = a->FirstUnicastAddress; u; u = u->Next)
				if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) out.push_back(text_of(*(const sockaddr_in*)u->Address.lpSockaddr));
		}
		return out;
	}
	return out;
}

}  // namespace arietta::net
