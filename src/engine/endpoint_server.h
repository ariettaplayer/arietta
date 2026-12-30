// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The endpoint's side of endpoint_protocol.h: waits for Arietta at its port, lets in who has its
// key (or types the figures it shows), and plays one sender's streams at a time through an output
// of its own (any of Arietta's: PipeWire, the direct way, WASAPI), with that output's own checks
// of the signal path, which it reports.
//
// - **The device's clock sets the pace**: the endpoint keeps no more than `lead_seconds` queued
//   at its output and reads the audio connection only as fast as that plays, so the sender waits
//   for it. So a pause or a jump never finds it stuck in a write.
// - **One sender at a time**: a sender that proves the key while another plays takes the endpoint
//   over; the other is told so, in words, and does not try again by itself.
// - **Only the local network** (10/8, 172.16/12, 192.168/16, 169.254/16, 127/8) is let in.
// - A sender that has said nothing for ten seconds is gone: what it was playing stops.
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/endpoint_protocol.h"

namespace arietta::endpoint {

class Server {
public:
	struct Options {
		std::string name;                      // what it is called on the network ("Living room")
		uint16_t port = kPort;
		bool only_here = false;                // reachable from this computer alone (tests)
		std::string keys_file;                 // its id and the keys of the senders it knows
		// Makes the output it plays to, for each sender that comes (null and the reason: none).
		std::function<std::unique_ptr<Output>(std::string* why)> make_output;
		// What it has to tell whoever runs it: the figures, who came, what went wrong.
		std::function<void(const std::string&)> say;
		double lead_seconds = 0.5;
		int quiet_ms = 10000;                  // a sender that says nothing for so long is gone
		int pause_after_welcome_ms = 0;        // tests: a moment between a sender's welcome and its session's start
	};

	explicit Server(Options options);
	~Server();
	Server(const Server&) = delete;
	Server& operator=(const Server&) = delete;

	// Listens, reads its keys (making its id the first time) and makes figures.
	bool start(std::string* error);
	void stop();
	uint16_t port() const { return listener_.port(); }
	const Id& id() const { return id_; }
	std::string figures() const;
	// Whether a sender is in (tests).
	bool busy() const;
	// How many handshakes' threads are kept now, under way or not yet let go of (for tests).
	size_t greeters_kept() const;

private:
	class Session;
	void accept_loop();
	void greet(net::Stream s);
	bool load_keys(std::string* error);
	bool save_keys();
	void new_figures();
	void tell(const std::string& words) const;

	Options options_;
	net::Listener listener_;
	Id id_{};
	std::thread accepting_;
	std::atomic<bool> stopping_{false};
	std::atomic<int> greeting_{0};             // handshakes under way

	// Held while a sender takes the endpoint, from ending the session before to the start of its own: one
	// after the other, however many come at once. (Before mutex_.)
	std::mutex taking_;
	mutable std::mutex mutex_;                 // everything below
	struct Known {
		Key key{};
		std::string name;
	};
	std::map<Id, Known> keys_;
	std::string figures_;
	int wrong_ = 0;
	int64_t shut_until_ms_ = 0;                // pairing shut until then (or for good, -1)
	std::shared_ptr<Session> session_;
	// The handshakes' threads. One that is over is let go of when the next connection comes
	// (`over` is set as its last deed), so that an endpoint left running keeps none of them: kept
	// until it stopped, each connection ever made left a thread's remains, and some tens of
	// thousands of them, which anybody on the network can make in a minute, ended the endpoint.
	struct Greeter {
		std::thread thread;
		std::string from;              // the address of who came
		std::shared_ptr<std::atomic<bool>> over = std::make_shared<std::atomic<bool>>(false);
	};
	std::vector<Greeter> greeters_;
};

// Whether an IPv4 address ("192.168.1.20") is one of the local network's, or this computer's.
bool local_address(const std::string& address);

}  // namespace arietta::endpoint
