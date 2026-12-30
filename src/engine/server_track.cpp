// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/server_track.h"

#include <mutex>

#include "engine/radio.h"

namespace arietta {

namespace {

constexpr std::string_view kScheme = "server:";

std::mutex& addresses_mutex() {
	static std::mutex m;
	return m;
}
ServerAddresses& addresses_now() {
	static ServerAddresses a;
	return a;
}

// `text` with every `secret` in it said otherwise.
std::string without(std::string text, const std::string& secret, std::string_view instead) {
	if (secret.empty()) return text;
	for (size_t at = text.find(secret); at != std::string::npos; at = text.find(secret, at + instead.size()))
		text.replace(at, secret.size(), instead);
	return text;
}

}  // namespace

bool is_server_path(std::string_view path) { return path.substr(0, kScheme.size()) == kScheme; }

std::string server_path(std::string_view key, std::string_view item) {
	return std::string(kScheme) + std::string(key) + "/" + std::string(item);
}

bool split_server_path(std::string_view path, std::string& key, std::string& item) {
	if (!is_server_path(path)) return false;
	path.remove_prefix(kScheme.size());
	const size_t slash = path.find('/');
	if (slash == std::string_view::npos || slash == 0 || slash + 1 == path.size()) return false;
	key = std::string(path.substr(0, slash));
	item = std::string(path.substr(slash + 1));
	return true;
}

void set_server_addresses(ServerAddresses addresses) {
	std::lock_guard lock(addresses_mutex());
	addresses_now() = std::move(addresses);
}

std::unique_ptr<Source> open_server_track(const std::string& path) {
	std::string key, item;
	if (!split_server_path(path, key, item)) throw SourceError("not a track of a server: " + path);
	ServerAddresses addresses;
	{
		std::lock_guard lock(addresses_mutex());
		addresses = addresses_now();
	}
	const std::string address = addresses ? addresses(key, item) : std::string();
	if (address.empty()) throw SourceError("the server this track is on is not known here (any more)");
	try {
		return open_station(address, true);
	} catch (const OpeningGivenUp&) {
		throw;
	} catch (const SourceError& e) {
		throw SourceError(without(e.what(), address, "the server"));
	}
}

}  // namespace arietta
