// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The one door of this program on the network: a port at which it waits for whoever is to
// fetch something from it. A network player comes for its stream (upnp_output.h), a phone's
// browser for the remote control (the app). **One port for all of it**, so that a firewall is
// told one number once.
//
// Whoever has something to give says under which beginning of an address it is asked for
// (`answer`). Each asking is answered on a thread of its own, since a stream is given for as
// long as the music plays.
#include <atomic>
#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "engine/http_lite.h"
#include "engine/net.h"

namespace arietta {

class LanDoor {
public:
	using Handler = std::function<void(net::Stream& connection, const HttpRequest& request)>;

	// The door at a port: opened now if this program has none there yet, else the one there is.
	// Port 0: a door of its own at any port (several at once, for tests). Null, with the reason
	// in `error`, if the port cannot be had (another program has it).
	// `only_here`: for callers on this computer alone.
	static std::shared_ptr<LanDoor> open(uint16_t port, bool only_here = false, std::string* error = nullptr);
	~LanDoor();
	LanDoor(const LanDoor&) = delete;
	LanDoor& operator=(const LanDoor&) = delete;

	uint16_t port() const { return port_; }

	// What is asked for under `prefix` ("/stream/") goes to `handler`, for as long as what this
	// returns is kept; of several that fit, the longest wins. Letting go of it waits until no
	// call of the handler runs any more: a handler must end soon once its owner wants that.
	// What nobody answers is answered "not here" (404).
	std::shared_ptr<void> answer(std::string prefix, Handler handler);

private:
	struct Entry {
		std::string prefix;
		Handler handler;
		int running = 0;
		bool gone = false;
	};
	struct Call {
		std::thread thread;
		std::string from;              // the address of who came
		std::atomic<bool> done{false};
		std::atomic<bool> leave{false};      // what it waits for on the network is given up (net::GiveUp)
		std::shared_ptr<Entry> entry;        // whose handler it runs
	};
	LanDoor() = default;
	void serve();
	void take(net::Stream connection, Call& call);

	net::Listener listener_;
	uint16_t port_ = 0;
	std::thread server_;
	std::atomic<bool> stop_{false};
	std::mutex mutex_;
	std::condition_variable idle_;
	std::list<std::shared_ptr<Entry>> entries_;
	std::list<Call> calls_;
};

}  // namespace arietta
