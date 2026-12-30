// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/endpoint_protocol.h"

#include <algorithm>
#include <cstring>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>

#include "engine/file_swap.h"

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
	w.u8(c.refused_all ? 1 : 0);
	w.u32((uint32_t)c.refusals.size());
	for (const DeviceCaps::Refusal& no : c.refusals) {
		w.u32(no.bits);
		w.u32(no.channels);
		w.u32(no.rate);
	}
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
	d.refused_all = r.u8() != 0;
	for (uint32_t i = 0, n = count(); i < n; ++i) {
		const unsigned bits = r.u32();
		const uint32_t channels = r.u32(), rate = r.u32();
		d.refusals.push_back({bits, channels, rate});
	}
	if (r.bad()) return false;
	c = std::move(d);
	return true;
}

// Of the parts of a way, and of the numbers and names in one of them: far more than there are.
static constexpr size_t kMostSaid = 64;

void put(wire::Writer& w, const OutputPath& p) {
	w.text(p.text);
	w.text(p.device);
	w.u8(p.resampled ? 1 : 0);
	w.u32(p.system_rate);
	w.u32(p.device_bits);
	w.u8((uint8_t)((p.unchanged ? 1 : 0) | (p.verified ? 2 : 0) | (p.exact ? 4 : 0) | (p.shaped ? 8 : 0)));
	w.f64(p.own_gain);
	w.u32(p.changes);
	const auto said = [&w](const Fact& s) {
		w.u32((uint32_t)s.phrase);
		w.text(s.words);
		const size_t numbers = std::min(s.numbers.size(), kMostSaid), names = std::min(s.names.size(), kMostSaid);
		w.u32((uint32_t)numbers);
		for (size_t i = 0; i < numbers; ++i) w.f64(s.numbers[i]);
		w.u32((uint32_t)names);
		for (size_t i = 0; i < names; ++i) w.text(s.names[i]);
	};
	const auto list = [&](const std::vector<Fact>& all) {
		const size_t count = std::min(all.size(), kMostSaid);
		w.u32((uint32_t)count);
		for (size_t i = 0; i < count; ++i) said(all[i]);
	};
	said(p.way.head);
	list(p.way.changes);
	list(p.way.unknown);
	said(p.way.how);
	said(p.way.then);
}

namespace {

// What is said there, in its parts. One this Arietta does not know (an endpoint of a later release) is its words alone.
Fact take_said(wire::Reader& r) {
	Fact s;
	const uint32_t phrase = r.u32();
	s.words = r.text(8192);
	const uint32_t numbers = r.u32();
	for (uint32_t i = 0; i < numbers && i < kMostSaid && !r.bad(); ++i) {
		const double n = r.f64();
		s.numbers.push_back(n > -1e12 && n < 1e12 ? n : 0.0);
	}
	const uint32_t names = numbers > kMostSaid ? 0 : r.u32();
	for (uint32_t i = 0; i < names && i < kMostSaid && !r.bad(); ++i) s.names.push_back(r.text(4096));
	if (numbers > kMostSaid || names > kMostSaid) r.spoil();
	s.phrase = phrase < (uint32_t)Phrase::Count ? (Phrase)phrase : Phrase::Words;
	return s;
}

std::vector<Fact> take_list(wire::Reader& r) {
	std::vector<Fact> all;
	const uint32_t count = r.u32();
	if (count > kMostSaid) r.spoil();
	for (uint32_t i = 0; i < count && !r.bad(); ++i) all.push_back(take_said(r));
	return all;
}

}  // namespace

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
	// (Not said by an endpoint before 0.6.6.)
	if (r.left() >= 8) q.own_gain = r.f64();
	if (!(q.own_gain >= 0 && q.own_gain <= 1000)) q.own_gain = 1.0;
	if (r.left() >= 4) q.changes = std::min(r.u32(), 1000u);
	// (Nor its parts before 1.0.0.)
	if (r.left() > 0) {
		q.way.head = take_said(r);
		q.way.changes = take_list(r);
		q.way.unknown = take_list(r);
		q.way.how = take_said(r);
		q.way.then = take_said(r);
	}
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
	w.u32(s.taken);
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
	t.taken = r.u32();
	const uint8_t flags = r.u8();
	t.failed = flags & 1;
	t.can_retry = flags & 2;
	t.error = r.text(4096);
	t.moved = r.text(4096);
	if (r.bad() || !(t.starved >= 0 && t.starved < 1e9)) return false;
	s = std::move(t);
	return true;
}

std::vector<uint8_t> message_of(Kind kind, const std::vector<uint8_t>& body) {
	const size_t length = body.size() + 1;
	if (length > kLargest) return {};
	// Made at its size and filled (GCC 14 warned of an overflow, falsely, in an insert after the
	// head was pushed).
	std::vector<uint8_t> frame(length + 4);
	for (int i = 0; i < 4; ++i) frame[(size_t)i] = (uint8_t)(length >> (8 * i));
	frame[4] = (uint8_t)kind;
	if (!body.empty()) std::memcpy(frame.data() + 5, body.data(), body.size());
	return frame;
}

bool send(net::Stream& s, Kind kind, const std::vector<uint8_t>& body, int timeout_ms) {
	const std::vector<uint8_t> frame = message_of(kind, body);
	return !frame.empty() && s.write_all(frame.data(), frame.size(), timeout_ms);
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

bool read_keys_file(const std::string& file, std::string& text) {
	text.clear();
	std::error_code ec;
	if (std::filesystem::symlink_status(file, ec).type() == std::filesystem::file_type::not_found) return true;
	std::FILE* f = std::fopen(file.c_str(), "rb");
	if (!f) return false;
	char piece[4096];
	for (size_t n; (n = std::fread(piece, 1, sizeof piece, f)) > 0;) text.append(piece, n);
	const bool whole = std::ferror(f) == 0;
	std::fclose(f);
	return whole;
}

bool write_keys_file(const std::string& file, const std::string& text) {
	const std::filesystem::path path(file);
	std::error_code ec;
	if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
	const std::unique_ptr<WorkingFile> work = WorkingFile::make(working_copy_name(path.generic_string()), nullptr, true);
	if (!work || std::fwrite(text.data(), 1, text.size(), work->file()) != text.size() || !work->flush()) return false;
	const bool closed = work->leave();
	if (closed && take_place(work->name(), path.generic_string(), nullptr)) return true;
	std::filesystem::remove(work->name(), ec);
	return false;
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
		r.u32();
		DeviceCaps c;
		take(r, c);
		break;
	}
	case Kind::Open: {
		r.u32();
		AudioFormat f;
		take(r, f);
		r.f64();
		r.u32();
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
