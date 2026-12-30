// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/mdns.h"

#include <algorithm>
#include <chrono>
#include <random>

#include "engine/net.h"

namespace arietta {

namespace {

constexpr const char* kGroup = "224.0.0.251";
constexpr uint16_t kMdnsPort = 5353;
constexpr size_t kMostKnown = 64;
constexpr uint16_t kPtr = 12, kTxt = 16, kSrv = 33;

std::string lower(std::string s) {
	for (char& c : s)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return s;
}

// A name in the form of the wire: each part with its length before it, a zero at the end.
void put_name(std::string& to, std::string_view dotted) {
	size_t from = 0;
	while (from < dotted.size()) {
		size_t dot = dotted.find('.', from);
		if (dot == std::string_view::npos) dot = dotted.size();
		const size_t n = std::min<size_t>(dot - from, 63);
		to += (char)n;
		to.append(dotted.substr(from, n));
		from = dot + 1;
	}
	to += '\0';
}

void put16(std::string& to, uint16_t v) {
	to += (char)(v >> 8);
	to += (char)(v & 0xFF);
}

struct Packet {
	std::string_view b;
	bool ok = true;
	uint16_t u16(size_t at) {
		if (at + 2 > b.size()) {
			ok = false;
			return 0;
		}
		return (uint16_t)((unsigned char)b[at] << 8 | (unsigned char)b[at + 1]);
	}
	// The name at `at`, its parts joined by dots (a part's own dots kept as they are, which only
	// the first part of an instance's name has); `at` moves past it. Pointers back into the
	// packet are followed, sixteen at most, and a name is 255 bytes at most.
	std::string name(size_t& at, std::string* first = nullptr) {
		std::string out;
		size_t p = at;
		bool jumped = false;
		int jumps = 0;
		bool first_part = true;
		for (;;) {
			if (p >= b.size()) {
				ok = false;
				return {};
			}
			const unsigned char len = (unsigned char)b[p];
			if (len == 0) {
				if (!jumped) at = p + 1;
				return out;
			}
			if ((len & 0xC0) == 0xC0) {
				if (p + 1 >= b.size() || ++jumps > 16) {
					ok = false;
					return {};
				}
				const size_t to = (size_t)(len & 0x3F) << 8 | (unsigned char)b[p + 1];
				if (!jumped) at = p + 2;
				jumped = true;
				if (to >= p) {                    // only back: forward could go round for ever
					ok = false;
					return {};
				}
				p = to;
				continue;
			}
			if ((len & 0xC0) != 0 || p + 1 + len > b.size()) {
				ok = false;
				return {};
			}
			const std::string_view part = b.substr(p + 1, len);
			if (first_part && first) *first = std::string(part);
			first_part = false;
			if (!out.empty()) out += '.';
			out.append(part);
			if (out.size() > 255) {
				ok = false;
				return {};
			}
			p += 1 + len;
		}
	}
};

// "Living room._googlecast._tcp.local" is of the kind "_googlecast._tcp".
bool of_kind(const std::string& whole, const std::string& kind) {
	const std::string w = lower(whole), k = "." + lower(kind) + ".local";
	return w.size() > k.size() && w.compare(w.size() - k.size(), k.size(), k) == 0;
}

}  // namespace

std::string MdnsService::value(std::string_view key) const {
	const std::string want = lower(std::string(key));
	for (const std::string& t : txt) {
		const size_t eq = t.find('=');
		if (lower(t.substr(0, eq)) == want) return eq == std::string::npos ? std::string() : t.substr(eq + 1);
	}
	return {};
}

std::string mdns_question(const std::vector<std::string>& kinds, uint16_t id) {
	std::string q;
	put16(q, id);
	put16(q, 0);                                   // a question
	put16(q, (uint16_t)kinds.size());
	put16(q, 0);
	put16(q, 0);
	put16(q, 0);
	for (const std::string& kind : kinds) {
		put_name(q, kind + ".local");
		put16(q, kPtr);
		put16(q, 1);                               // IN
	}
	return q;
}

void MdnsAnswers::read(std::string_view bytes, const std::string& from) {
	Packet p{bytes};
	const uint16_t flags = p.u16(2);
	if (!p.ok || !(flags & 0x8000)) return;        // answers only
	const size_t questions = p.u16(4), records = (size_t)p.u16(6) + p.u16(8) + p.u16(10);
	size_t at = 12;
	for (size_t i = 0; i < questions && p.ok; ++i) {
		p.name(at);
		at += 4;
	}
	// Instances named here, and what is said of them. Several answers may come in one packet:
	// a pointer to the instance, its port, its text.
	for (size_t i = 0; i < records && p.ok; ++i) {
		const std::string owner = p.name(at);
		const uint16_t type = p.u16(at), length = p.u16(at + 8);
		if (!p.ok) return;
		const size_t data = at + 10;
		if (data + length > bytes.size()) return;
		at = data + length;
		const auto entry = [&](const std::string& whole) -> Known* {
			// (A house full of printers and telephones must not use up the room there is.)
			if (!wanted_.empty() && std::none_of(wanted_.begin(), wanted_.end(), [&](const std::string& kind) { return of_kind(whole, kind); })) return nullptr;
			const std::string key = lower(whole);
			auto it = known_.find(key);
			if (it == known_.end()) {
				if (known_.size() >= kMostKnown) return nullptr;
				it = known_.emplace(key, Known{}).first;
				names_[key] = whole;
			}
			// What a device says of itself, it says from where it is.
			if (it->second.address.empty()) it->second.address = from;
			return it->second.address == from ? &it->second : nullptr;
		};
		if (type == kPtr) {
			size_t q = data;
			const std::string instance = p.name(q);
			if (p.ok && !instance.empty()) entry(instance);
		} else if (type == kSrv && length >= 7) {
			Known* k = entry(owner);
			if (k) {
				k->port = p.u16(data + 4);
				k->has_port = p.ok;
			}
		} else if (type == kTxt) {
			Known* k = entry(owner);
			if (!k) continue;
			k->txt.clear();
			for (size_t q = data; q < data + length;) {
				const size_t n = (unsigned char)bytes[q];
				if (q + 1 + n > data + length) break;
				if (n) k->txt.emplace_back(bytes.substr(q + 1, n));
				q += 1 + n;
			}
		}
	}
}

std::vector<MdnsService> MdnsAnswers::services(const std::vector<std::string>& kinds) const {
	std::vector<MdnsService> out;
	for (const auto& [key, k] : known_) {
		if (!k.has_port || k.port == 0) continue;
		const std::string& whole = names_.at(key);
		for (const std::string& kind : kinds) {
			if (!of_kind(whole, kind)) continue;
			MdnsService s;
			s.kind = kind;
			s.instance = whole.substr(0, whole.size() - kind.size() - std::string_view(".local").size() - 1);
			s.address = k.address;
			s.port = k.port;
			s.txt = k.txt;
			out.push_back(std::move(s));
			break;
		}
	}
	std::sort(out.begin(), out.end(), [](const MdnsService& a, const MdnsService& b) { return a.instance < b.instance; });
	return out;
}

std::vector<MdnsService> mdns_find(const std::vector<std::string>& kinds, int wait_ms, uint16_t from_port, const std::string& to) {
	MdnsAnswers answers(kinds);
	std::random_device random;
	const std::string question = mdns_question(kinds, (uint16_t)random());
	const std::vector<std::string> mine = net::own_addresses();
	// Everybody is asked from multicast DNS's own port, where the answers come to the group
	// (which firewalls commonly let in, since every desktop's own multicast DNS needs it), and
	// from `from_port` the "legacy" way, where they come back to that port: one of the two is
	// let in by most firewalls. One device alone is asked at its port, and answers to where
	// the question came from.
	net::Packets group, legacy;
	const bool by_group = to.empty() && group.open(kMdnsPort, nullptr, true);
	if (by_group)
		for (const std::string& address : mine) group.join(kGroup, address);
	if (!legacy.open(from_port) && !legacy.open(0) && !by_group) return {};
	// Twice, since such packets get lost.
	for (int round = 0; round < 2; ++round) {
		if (!to.empty()) {
			legacy.send(to, kMdnsPort, question);
			continue;
		}
		for (const std::string& address : mine) {
			if (by_group) group.send(kGroup, kMdnsPort, question, address);
			legacy.send(kGroup, kMdnsPort, question, address);
		}
		if (mine.empty()) {
			if (by_group) group.send(kGroup, kMdnsPort, question);
			legacy.send(kGroup, kMdnsPort, question);
		}
	}
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
	for (;;) {
		const int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		if (left <= 0 || net::given_up()) break;
		std::string packet, from;
		// Both ways in turn, a little at a time.
		const int step = std::min(left, 25);
		if (legacy.receive(packet, from, by_group ? 0 : step)) {
			if (to.empty() || from == to) answers.read(packet, from);
			continue;
		}
		if (by_group && group.receive(packet, from, step)) answers.read(packet, from);
	}
	return answers.services(kinds);
}

}  // namespace arietta
