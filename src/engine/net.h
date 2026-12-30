// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The little of a network that playing to a network player needs: connections that are opened
// to another computer and connections that are waited for, and single packets sent to everybody
// on the local network ("who is there?"). Every wait has a limit; nothing here blocks for ever.
//
// Implemented for POSIX systems (net_posix.cpp) and Windows (net_windows.cpp).
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace arietta::net {

// A look at the network that is wanted no longer (the listener typed another address, the program
// ends) is given up: while a GiveUp stands, the thread that made it waits for nothing here (a
// connection, something to read or to write, a packet) longer than a twentieth of a second after
// `asked` has become true, and gets what it would get when the time is up. The threads that one
// starts have none of it, and the system's own look for a computer's name is waited for all the same.
class GiveUp {
public:
	explicit GiveUp(const std::atomic<bool>& asked);
	~GiveUp();
	GiveUp(const GiveUp&) = delete;
	GiveUp& operator=(const GiveUp&) = delete;

private:
	const std::atomic<bool>* before_;
};
// Whether this thread has been asked to give up: what waits again and again until a time of its own must look.
bool given_up();
// Of the `left_ms` still to be waited (below 0: for ever), how much this thread waits before it looks again.
int one_wait(int left_ms);

// A socket as the system knows it (a file descriptor, or a Windows SOCKET); -1: none.
using Socket = std::intptr_t;

// One connection. It is closed when the object goes.
class Stream {
public:
	Stream() = default;
	explicit Stream(Socket fd) : fd_(fd) {}
	~Stream() { close(); }
	Stream(Stream&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
	Stream& operator=(Stream&& other) noexcept;
	Stream(const Stream&) = delete;
	Stream& operator=(const Stream&) = delete;

	bool valid() const { return fd_ >= 0; }
	void close();
	// Ends the connection for both sides and leaves the object as it is: another thread that reads or
	// writes on it sees at once that it is over (which close() must not be used for).
	void hang_up() const;
	// Says that nothing more is sent, reads away what the other side still sends (for at most
	// `timeout_ms`, or until it leaves), then closes. A socket closed with what the other side
	// sent still unread ends with a reset, and Windows then throws away what was written to it
	// that the other side had not read yet: an answer written without reading the question (a
	// "busy") must leave this way to arrive.
	void finish(int timeout_ms);
	// Up to `n` bytes. 0: the other side has closed. -1: nothing came within the time, or the
	// connection broke.
	long read(void* to, size_t n, int timeout_ms);
	// Whether something has come to be read (or the other side has closed) within the time.
	bool readable(int timeout_ms) const;
	// Whether the other side has closed the connection, or it broke, with nothing left to be read.
	// Does not wait, and takes nothing of what is there.
	bool ended() const;
	// All of it, or false (the other side stopped taking it for longer than the time, or left).
	bool write_all(const void* from, size_t n, int timeout_ms);
	// As much of it as the other side takes now: how many bytes; 0 if it took none within the
	// time (it may yet: a player that is paused reads nothing); -1 if the connection is gone.
	long write_some(const void* from, size_t n, int timeout_ms);
	// How many bytes of what was written the other side's computer has not confirmed yet: on their way,
	// or held on this side for a network that is slower than they come. 0 where the system does not say.
	size_t unconfirmed() const;
	// This computer's address as the other side sees it ("192.168.1.20"), and the other side's.
	std::string own_address() const;
	std::string peer_address() const;

private:
	Socket fd_ = -1;
};

// A connection to `host` (a name or an address). Invalid, with the reason, if none could be made in time.
Stream connect_to(const std::string& host, uint16_t port, int timeout_ms, std::string* error = nullptr);

// Waits for others to connect, on every address this computer has.
class Listener {
public:
	Listener() = default;
	~Listener() { close(); }
	Listener(const Listener&) = delete;
	Listener& operator=(const Listener&) = delete;

	// `port` 0: any free one. `only_here`: reachable from this computer alone (for tests).
	bool listen(uint16_t port, std::string* error = nullptr, bool only_here = false);
	bool listening() const { return fd_ >= 0; }
	uint16_t port() const { return port_; }
	// The next one who connects; invalid if nobody did within the time.
	Stream accept(int timeout_ms);
	void close();

private:
	Socket fd_ = -1;
	uint16_t port_ = 0;
};

// Single packets, to one address or to everybody who listens on a group address.
class Packets {
public:
	Packets() = default;
	~Packets() { close(); }
	Packets(const Packets&) = delete;
	Packets& operator=(const Packets&) = delete;

	// `port` 0: any free one. A fixed one lets a firewall be told which answers to let in.
	// `shared`: a port other programs listen at as well (multicast DNS's 5353), each getting
	// what comes to the group.
	// `alone`: no other socket may have the port meanwhile (where SO_REUSEADDR would let one).
	bool open(uint16_t port, std::string* error = nullptr, bool shared = false, bool alone = false);
	// Takes what is sent to a group address ("224.0.0.251") on the network of this computer's
	// address `through`.
	bool join(const std::string& group, const std::string& through);
	// `through`: the address of this computer whose network the packet is to go out on (for a
	// group address; empty: the system's choice).
	bool send(const std::string& to, uint16_t port, const std::string& data, const std::string& through = {});
	// The next packet and who sent it; false if none came within the time.
	// `from_port`, where given: the port it came from (an answer goes back there).
	bool receive(std::string& data, std::string& from, int timeout_ms, uint16_t* from_port = nullptr);
	// The port it was given (0 while it is not open).
	uint16_t port() const;
	void close();

private:
	Socket fd_ = -1;
};

// The addresses this computer has on its networks ("192.168.1.20"), without the one that only
// means "this computer itself".
std::vector<std::string> own_addresses();

// Of these, the one this computer reaches the outside by, or "" (nothing is sent to find it out): the one
// other devices on its network reach it at, where it has others for virtual machines and the like.
std::string outward_address();

}  // namespace arietta::net
