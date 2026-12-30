// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Devices that say what they are by multicast DNS (RFC 6762, with the services of RFC 6763):
// Chromecasts and what has Google Cast built in ("_googlecast._tcp"), AirPlay receivers
// ("_raop._tcp"). The question goes to everybody on the local network; the answers come back
// to the port it was sent from (the "legacy" way of RFC 6762 6.7, so a firewall that lets that
// port in lets them in: Arietta's one port, as for UPnP's question).
//
// Anybody on the network can answer anything. So a device is taken to be where its answer
// came from, whatever addresses it names (one that named another computer would have this one
// connect there in its name), names are read with their lengths checked, and there are at
// most 64 of them.
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

struct MdnsService {
	std::string kind;                  // "_googlecast._tcp", "_raop._tcp"
	std::string instance;              // its own name, the first part of the whole ("Living room", "0011AABB@Kitchen")
	std::string address;               // where it answered from
	uint16_t port = 0;
	std::vector<std::string> txt;      // what it says of itself, "key=value" as it said it
	// The value of a "key=value" of its text (the key in any capitals); "" if there is none.
	std::string value(std::string_view key) const;
};

// The question for these kinds of service ("_googlecast._tcp"), as the packet that asks it.
std::string mdns_question(const std::vector<std::string>& kinds, uint16_t id = 0);

// What is learnt from the answers, packet by packet (no network: tests and fuzzing read packets).
class MdnsAnswers {
public:
	// Only what is said of these kinds of service is kept (none named: of every kind).
	explicit MdnsAnswers(std::vector<std::string> wanted = {}) : wanted_(std::move(wanted)) {}
	void read(std::string_view packet, const std::string& from);
	// The services of these kinds whose port is known, in the order of their names.
	std::vector<MdnsService> services(const std::vector<std::string>& kinds) const;

private:
	struct Known {
		std::string address;
		uint16_t port = 0;
		bool has_port = false;
		std::vector<std::string> txt;
	};
	std::vector<std::string> wanted_;
	std::map<std::string, Known> known_;          // by the whole name of the instance, in small letters
	std::map<std::string, std::string> names_;    // the same, as it was written
};

// Asks everybody on the local network, from each of this computer's addresses, and collects
// the answers for `wait_ms`. `from_port`: where the question goes out from and the answers
// come to (0: any). `to`: one device's address alone instead of everybody (asked at its port
// 5353, which devices answer too).
std::vector<MdnsService> mdns_find(const std::vector<std::string>& kinds, int wait_ms, uint16_t from_port = 0, const std::string& to = {});

}  // namespace arietta
