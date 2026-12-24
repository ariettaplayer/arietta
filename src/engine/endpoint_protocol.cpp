// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/endpoint_protocol.h"

#include <cstring>

#include <chrono>
#include <random>

namespace arietta::endpoint {

namespace {

template <size_t N>
std::array<uint8_t, N> random_bytes() {
	std::random_device random;
	std::array<uint8_t, N> out{};
	for (size_t i = 0; i < N; i += 4) {
		const uint32_t v = random();
		for (size_t j = 0; j < 4 && i + j < N; ++j) out[i + j] = (uint8_t)(v >> (8 * j));
	}
	return out;
}

template <size_t N>
bool from_hex(const std::string& text, std::array<uint8_t, N>& out) {
	if (text.size() != 2 * N) return false;
	const auto value = [](char c) -> int {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	};
	for (size_t i = 0; i < N; ++i) {
		const int hi = value(text[2 * i]), lo = value(text[2 * i + 1]);
		if (hi < 0 || lo < 0) return false;
		out[i] = (uint8_t)(hi << 4 | lo);
	}
	return true;
}

constexpr size_t kMostList = 64;          // entries of a list in a message
constexpr uint32_t kHighestRate = 50'000'000;

}  // namespace

Id random_id() { return random_bytes<16>(); }
Key random_key() { return random_bytes<32>(); }
Nonce random_nonce() { return random_bytes<32>(); }
std::string id_text(const Id& id) { return hex(id.data(), id.size()); }
bool id_from_text(const std::string& text, Id& id) { return from_hex(text, id); }
bool key_from_text(const std::string& text, Key& key) { return from_hex(text, key); }

Digest proof(const Key& key, const std::string& what, const Nonce& nonce, const Id* session) {
	std::vector<uint8_t> data(what.begin(), what.end());
	data.push_back(0);
	data.insert(data.end(), nonce.begin(), nonce.end());
	if (session) data.insert(data.end(), session->begin(), session->end());
	return hmac_sha256(key.data(), key.size(), data.data(), data.size());
}

void put(wire::Writer& w, const AudioFormat& f) {
	w.u8((uint8_t)f.kind);
	w.u32(f.rate);
	w.u32(f.channels);
	w.u8((uint8_t)f.pcm);
	w.u32(f.bits);
	for (const Channel c : f.layout) w.u8((uint8_t)c);
	w.u8((uint8_t)f.coding);
	w.u32(f.coded_rate);
	w.u32(f.coded_channels);
	w.u8(f.objects ? 1 : 0);
}

bool take(wire::Reader& r, AudioFormat& f) {
	AudioFormat g;
	const uint8_t kind = r.u8();
	g.rate = r.u32();
	g.channels = r.u32();
	const uint8_t pcm = r.u8();
	g.bits = r.u32();
	for (Channel& c : g.layout) {
		const uint8_t v = r.u8();
		if (v > (uint8_t)Channel::TBR) r.spoil();
		c = (Channel)v;
	}
	const uint8_t coding = r.u8();
	g.coded_rate = r.u32();
	g.coded_channels = r.u32();
	g.objects = r.u8() != 0;
	if (r.bad() || kind > (uint8_t)SampleKind::Coded || pcm > (uint8_t)PcmFormat::F64 || coding > (uint8_t)Coding::DtsHd) return false;
	g.kind = (SampleKind)kind;
	g.pcm = (PcmFormat)pcm;
	g.coding = (Coding)coding;
	if (g.rate == 0 || g.rate > kHighestRate || g.channels == 0 || g.channels > kMaxChannels || g.bits > 64 ||
	    g.coded_rate > kHighestRate || g.coded_channels > 64 || g.frame_bytes() == 0)
		return false;
	f = g;
	return true;
}

void put(wire::Writer& w, const DeviceCaps& c) {
	w.text(c.id);
	w.text(c.name);
	w.u8(c.hardware ? 1 : 0);
	w.u8(c.is_default ? 1 : 0);
	w.u32((uint32_t)c.rates.size());
	for (const uint32_t rate : c.rates) w.u32(rate);
	w.u32(c.max_bits);
	w.u32((uint32_t)c.formats.size());
	for (const std::string& s : c.formats) w.text(s);
	w.u32(c.channels);
	w.u32((uint32_t)c.layouts.size());
	for (const DeviceLayout& l : c.layouts) {
		w.u32(l.channels);
		for (const Channel ch : l.speakers) w.u8((uint8_t)ch);
	}
	w.u32((uint32_t)c.dsd_rates.size());
	for (const uint32_t rate : c.dsd_rates) w.u32(rate);
	w.text(c.channels_why);
	w.u32((uint32_t)c.streams.size());
	for (const StreamTaken& s : c.streams) {
		w.u8((uint8_t)s.coding);
		w.u32(s.channels);
		w.u32((uint32_t)s.rates.size());
		for (const uint32_t rate : s.rates) w.u32(rate);
	}
	w.text(c.part);
}

bool take(wire::Reader& r, DeviceCaps& c) {
	DeviceCaps d;
	const auto count = [&r] {
		const uint32_t n = r.u32();
		if (n > kMostList) r.spoil();
		return r.bad() ? 0u : n;
	};
	d.id = r.text(4096);
	d.name = r.text(4096);
	d.hardware = r.u8() != 0;
	d.is_default = r.u8() != 0;
	for (uint32_t i = 0, n = count(); i < n; ++i) d.rates.push_back(r.u32());
	d.max_bits = r.u32();
	for (uint32_t i = 0, n = count(); i < n; ++i) d.formats.push_back(r.text(256));
	d.channels = r.u32();
	for (uint32_t i = 0, n = count(); i < n; ++i) {
		DeviceLayout l;
		l.channels = r.u32();
		for (Channel& ch : l.speakers) {
			const uint8_t v = r.u8();
			if (v > (uint8_t)Channel::TBR) r.spoil();
			ch = (Channel)v;
		}
		d.layouts.push_back(l);
	}
	for (uint32_t i = 0, n = count(); i < n; ++i) d.dsd_rates.push_back(r.u32());
	d.channels_why = r.text(4096);
	for (uint32_t i = 0, n = count(); i < n; ++i) {
		StreamTaken s;
		const uint8_t coding = r.u8();
		if (coding > (uint8_t)Coding::DtsHd) r.spoil();
		s.coding = (Coding)coding;
		s.channels = r.u32();
		for (uint32_t j = 0, m = count(); j < m; ++j) s.rates.push_back(r.u32());
		d.streams.push_back(std::move(s));
	}
	d.part = r.text(4096);
	if (r.bad()) return false;
	c = std::move(d);
	return true;
}

void put(wire::Writer& w, const OutputPath& p) {
	w.text(p.text);
	w.text(p.device);
	w.u8(p.resampled ? 1 : 0);
	w.u32(p.system_rate);
	w.u32(p.device_bits);
	w.u8((uint8_t)((p.unchanged ? 1 : 0) | (p.verified ? 2 : 0) | (p.exact ? 4 : 0) | (p.shaped ? 8 : 0)));
}

bool take(wire::Reader& r, OutputPath& p) {
	OutputPath q;
	q.text = r.text(16384);
	q.device = r.text(4096);
	q.resampled = r.u8() != 0;
	q.system_rate = r.u32();
	q.device_bits = r.u32();
	const uint8_t flags = r.u8();
	q.unchanged = flags & 1;
	q.verified = flags & 2;
	q.exact = flags & 4;
	q.shaped = flags & 8;
	if (r.bad()) return false;
	p = std::move(q);
	return true;
}

void put(wire::Writer& w, const Status& s) {
	w.u32(s.stream);
	w.u32(s.generation);
	w.u64(s.received);
	w.u64(s.played);
	w.u32(s.finish);
	w.u8(s.finished ? 1 : 0);
	w.f64(s.starved);
	w.u8((uint8_t)((s.failed ? 1 : 0) | (s.can_retry ? 2 : 0)));
	w.text(s.error);
	w.text(s.moved);
}

bool take(wire::Reader& r, Status& s) {
	Status t;
	t.stream = r.u32();
	t.generation = r.u32();
	t.received = r.u64();
	t.played = r.u64();
	t.finish = r.u32();
	t.finished = r.u8() != 0;
	t.starved = r.f64();
	const uint8_t flags = r.u8();
	t.failed = flags & 1;
	t.can_retry = flags & 2;
	t.error = r.text(4096);
	t.moved = r.text(4096);
	if (r.bad() || !(t.starved >= 0 && t.starved < 1e9)) return false;
	s = std::move(t);
	return true;
}

bool send(net::Stream& s, Kind kind, const std::vector<uint8_t>& body, int timeout_ms) {
	const size_t length = body.size() + 1;
	if (length > kLargest) return false;
	// Made at its size and filled (GCC 14 warned of an overflow, falsely, in an insert after the
	// head was pushed).
	std::vector<uint8_t> frame(length + 4);
	for (int i = 0; i < 4; ++i) frame[(size_t)i] = (uint8_t)(length >> (8 * i));
	frame[4] = (uint8_t)kind;
	if (!body.empty()) std::memcpy(frame.data() + 5, body.data(), body.size());
	return s.write_all(frame.data(), frame.size(), timeout_ms);
}

Inbox::Got Inbox::next(Message& m, int timeout_ms) {
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
	for (;;) {
		if (have_.size() >= 4) {
			const uint32_t length = (uint32_t)have_[0] | (uint32_t)have_[1] << 8 | (uint32_t)have_[2] << 16 | (uint32_t)have_[3] << 24;
			if (length == 0 || length > kLargest) {
				broken_ = true;
				return Got::Gone;
			}
			if (have_.size() >= 4 + (size_t)length) {
				m.kind = (Kind)have_[4];
				m.body.assign(have_.begin() + 5, have_.begin() + 4 + (ptrdiff_t)length);
				have_.erase(have_.begin(), have_.begin() + 4 + (ptrdiff_t)length);
				return Got::Message;
			}
		}
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
		if (!s_.readable((int)std::max<long long>(0, left))) {
			if (std::chrono::steady_clock::now() >= until || net::given_up()) return Got::Nothing;
			continue;
		}
		uint8_t buffer[64 << 10];
		const long n = s_.read(buffer, sizeof buffer, 0);
		if (n <= 0) return Got::Gone;
		have_.insert(have_.end(), buffer, buffer + n);
	}
}

void read_any(Kind kind, const uint8_t* data, size_t size) {
	wire::Reader r(data, size);
	switch (kind) {
	case Kind::Challenge: {
		r.u16();
		Id id;
		r.bytes(id.data(), id.size());
		r.text(256);
		Nonce n;
		r.bytes(n.data(), n.size());
		break;
	}
	case Kind::Welcome: {
		Digest d;
		r.bytes(d.data(), d.size());
		Id session;
		r.bytes(session.data(), session.size());
		DeviceCaps c;
		take(r, c);
		break;
	}
	case Kind::Opened: case Kind::Refused: {
		if (kind == Kind::Opened) {
			r.u32();
			r.u8();
		}
		r.text(4096);
		break;
	}
	case Kind::Status: {
		Status s;
		take(r, s);
		break;
	}
	case Kind::Path: {
		r.u32();
		OutputPath p;
		take(r, p);
		break;
	}
	case Kind::Caps: {
		DeviceCaps c;
		take(r, c);
		break;
	}
	case Kind::Open: {
		r.u32();
		AudioFormat f;
		take(r, f);
		break;
	}
	case Kind::Samples: {
		r.u32();
		r.u32();
		size_t n = 0;
		(void)r.rest(n);
		break;
	}
	default:
		break;
	}
}

}  // namespace arietta::endpoint
