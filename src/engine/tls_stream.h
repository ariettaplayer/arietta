// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An encrypted connection (TLS) to a device on the listener's network: a Chromecast takes
// orders on nothing else (cast.h). By OpenSSL, where the build has it (ARIETTA_HAVE_OPENSSL);
// without it, `connect` says so and gives nothing.
//
// **The device's certificate is not checked**: such devices make their own, signed by nobody a
// computer knows, for their address on a home network, which has no name to check against. So
// the encryption keeps others on the network from reading what is said, and does not prove
// which device is at the other end; that is what the device's address is taken for, as for
// every player on the network.
//
// The bytes go through the connection of net.h, with its time limits; OpenSSL only encrypts
// and decrypts them (in memory), so a connection that hangs never holds a thread for ever.
// One thread at a time uses it.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "engine/net.h"

namespace arietta {

class TlsStream {
public:
	// A connection with its handshake done; nothing, with the reason, if that failed in time.
	static std::unique_ptr<TlsStream> connect(const std::string& host, uint16_t port, int timeout_ms, std::string* error = nullptr);
	~TlsStream();
	TlsStream(const TlsStream&) = delete;
	TlsStream& operator=(const TlsStream&) = delete;

	// As net::Stream's: up to `n` bytes; 0: the other side has closed; -1: nothing within the
	// time, or the connection broke (`broken()` tells which).
	long read(void* to, size_t n, int timeout_ms);
	bool write_all(const void* from, size_t n, int timeout_ms);
	// Whether more has come over the connection (or it has ended) within the time. It does not
	// touch the encryption, so it may be asked while another thread writes. (What has come and
	// is not yet read is taken by a `read` with no time to wait.)
	bool readable(int timeout_ms) const;
	bool broken() const { return broken_; }
	std::string own_address() const { return tcp_.own_address(); }
	// A server's side, for tests: the connection someone made to us, with this certificate and
	// key (PEM); the handshake done.
	static std::unique_ptr<TlsStream> accept(net::Stream connection, const std::string& certificate, const std::string& key, int timeout_ms, std::string* error = nullptr);
	// A certificate and key made up for tests (PEM), for `accept`; with `host`, a certificate of
	// that name or address (its common name and its one alternative name), which a client checking
	// names takes.
	static bool make_certificate(std::string& certificate, std::string& key, const std::string& host = {});

private:
	TlsStream() = default;
	bool handshake(bool server, int timeout_ms, std::string* error);
	bool flush(int timeout_ms);                    // what OpenSSL has to send, onto the connection
	bool fill(int timeout_ms);                     // what came over the connection, to OpenSSL; false: nothing came, or it broke

	net::Stream tcp_;
	struct State;
	std::unique_ptr<State> s_;
	bool broken_ = false;
};

}  // namespace arietta
