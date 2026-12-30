// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/lan_door.h"

#include <algorithm>
#include <map>

namespace arietta {

namespace {

// Connections answered at once, and of them from one address. Each is a thread; without a limit,
// anybody on the network could open them until this program has no memory or threads left. A
// player holds one or two for its stream, a phone one for a moment each second.
constexpr size_t kMostAtOnce = 64;
constexpr size_t kMostFromOne = 16;
// The body of a request: phones send a few words of JSON, players nothing.
constexpr size_t kLargestBody = 64 << 10;

// The doors of this program by their ports (those asked for by number: a door at "any port" is nobody else's).
std::mutex g_doors_mutex;
std::map<std::pair<uint16_t, bool>, std::weak_ptr<LanDoor>> g_doors;

}  // namespace

std::shared_ptr<LanDoor> LanDoor::open(uint16_t port, bool only_here, std::string* error) {
	std::lock_guard all(g_doors_mutex);
	if (port != 0) {
		if (const auto there = g_doors.find({port, only_here}); there != g_doors.end())
			if (std::shared_ptr<LanDoor> door = there->second.lock()) return door;
	}
	std::shared_ptr<LanDoor> door(new LanDoor());
	if (!door->listener_.listen(port, error, only_here)) return nullptr;
	door->port_ = door->listener_.port();
	door->server_ = std::thread([raw = door.get()] { raw->serve(); });
	if (port != 0) g_doors[{port, only_here}] = door;
	return door;
}

LanDoor::~LanDoor() {
	stop_ = true;
	// The thread that waits at the port ends by itself; the port is closed when it has (closed
	// under it, the two would use one number at once).
	if (server_.joinable()) server_.join();
	listener_.close();
	{
		std::lock_guard lock(mutex_);
		for (Call& call : calls_) call.leave = true;
	}
	for (Call& call : calls_)
		if (call.thread.joinable()) call.thread.join();
}

std::shared_ptr<void> LanDoor::answer(std::string prefix, Handler handler) {
	auto entry = std::make_shared<Entry>();
	entry->prefix = std::move(prefix);
	entry->handler = std::move(handler);
	{
		std::lock_guard lock(mutex_);
		entries_.push_back(entry);
	}
	// What is handed back keeps nothing alive but a way to take the entry out again.
	return std::shared_ptr<void>(nullptr, [this, entry](void*) {
		std::unique_lock lock(mutex_);
		entry->gone = true;
		entries_.remove(entry);
		// Whoever is being answered gets a moment to take it; one that takes nothing (a phone gone out of
		// range, or somebody who means it) is not waited for: the window would stand still meanwhile.
		const auto idle = [&] { return entry->running == 0; };
		if (idle_.wait_for(lock, std::chrono::milliseconds(300), idle)) return;
		for (Call& call : calls_)
			if (call.entry == entry) call.leave = true;
		idle_.wait(lock, idle);
	});
}

void LanDoor::serve() {
	while (!stop_) {
		net::Stream connection = listener_.accept(200);
		std::lock_guard lock(mutex_);
		// Threads that have done their work are let go.
		for (auto call = calls_.begin(); call != calls_.end();) {
			if (call->done) {
				call->thread.join();
				call = calls_.erase(call);
			} else {
				++call;
			}
		}
		if (!connection.valid()) continue;
		const std::string from = connection.peer_address();
		const size_t from_there = (size_t)std::count_if(calls_.begin(), calls_.end(), [&](const Call& c) { return c.from == from; });
		if (calls_.size() >= kMostAtOnce || from_there >= kMostFromOne) {
			const std::string head = http_head(503, {{"Content-Length", "0"}, {"Connection", "close"}, {"Retry-After", "2"}});
			// Written without reading the request, so it leaves by finish(): closed at once, the
			// request unread, the answer is lost to a reset on Windows. A client that sent its
			// request and reads the answer is done in a round trip; anybody else costs 50 ms.
			connection.write_all(head.data(), head.size(), 100);
			connection.finish(50);
			continue;
		}
		calls_.emplace_back();
		Call& call = calls_.back();
		call.from = from;
		call.thread = std::thread([this, &call, c = std::make_shared<net::Stream>(std::move(connection))]() mutable {
			const net::GiveUp give_up(call.leave);
			take(std::move(*c), call);
			call.done = true;
		});
	}
}

void LanDoor::take(net::Stream connection, Call& call) {
	HttpRequest request;
	if (!read_request(connection, request, 5000, kLargestBody)) return;
	std::shared_ptr<Entry> entry;
	{
		std::lock_guard lock(mutex_);
		for (const std::shared_ptr<Entry>& e : entries_)
			if (!e->gone && request.target.compare(0, e->prefix.size(), e->prefix) == 0 && (!entry || e->prefix.size() > entry->prefix.size())) entry = e;
		if (entry) ++entry->running;
		call.entry = entry;
	}
	if (!entry) {
		const std::string head = http_head(404, {{"Content-Length", "0"}, {"Connection", "close"}});
		connection.write_all(head.data(), head.size(), 2000);
		return;
	}
	// What a handler throws ends its request with "500", not the program (it would leave the
	// door's thread), and its entry is let go of all the same.
	try {
		entry->handler(connection, request);
	} catch (...) {
		const std::string head = http_head(500, {{"Content-Length", "0"}, {"Connection", "close"}});
		connection.write_all(head.data(), head.size(), 2000);
	}
	{
		std::lock_guard lock(mutex_);
		--entry->running;
		call.entry.reset();
	}
	idle_.notify_all();
}

}  // namespace arietta
