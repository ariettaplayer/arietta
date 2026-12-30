// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/airplay.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <random>

#include "engine/mdns.h"
#include "engine/signal_path.h"
#include "engine/version.h"

namespace arietta {

namespace {

// ARIETTA_AIRPLAY_DEBUG=1: every order with its answer, how long it took and how often the
// receiver had asked the time by then, on the error output.
bool debug() {
	static const bool on = [] {
		const char* v = std::getenv("ARIETTA_AIRPLAY_DEBUG");
		return v && *v == '1';
	}();
	return on;
}

using Clock = std::chrono::steady_clock;

std::string lower(std::string s) {
	for (char& c : s)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return s;
}

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
	size_t from = 0;
	while (from < s.size() && (s[from] == ' ' || s[from] == '\t')) ++from;
	return s.substr(from);
}

bool has_item(const std::string& list, const std::string& item) {
	size_t from = 0;
	while (from <= list.size()) {
		size_t comma = list.find(',', from);
		if (comma == std::string::npos) comma = list.size();
		if (lower(trimmed(list.substr(from, comma - from))) == lower(item)) return true;
		from = comma + 1;
	}
	return false;
}

std::string txt_value(const std::vector<std::string>& txt, const std::string& key) {
	for (const std::string& t : txt) {
		const size_t eq = t.find('=');
		if (lower(t.substr(0, eq)) == lower(key)) return eq == std::string::npos ? std::string() : t.substr(eq + 1);
	}
	return {};
}

// The time of this computer's clock as NTP counts it (seconds since 1900, and a fraction).
uint64_t ntp_now() {
	const auto since = std::chrono::system_clock::now().time_since_epoch();
	const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(since);
	const uint64_t nanos = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(since - seconds).count();
	return ((uint64_t)seconds.count() + 2208988800ull) << 32 | ((nanos << 32) / 1000000000ull);
}

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
	b[at] = (uint8_t)(v >> 8);
	b[at + 1] = (uint8_t)v;
}
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
	for (int i = 0; i < 4; ++i) b[at + (size_t)i] = (uint8_t)(v >> (24 - 8 * i));
}
void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) {
	put32(b, at, (uint32_t)(v >> 32));
	put32(b, at + 4, (uint32_t)v);
}

class Bits {
public:
	void put(uint32_t value, unsigned count) {
		for (unsigned i = count; i-- > 0;) {
			if (used_ == 0) bytes_.push_back(0);
			if (value >> i & 1) bytes_.back() |= (uint8_t)(0x80 >> used_);
			used_ = (used_ + 1) & 7;
		}
	}
	std::vector<uint8_t> take() { return std::move(bytes_); }

private:
	std::vector<uint8_t> bytes_;
	unsigned used_ = 0;
};

std::string random_hex(size_t digits) {
	std::random_device random;
	std::string out;
	static const char* const hex = "0123456789ABCDEF";
	for (size_t i = 0; i < digits; ++i) out += hex[random() & 15];
	return out;
}

std::string rate_words() { return "44.1 kHz"; }

}  // namespace

// --- What a device is, and finding it ---

std::string AirPlayDevice::where() const { return address + ":" + std::to_string(port); }

bool AirPlayDevice::takes_plain() const {
	const std::string et = txt_value(txt, "et"), cn = txt_value(txt, "cn"), tp = txt_value(txt, "tp");
	if (!et.empty() && !has_item(et, "0")) return false;
	if (!cn.empty() && !has_item(cn, "1")) return false;
	if (!tp.empty() && !has_item(tp, "UDP")) return false;
	return true;
}

bool AirPlayDevice::asks_auth_setup() const { return has_item(txt_value(txt, "et"), "4"); }

bool parse_airplay_where(const std::string& where_in, AirPlayDevice& out) {
	std::string where = trimmed(where_in);
	while (!where.empty() && where.back() == '/') where.pop_back();
	if (where.rfind("airplay://", 0) == 0) where = where.substr(10);
	if (where.empty() || where.size() > 253) return false;
	AirPlayDevice d;
	const size_t colon = where.rfind(':');
	if (colon != std::string::npos) {
		const std::string port = where.substr(colon + 1);
		if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
		const long p = std::stol(port);
		if (p < 1 || p > 65535) return false;
		d.port = (uint16_t)p;
		where = where.substr(0, colon);
	}
	if (where.empty() || !std::all_of(where.begin(), where.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-'; }))
		return false;
	d.address = where;
	out = d;
	return true;
}

AirPlayDevice airplay_device_of(const MdnsService& s) {
	AirPlayDevice d;
	d.address = s.address;
	d.port = s.port;
	d.txt = s.txt;
	// "0011AABBCCDD@Living room": its own number, then its name.
	const size_t at = s.instance.find('@');
	d.id = at == std::string::npos ? std::string() : s.instance.substr(0, at);
	d.name = at == std::string::npos ? s.instance : s.instance.substr(at + 1);
	d.model = txt_value(s.txt, "am");
	return d;
}

namespace {

// One RTSP order on a connection, and its answer.
RtspAnswer read_rtsp(net::Stream& c, Clock::time_point until) {
	RtspAnswer a;
	std::string head;
	char ch;
	while (head.find("\r\n\r\n") == std::string::npos) {
		const int left = (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
		if (left == 0 || head.size() > 16384 || c.read(&ch, 1, left) != 1) return a;
		head.push_back(ch);
	}
	if (!parse_rtsp_head(head, a)) {
		a = RtspAnswer{};
		return a;
	}
	const std::string length = a.header("content-length");
	const size_t n = length.empty() ? 0 : (size_t)std::strtoul(length.c_str(), nullptr, 10);
	if (n > (1u << 20)) {
		a = RtspAnswer{};
		return a;
	}
	a.body.resize(n);
	size_t got = 0;
	while (got < n) {
		const int left = (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
		const long r = left ? c.read(a.body.data() + got, n - got, left) : -1;
		if (r <= 0) {
			a = RtspAnswer{};
			return a;
		}
		got += (size_t)r;
	}
	return a;
}

// The answer to the order numbered `cseq`: one that comes late to an order before it is passed over.
RtspAnswer ask_rtsp(net::Stream& c, const std::string& request, int timeout_ms, unsigned long cseq = 0) {
	if (!c.write_all(request.data(), request.size(), timeout_ms)) return {};
	const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	for (;;) {
		RtspAnswer a = read_rtsp(c, until);
		const std::string of = a.header("cseq");
		if (a.status == 0 || of.empty() || std::strtoul(of.c_str(), nullptr, 10) >= cseq) return a;
	}
}

std::string agent() { return std::string("Arietta/") + arietta_release(); }

}  // namespace

std::vector<AirPlayDevice> airplay_find(int wait_ms) {
	std::vector<AirPlayDevice> out;
	for (const MdnsService& s : mdns_find({"_raop._tcp"}, wait_ms)) out.push_back(airplay_device_of(s));
	std::sort(out.begin(), out.end(), [](const AirPlayDevice& a, const AirPlayDevice& b) { return a.name < b.name; });
	return out;
}

bool airplay_at(const std::string& where, AirPlayDevice& device, std::string* error) {
	AirPlayDevice asked;
	if (!parse_airplay_where(where, asked)) {
		if (error) *error = "\"" + where + "\" is no address of a device on the network (it would look like 192.168.1.30)";
		return false;
	}
	const bool port_given = where.find(':') != std::string::npos;
	for (const MdnsService& s : mdns_find({"_raop._tcp"}, 1500, 0, asked.address)) {
		if (port_given && s.port != asked.port) continue;
		device = airplay_device_of(s);
		return true;
	}
	// Else at its port: a device that answers RTSP's OPTIONS with ANNOUNCE among what it does.
	std::string why = "it answered nothing";
	for (const uint16_t port : port_given ? std::vector<uint16_t>{asked.port} : std::vector<uint16_t>{7000, 5000}) {
		net::Stream c = net::connect_to(asked.address, port, 2000, &why);
		if (!c.valid()) continue;
		const RtspAnswer a = ask_rtsp(c, "OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: " + agent() + "\r\n\r\n", 2000);
		if (a.status == 200 && a.header("public").find("ANNOUNCE") != std::string::npos) {
			device = asked;
			device.port = port;
			device.name = "AirPlay receiver at " + asked.address;
			return true;
		}
		why = a.status ? "it answered, but not as an AirPlay receiver does" : "it answered nothing";
	}
	if (error) *error = why;
	return false;
}

// --- Apple Lossless, uncompressed ---

std::vector<uint8_t> alac_frame(const int16_t* samples, size_t frames) {
	Bits b;
	b.put(1, 3);                                   // a pair of channels
	b.put(0, 4);                                   // its number among such
	b.put(0, 12);
	const bool partial = frames != AirPlayOutput::kFramesPerPacket;
	b.put(partial ? 1 : 0, 1);                     // the number of frames follows
	b.put(0, 2);                                   // no bytes shifted out
	b.put(1, 1);                                   // not compressed: every sample as it is
	if (partial) b.put((uint32_t)frames, 32);
	for (size_t i = 0; i < frames * 2; ++i) b.put((uint16_t)samples[i], 16);
	b.put(7, 3);                                   // the end
	return b.take();
}

bool alac_unframe(const uint8_t* data, size_t bytes, std::vector<int16_t>& samples) {
	samples.clear();
	size_t bit = 0;
	const auto get = [&](unsigned count, uint32_t& v) {
		if (bit + count > bytes * 8) return false;
		v = 0;
		for (unsigned i = 0; i < count; ++i, ++bit) v = v << 1 | (uint32_t)(data[bit / 8] >> (7 - bit % 8) & 1);
		return true;
	};
	uint32_t tag = 0, skip = 0, partial = 0, shifted = 0, escape = 0, frames = AirPlayOutput::kFramesPerPacket;
	if (!get(3, tag) || tag != 1 || !get(4, skip) || !get(12, skip) || !get(1, partial) || !get(2, shifted) || !get(1, escape)) return false;
	if (shifted != 0 || escape != 1) return false;
	if (partial && (!get(32, frames) || frames > AirPlayOutput::kFramesPerPacket)) return false;
	samples.resize((size_t)frames * 2);
	for (int16_t& s : samples) {
		uint32_t v = 0;
		if (!get(16, v)) return false;
		s = (int16_t)(uint16_t)v;
	}
	return get(3, tag) && tag == 7;
}

// --- RTSP ---

std::string RtspAnswer::header(const std::string& name) const {
	const std::string want = lower(name);
	for (const auto& [n, v] : headers)
		if (n == want) return v;
	return {};
}

bool parse_rtsp_head(const std::string& head, RtspAnswer& out) {
	out = RtspAnswer{};
	size_t end = head.find("\r\n");
	if (end == std::string::npos) end = head.size();
	const std::string first = head.substr(0, end);
	if (first.rfind("RTSP/1.0 ", 0) != 0 || first.size() < 12) return false;
	const std::string code = first.substr(9, 3);
	if (!std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
	out.status = std::stoi(code);
	out.reason = first.size() > 13 ? trimmed(first.substr(13)) : std::string();
	size_t at = end + 2;
	while (at < head.size()) {
		size_t line_end = head.find("\r\n", at);
		if (line_end == std::string::npos) line_end = head.size();
		const std::string line = head.substr(at, line_end - at);
		at = line_end + 2;
		if (line.empty()) break;
		const size_t colon = line.find(':');
		if (colon == std::string::npos || colon == 0) return false;
		if (out.headers.size() >= 64) return false;
		out.headers.emplace_back(lower(trimmed(line.substr(0, colon))), trimmed(line.substr(colon + 1)));
	}
	return true;
}

std::string transport_value(const std::string& transport, const std::string& name) {
	size_t from = 0;
	while (from <= transport.size()) {
		size_t semi = transport.find(';', from);
		if (semi == std::string::npos) semi = transport.size();
		const std::string part = trimmed(transport.substr(from, semi - from));
		const size_t eq = part.find('=');
		if (eq != std::string::npos && lower(part.substr(0, eq)) == lower(name)) return part.substr(eq + 1);
		from = semi + 1;
	}
	return {};
}

// --- The output ---

AirPlayOutput::AirPlayOutput(Options options) : options_(std::move(options)) {
	client_ = random_hex(16);
	std::random_device random;
	seq_ = (uint16_t)random();
	rtp_ = (uint32_t)random();
	sender_ = std::thread([this] { run(); });
	asker_ = std::thread([this] { ask(); });
}

AirPlayOutput::~AirPlayOutput() {
	close();
	stop_clock();
	stop_ = true;
	changed_.notify_all();
	if (sender_.joinable()) sender_.join();
	if (asker_.joinable()) asker_.join();
}

void AirPlayOutput::fail(const std::string& why) {
	// The mutex is held.
	if (failed_) return;
	failed_ = true;
	error_ = why;
	changed_.notify_all();
}

RtspAnswer AirPlayOutput::order(const std::string& method, const std::string& uri, std::vector<std::pair<std::string, std::string>> headers, const std::string& body, const std::string& type,
                                 int wait_ms, uint64_t connection) {
	std::lock_guard one(rtsp_mutex_);
	// About a session that is over: nobody is told, least of all the one that came after it.
	if (connection && connection != connection_) return {};
	std::string request = method + " " + (uri.empty() ? url_ : uri) + " RTSP/1.0\r\nCSeq: " + std::to_string(++cseq_) + "\r\nUser-Agent: " + agent() + "\r\nClient-Instance: " + client_ +
	                      "\r\nDACP-ID: " + client_ + "\r\nActive-Remote: " + std::to_string(std::strtoul(client_.substr(0, 8).c_str(), nullptr, 16)) + "\r\n";
	if (!session_.empty()) request += "Session: " + session_ + "\r\n";
	for (const auto& [n, v] : headers) request += n + ": " + v + "\r\n";
	if (!body.empty()) request += "Content-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
	request += "\r\n" + body;
	// The first question may be given up by whoever waits (net::GiveUp: a receiver that says nothing);
	// one that has answered is not left alone in the middle of being set up.
	static const std::atomic<bool> never{false};
	std::optional<net::GiveUp> seen_through;
	if (method != "OPTIONS" && method != "SET_PARAMETER") seen_through.emplace(never);
	const Clock::time_point asked = Clock::now();
	const RtspAnswer a = ask_rtsp(rtsp_, request, wait_ms > 0 ? wait_ms : options_.timeout_ms, (unsigned long)cseq_);
	if (debug())
		std::fprintf(stderr, "airplay: %s %s -> %d %s (%.0f ms; the time asked %d times so far)\n", method.c_str(), uri.c_str(), a.status, a.reason.c_str(),
		             std::chrono::duration<double, std::milli>(Clock::now() - asked).count(), clock_asked_.load());
	return a;
}

void AirPlayOutput::start_clock() {
	stop_clock();
	clock_stop_ = false;
	clock_asked_ = 0;
	clock_ = std::thread([this] { clock_answers(); });
}

void AirPlayOutput::stop_clock() {
	clock_stop_ = true;
	if (clock_.joinable()) clock_.join();
}

void AirPlayOutput::clock_answers() {
	std::string packet, from;
	uint16_t port = 0;
	while (!clock_stop_) {
		if (!timing_.receive(packet, from, 50, &port)) continue;
		const uint64_t received = ntp_now();
		if (from != peer_ || port == 0 || packet.size() < 32 || (uint8_t)packet[1] != 0xD2) continue;
		std::vector<uint8_t> r(32, 0);
		r[0] = 0x80;
		r[1] = 0xD3;
		put16(r, 2, 7);
		std::copy(packet.begin() + 24, packet.begin() + 32, r.begin() + 8);         // its own time, back
		put64(r, 16, received);
		put64(r, 24, ntp_now());
		timing_.send(from, port, std::string(r.begin(), r.end()));
		++clock_asked_;
	}
}

namespace {

std::string refusal(const std::string& name, const std::string& what, const RtspAnswer& a) {
	if (a.status == 0) return name + " did not answer (" + what + ")";
	if (a.status == 401 || a.status == 470) return name + " asks for a password, which Arietta cannot give it yet";
	if (a.status == 453) return name + " is playing from another device now";
	return name + " said no to " + what + " (" + std::to_string(a.status) + (a.reason.empty() ? std::string() : " " + a.reason) + ")";
}

}  // namespace

void AirPlayOutput::change_connection(net::Stream to) {
	std::lock_guard one(rtsp_mutex_);
	rtsp_ = std::move(to);
	session_.clear();
	++connection_;
}

bool AirPlayOutput::connect_session(std::string* error, bool introduce, bool* forbidden) {
	if (forbidden) *forbidden = false;
	const std::string& name = options_.device.name.empty() ? options_.device.address : options_.device.name;
	const auto no = [&](const std::string& why) {
		if (error) *error = why;
		stop_clock();
		{
			std::lock_guard lock(mutex_);
			control_.close();
			timing_.close();                 // the port is let go of (a search for players may want it)
		}
		change_connection({});
		return false;
	};
	stop_clock();
	std::string why;
	change_connection(net::connect_to(options_.device.address, options_.device.port, 3000, &why));
	if (!rtsp_.valid()) return no(name + " cannot be reached: " + why);
	own_address_ = rtsp_.own_address();
	// Its address as a number: the packets go there, and only its own are taken (a name such as
	// "living-room.local" is not what a packet comes from).
	peer_ = rtsp_.peer_address();
	if (peer_.empty()) peer_ = options_.device.address;
	RtspAnswer a = order("OPTIONS", "*", {});
	if (a.status != 200) return no(refusal(name, "being asked what it does", a));
	if (introduce) {
		// Introduced as AirPlay's "auth-setup" asks (receivers that say et=4): a byte that says
		// the stream is not encrypted, then a public key of Curve25519 (any 32 bytes are one).
		// What it answers (its own key, its certificate and a signature) is not checked: the
		// question has to be asked, the answer means nothing to a stream that is not encrypted.
		std::string hello(33, '\0');
		hello[0] = 0x01;
		std::random_device random;
		for (size_t i = 1; i < hello.size(); ++i) hello[i] = (char)(random() & 0xFF);
		a = order("POST", "/auth-setup", {}, hello, "application/octet-stream");
		if (a.status != 200) return no(refusal(name, "being introduced (auth-setup)", a));
	}
	// Where the receiver's questions come to: two ports of our own, the one for the time the port
	// a firewall here is told of (not shared: a search for players at that port meanwhile takes
	// another), else any.
	// Such a search has it for some seconds, and is on its way whenever the outputs are being listed, which is when one is chosen:
	// it is waited for, since the questions to any other port end at a firewall.
	bool own_port = false;
	for (const Clock::time_point since = Clock::now(); options_.timing_port;) {
		if ((own_port = timing_.open(options_.timing_port, nullptr, false, true))) break;
		if (net::given_up() || Clock::now() - since > std::chrono::milliseconds(options_.port_wait_ms)) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	if (debug()) std::fprintf(stderr, "airplay: port %d for the time %s\n", (int)options_.timing_port, own_port ? "is ours" : "is taken: another one");
	if (!control_.open(0) || !(own_port || timing_.open(0)))
		return no("no port of this computer could be had for AirPlay's packets");
	const uint16_t control_port = control_.port(), timing_port = timing_.port();
	start_clock();
	{
		std::lock_guard one(rtsp_mutex_);
		url_ = "rtsp://" + own_address_ + "/" + std::to_string(std::strtoul(client_.substr(8).c_str(), nullptr, 16));
	}
	const std::string sdp = "v=0\r\no=iTunes " + std::to_string(std::strtoul(client_.substr(8).c_str(), nullptr, 16)) + " 0 IN IP4 " + own_address_ +
	                        "\r\ns=iTunes\r\nc=IN IP4 " + peer_ +
	                        "\r\nt=0 0\r\nm=audio 0 RTP/AVP 96\r\na=rtpmap:96 AppleLossless\r\na=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100\r\n" +
	                        // Introduced receivers are told the least lateness too (as PipeWire's sender does).
	                        (introduce ? "a=min-latency:" + std::to_string(wanted_latency()) + "\r\n" : std::string());
	a = order("ANNOUNCE", url_, {}, sdp, "application/sdp");
	if (a.status == 403 && !introduce && forbidden) *forbidden = true;
	if (a.status != 200) return no(refusal(name, "a stream of Apple Lossless (44.1 kHz, 16 bits)", a));
	a = order("SETUP", url_,
	          {{"Transport", "RTP/AVP/UDP;unicast;interleaved=0-1;mode=record;control_port=" + std::to_string(control_port) + ";timing_port=" + std::to_string(timing_port)}}, {},
	          {}, options_.setup_ms);
	if (a.status == 0 && clock_asked_ == 0)
		// Never asked the time and never answered: most likely its questions did not get here.
		return no(name + " did not answer (where the stream is to go). Such a receiver asks this computer the time first, at port " + std::to_string(timing_port) +
		          " (UDP), and nothing came: if a firewall runs here, it must let that port in from the local network");
	if (a.status != 200) return no(refusal(name, "where the stream is to go", a));
	const std::string transport = a.header("transport");
	server_port_ = (uint16_t)std::strtoul(transport_value(transport, "server_port").c_str(), nullptr, 10);
	control_port_ = (uint16_t)std::strtoul(transport_value(transport, "control_port").c_str(), nullptr, 10);
	timing_port_ = (uint16_t)std::strtoul(transport_value(transport, "timing_port").c_str(), nullptr, 10);
	std::string session = a.header("session");
	session = session.substr(0, session.find(';'));
	if (server_port_ == 0 || session.empty()) return no(name + " did not say where the stream is to go");
	{
		std::lock_guard one(rtsp_mutex_);
		session_ = session;
	}
	// A packet out to its timing port first: a firewall here then takes its questions for answers.
	std::vector<uint8_t> ask(32, 0);
	ask[0] = 0x80;
	ask[1] = 0xD2;
	put16(ask, 2, 7);
	put64(ask, 24, ntp_now());
	if (timing_port_) timing_.send(peer_, timing_port_, std::string(ask.begin(), ask.end()));
	{
		std::lock_guard lock(mutex_);
		run_live_ = false;
	}
	a = order("RECORD", url_, {{"Range", "npt=0-"}, {"RTP-Info", "seq=" + std::to_string(seq_) + ";rtptime=" + std::to_string(rtp_)}}, {}, {}, options_.setup_ms);
	if (a.status != 200) return no(refusal(name, "being told to play", a));
	// What it says it needs (in frames) where that is more than asked for: as PipeWire's sender has it.
	uint32_t latency = wanted_latency();
	const std::string needs = a.header("audio-latency");
	if (!needs.empty() && needs.size() <= 7 && std::all_of(needs.begin(), needs.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		const uint32_t said = (uint32_t)std::stoul(needs);
		if (said <= kMostLatency) latency = std::max(latency, said);       // beyond four seconds: not believed
	}
	{
		std::lock_guard lock(mutex_);
		latency_ = latency;
	}
	if (debug()) std::fprintf(stderr, "airplay: heard %.2f s after it is sent (the receiver says it needs %s)\n", latency / (double)kRate, needs.empty() ? "nothing" : needs.c_str());
	return true;
}

uint32_t AirPlayOutput::wanted_latency() const {
	return std::clamp(options_.latency, kLeastLatency, kMostLatency);
}

void AirPlayOutput::end_session() {
	// Not with the mutex held: the order waits for an answer.
	// A receiver that answers nothing any more holds nobody up for long: the order has gone out.
	leaving_ = true;
	if (rtsp_.valid() && !session_.empty()) order("TEARDOWN", url_, {}, {}, {}, 1000);
	stop_clock();
	{
		std::lock_guard lock(mutex_);          // the sending thread uses the packets' sockets under it
		control_.close();
		timing_.close();
	}
	change_connection({});
}

bool AirPlayOutput::open(const AudioFormat& fmt, std::string* error) {
	const auto no = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	close();
	const std::string& name = options_.device.name.empty() ? options_.device.address : options_.device.name;
	if (fmt.kind != SampleKind::PCM) return no(name + " is sent PCM by AirPlay");
	if (fmt.rate != kRate || fmt.channels != 2) return no("AirPlay carries 44.1 kHz in two channels");
	if (!options_.device.takes_plain())
		return no(name + " takes AirPlay 2's encrypted streams only, which Arietta does not send");
	std::string why;
	bool forbidden = false;
	if (!connect_session(&why, options_.device.asks_auth_setup(), &forbidden)) {
		// Refused with 403 without being introduced: a receiver kept from before may not have
		// said that it wants to be (the app keeps its address only). Once more, introduced.
		if (!forbidden || !connect_session(&why, true)) return no(why);
	}
	std::lock_guard lock(mutex_);
	fmt_ = fmt;
	dither_.reset();
	const unsigned has = fmt.pcm == PcmFormat::F32 ? 32 : fmt.pcm == PcmFormat::S16 ? 16 : std::max<unsigned>(fmt.bits, 16);
	if (has > 16) dither_ = std::make_unique<Dither>(2, 16, kRate);
	volume_.configure(2, kRate, VolumeKernel::Container::S16, 16);
	volume_.set_device_bits(16);
	volume_.settle();
	volume_.fade_reset();
	kept_.clear();
	kept_from_ = written_frames_ = sent_frames_ = heard_frozen_ = 0;
	runs_.clear();
	sent_packets_.clear();
	run_live_ = false;
	first_packet_ = true;
	paused_ = finishing_ = failed_ = retry_ = false;
	starved_ = 0;
	error_.clear();
	open_ = true;
	sessions_ = connection_;
	to_show_ = false;                              // (what was heard before was heard in another session)
	leaving_ = false;
	kept_alive_ = Clock::now();
	changed_.notify_all();
	return true;
}

void AirPlayOutput::close() {
	{
		std::lock_guard lock(mutex_);
		if (!open_ && !rtsp_.valid()) return;
		open_ = false;
		run_live_ = false;
		changed_.notify_all();
	}
	end_session();
}

bool AirPlayOutput::is_open() const {
	std::lock_guard lock(mutex_);
	return open_;
}

bool AirPlayOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	// As 16-bit samples, brought down with dither where the music has more.
	const size_t each = fmt_.pcm == PcmFormat::S16 ? 2 : 4;
	const size_t samples = bytes / each;
	std::vector<int16_t> in(samples);
	if (dither_) {
		doubles_.resize(samples);
		ints_.resize(samples);
		for (size_t i = 0; i < samples; ++i) {
			if (fmt_.pcm == PcmFormat::F32) {
				float v;
				std::memcpy(&v, data + i * 4, 4);
				doubles_[i] = v;
			} else {
				int32_t v;
				std::memcpy(&v, data + i * 4, 4);
				doubles_[i] = v / 2147483648.0;
			}
		}
		dither_->process(doubles_.data(), samples / 2, ints_.data());
		for (size_t i = 0; i < samples; ++i) in[i] = (int16_t)ints_[i];
	} else if (each == 2) {
		for (size_t i = 0; i < samples; ++i) in[i] = (int16_t)(uint16_t)(data[i * 2] | data[i * 2 + 1] << 8);
	} else {
		// 16 bits at the top of 32.
		for (size_t i = 0; i < samples; ++i) in[i] = (int16_t)(uint16_t)(data[i * 4 + 2] | data[i * 4 + 3] << 8);
	}
	std::unique_lock lock(mutex_);
	// What the receiver holds and what waits here: its latency and two seconds more.
	const uint64_t most = latency_ + 2 * kRate;
	for (;;) {
		if (abort.load() || !open_ || failed_) return false;
		if (written_frames_ - heard_frames() < most) break;
		changed_.wait_for(lock, std::chrono::milliseconds(10));
	}
	kept_.insert(kept_.end(), in.begin(), in.end());
	written_frames_ += samples / 2;
	finishing_ = false;
	changed_.notify_all();
	return true;
}

void AirPlayOutput::finish() {
	std::lock_guard lock(mutex_);
	finishing_ = true;
	changed_.notify_all();
}

bool AirPlayOutput::finished() const {
	std::lock_guard lock(mutex_);
	// With a twentieth of a second to spare: the receiver's clock may be a little behind ours, and
	// the stream is ended when it is finished.
	return !open_ || failed_ || (finishing_ && !paused_ && heard_frames(kRate / 20.0) >= written_frames_);
}

double AirPlayOutput::played_in_run() const {
	// The mutex is held. The receiver plays the frame of RTP time `now - latency` now (as the
	// sync packets tell it), so a run's frame `rel` is heard `latency` frames after it was due.
	return std::chrono::duration<double>(Clock::now() - run_began_).count() * kRate - (double)latency_;
}

uint64_t AirPlayOutput::heard_frames(double behind) const {
	// The mutex is held.
	if (paused_) return heard_frozen_;
	// No run: everything sent was heard (a pause and a jump begin from what was heard).
	if (!run_live_ || runs_.empty()) return sent_frames_;
	const double played = played_in_run() - behind;
	uint64_t heard = runs_.front().music;
	for (const Run& r : runs_) {
		if ((double)r.rel >= played) break;
		heard = r.music + (r.audio ? std::min<uint64_t>(r.frames, (uint64_t)(played - (double)r.rel)) : 0);
	}
	return std::min(heard, sent_frames_);
}

void AirPlayOutput::discard() {
	bool flush = false;
	uint16_t seq = 0;
	uint32_t rtp = 0;
	{
		std::lock_guard lock(mutex_);
		if (!open_) return;
		const uint64_t heard = heard_frames();
		flush = run_live_;
		seq = seq_;
		rtp = rtp_;
		// What was written is gone: the next audio written is the next to be heard.
		written_frames_ = sent_frames_ = kept_from_ = heard_frozen_ = heard;
		kept_.clear();
		runs_.clear();
		run_live_ = false;
		finishing_ = false;
		volume_.settle();
		changed_.notify_all();
	}
	if (flush) order("FLUSH", url_, {{"RTP-Info", "seq=" + std::to_string(seq) + ";rtptime=" + std::to_string(rtp)}});
}

void AirPlayOutput::set_paused(bool paused) {
	bool flush = false;
	uint16_t seq = 0;
	uint32_t rtp = 0;
	{
		std::lock_guard lock(mutex_);
		if (!open_ || paused == paused_) return;
		if (paused) {
			// What the receiver had not played is thrown away there, and sent again from here: from
			// a moment before where it is worked out to be, since its clock may be a few
			// milliseconds behind ours. A hundredth of a second heard twice, rather than lost.
			const uint64_t worked_out = heard_frames();
			const uint64_t heard = worked_out - std::min<uint64_t>(worked_out - kept_from_, kRate / 100);
			heard_frozen_ = heard;
			sent_frames_ = std::max(kept_from_, std::min(heard, written_frames_));
			flush = run_live_;
			seq = seq_;
			rtp = rtp_;
			runs_.clear();
			run_live_ = false;
			paused_ = true;
			kept_alive_ = Clock::now();
		} else {
			paused_ = false;
			volume_.settle();
		}
		changed_.notify_all();
	}
	if (flush) order("FLUSH", url_, {{"RTP-Info", "seq=" + std::to_string(seq) + ";rtptime=" + std::to_string(rtp)}});
}

void AirPlayOutput::send_packet(const int16_t* samples, size_t music) {
	// The mutex is held. `samples`: a whole packet's, of which the first `music` frames are music
	// and the rest silence.
	std::vector<int16_t> full(samples, samples + kFramesPerPacket * 2);
	if (music > 0) {
		// Arietta's own volume, on what is about to leave (the music: silence stays digital silence).
		std::vector<uint8_t> le(music * 4);
		for (size_t i = 0; i < music * 2; ++i) {
			le[i * 2] = (uint8_t)full[i];
			le[i * 2 + 1] = (uint8_t)((uint16_t)full[i] >> 8);
		}
		if (volume_.process(le.data(), music))
			for (size_t i = 0; i < music * 2; ++i) full[i] = (int16_t)(uint16_t)(le[i * 2] | le[i * 2 + 1] << 8);
	}
	const std::vector<uint8_t> frame = alac_frame(full.data(), kFramesPerPacket);
	std::vector<uint8_t> packet(12 + frame.size());
	packet[0] = 0x80;
	packet[1] = first_packet_ ? 0xE0 : 0x60;       // the first of a run is marked
	put16(packet, 2, seq_);
	put32(packet, 4, rtp_);
	put32(packet, 8, 0);
	std::copy(frame.begin(), frame.end(), packet.begin() + 12);
	control_.send(peer_, server_port_, std::string(packet.begin(), packet.end()));
	sent_packets_.emplace_back(seq_, std::move(packet));
	while (sent_packets_.size() > 1024) sent_packets_.pop_front();
	first_packet_ = false;
	++seq_;
	rtp_ += (uint32_t)kFramesPerPacket;
}

void AirPlayOutput::send_sync(bool first) {
	// The mutex is held. Which frame the receiver is to be playing now.
	const double since = std::chrono::duration<double>(Clock::now() - run_began_).count();
	const uint32_t now_rtp = run_rtp_ + (uint32_t)std::llround(since * kRate);
	std::vector<uint8_t> p(20, 0);
	p[0] = first ? 0x90 : 0x80;
	p[1] = 0xD4;
	put16(p, 2, 7);
	put32(p, 4, now_rtp - latency_);
	put64(p, 8, ntp_now());
	put32(p, 16, now_rtp);
	if (control_port_) control_.send(peer_, control_port_, std::string(p.begin(), p.end()));
	synced_ = Clock::now();
}

void AirPlayOutput::answer_packets() {
	// The mutex is held. The receiver's questions: packets again (the time has a thread of its own).
	std::string packet, from;
	for (int i = 0; i < 16 && control_.receive(packet, from, 0); ++i) {
		if (from != peer_ || packet.size() < 8 || (uint8_t)packet[1] != 0xD5) continue;
		const uint16_t first = (uint16_t)((uint8_t)packet[4] << 8 | (uint8_t)packet[5]);
		const uint16_t count = (uint16_t)((uint8_t)packet[6] << 8 | (uint8_t)packet[7]);
		for (uint16_t k = 0; k < std::min<uint16_t>(count, 256); ++k) {
			const uint16_t want = (uint16_t)(first + k);
			for (const auto& [s, p] : sent_packets_)
				if (s == want) {
					std::string again = std::string("\x80\xD6\x00\x01", 4) + std::string(p.begin(), p.end());
					control_.send(peer_, control_port_, again);
					break;
				}
		}
	}
}

void AirPlayOutput::ended_there() {
	// The mutex is held. A receiver that another device has taken closes the connection to the one
	// before (as does one that is switched off): it is left to that. Opened again by itself, it
	// would be taken back from that device, and taken back again.
	retry_ = false;
	fail((options_.device.name.empty() ? options_.device.address : options_.device.name) + " ended the connection (switched off, or playing from another device now?)");
}

bool AirPlayOutput::keep_alive(std::unique_lock<std::mutex>& lock) {
	const Clock::time_point now = Clock::now();
	// Whether the receiver has closed the connection is looked at all the time (between two orders:
	// one that is on its way finds it out by itself).
	if (now - looked_ >= std::chrono::milliseconds(200)) {
		looked_ = now;
		if (std::unique_lock one(rtsp_mutex_, std::try_to_lock); one.owns_lock() && rtsp_.ended()) {
			ended_there();
			return false;
		}
	}
	// An order now and then: a receiver ends a session of which it hears nothing, and one whose
	// network part has stopped is noticed so.
	if (now - kept_alive_ < std::chrono::milliseconds(options_.keep_alive_ms)) return true;
	kept_alive_ = now;
	const uint64_t session = sessions_;
	lock.unlock();
	const RtspAnswer a = order("OPTIONS", "*", {}, {}, {}, 0, session);
	bool ended = false;
	if (a.status == 0) {
		std::lock_guard one(rtsp_mutex_);
		ended = session == connection_ && rtsp_.ended();
	}
	lock.lock();
	if (a.status != 0 || !open_ || session != sessions_ || leaving_) return true;
	if (ended) {
		ended_there();
		return false;
	}
	retry_ = true;
	fail((options_.device.name.empty() ? options_.device.address : options_.device.name) + " no longer answers (switched off, or taken by another device?)");
	return false;
}

void AirPlayOutput::now_heard(const Heard& heard) {
	std::lock_guard lock(mutex_);
	if (!open_) return;
	shown_ = heard;
	shown_when_ = Clock::now();
	to_show_ = true;
	changed_.notify_all();
}

namespace {
void put_dmap(std::string& to, const char* tag, const std::string& value) {
	to.append(tag, 4);
	const uint32_t n = (uint32_t)value.size();
	for (int shift = 24; shift >= 0; shift -= 8) to.push_back((char)(n >> shift & 0xFF));
	to += value;
}
}  // namespace

void AirPlayOutput::show(std::unique_lock<std::mutex>& lock) {
	// The mutex is held, and the run is live: its RTP times say where the receiver is. Its frame 0
	// is heard `latency` after it began; until then nothing of it has been heard.
	to_show_ = false;
	const Heard heard = shown_;
	const Clock::time_point now = Clock::now();
	const int64_t into = std::llround(std::chrono::duration<double>(now - run_began_).count() * kRate) - (int64_t)latency_;
	const uint32_t rtp = run_rtp_ + (uint32_t)std::max<int64_t>(0, into);
	const double at = heard.at + (into > 0 ? std::min(std::chrono::duration<double>(now - shown_when_).count(), (double)into / kRate) : 0.0);
	const uint64_t session = sessions_;
	const std::string md = txt_value(options_.device.txt, "md");
	const bool names = md.empty() || has_item(md, "0");
	bool place = md.empty() || has_item(md, "2");
	lock.unlock();
	if (options_.before_showing) options_.before_showing();
	const std::vector<std::pair<std::string, std::string>> when = {{"RTP-Info", "rtptime=" + std::to_string(rtp)}};
	if (names && !(heard.title.empty() && heard.artist.empty() && heard.album.empty())) {
		// DMAP, as iTunes sends it: a list item with the name, the artist and the album.
		std::string item;
		put_dmap(item, "minm", heard.title);
		put_dmap(item, "asar", heard.artist);
		put_dmap(item, "asal", heard.album);
		std::string body;
		put_dmap(body, "mlit", item);
		order("SET_PARAMETER", {}, when, body, "application/x-dmap-tagged", 0, session);
	}
	{
		std::lock_guard again(mutex_);
		place = place && open_ && session == sessions_ && !leaving_;
	}
	if (place && heard.length > 0) {
		// Where the track began, where it is, where it ends, in the stream's RTP times.
		const uint32_t start = rtp - (uint32_t)std::llround(at * kRate);
		const uint32_t end = start + (uint32_t)std::llround(heard.length * kRate);
		order("SET_PARAMETER", {}, when, "progress: " + std::to_string(start) + "/" + std::to_string(rtp) + "/" + std::to_string(end) + "\r\n", "text/parameters", 0, session);
	}
	lock.lock();
}

// The orders whose answers are waited for while the music goes on. They have a thread of their own: on
// the one that sends the music, a receiver that took a second to answer had a gap in it.
void AirPlayOutput::ask() {
	const net::GiveUp until_left(leaving_);
	std::unique_lock lock(mutex_);
	while (!stop_) {
		if (open_ && !failed_ && !leaving_ && keep_alive(lock) && open_ && !failed_ && !leaving_ && to_show_ && run_live_ && !paused_) show(lock);
		if (!stop_) changed_.wait_for(lock, std::chrono::milliseconds(50));
	}
}

void AirPlayOutput::run() {
	std::unique_lock lock(mutex_);
	// Sent this far ahead of the receiver's clock: what it holds is `latency` and this.
	const int64_t lead = kRate / 4;
	std::vector<int16_t> samples(kFramesPerPacket * 2);
	while (!stop_) {
		if (!open_ || failed_) {
			changed_.wait_for(lock, std::chrono::milliseconds(50));
			continue;
		}
		answer_packets();
		// A run begins once it has its lead to send (or the music has ended): begun on less, its first
		// packets would be due before the music for them came.
		if (paused_ || (!run_live_ && written_frames_ - sent_frames_ < (uint64_t)lead + kFramesPerPacket && !(finishing_ && written_frames_ > sent_frames_))) {
			changed_.wait_for(lock, std::chrono::milliseconds(5));
			continue;
		}
		const Clock::time_point now = Clock::now();
		if (!run_live_) {
			// A run begins: its frame 0 is heard `latency` from now.
			run_live_ = true;
			run_began_ = now - std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>((double)options_.run_aged / kRate));
			run_rtp_ = rtp_ - (uint32_t)options_.run_aged;
			run_sent_ = options_.run_aged;
			first_packet_ = true;
			runs_.clear();
			send_sync(true);
		}
		const double played = played_in_run();
		// What has been heard is let go of: the runs but the last second of them (what was heard a
		// moment ago is asked about), and the music but its last tenth of a second (a pause sends a
		// moment of it again).
		while (runs_.size() > 1 && (double)runs_[1].rel + kRate <= played) runs_.pop_front();
		const uint64_t heard = heard_frames();
		const uint64_t keep = heard > kRate / 10 ? heard - kRate / 10 : 0;
		if (keep > kept_from_) {
			const size_t drop = (size_t)std::min<uint64_t>((keep - kept_from_) * 2, kept_.size());
			kept_.erase(kept_.begin(), kept_.begin() + (long)drop);
			kept_from_ += drop / 2;
			changed_.notify_all();
		}
		const int64_t due = (int64_t)(std::chrono::duration<double>(now - run_began_).count() * kRate) + lead;
		for (int n = 0; n < 32; ++n) {
			const int64_t at = (int64_t)run_sent_;
			if (due - at < (int64_t)kFramesPerPacket) break;
			const uint64_t left = written_frames_ - sent_frames_;
			const bool late = due - at > (int64_t)(2 * kFramesPerPacket);
			// Less than a packet, and more to come in time: it waits for it.
			if (left < kFramesPerPacket && !finishing_ && !late) break;
			const size_t frames = (size_t)std::min<uint64_t>(left, kFramesPerPacket);
			const size_t from = (size_t)(sent_frames_ - kept_from_) * 2;
			std::fill(samples.begin(), samples.end(), 0);
			std::copy(kept_.begin() + (long)from, kept_.begin() + (long)(from + frames * 2), samples.begin());
			const auto add = [&](Run r) {
				if (r.frames == 0) return;
				Run* last = runs_.empty() ? nullptr : &runs_.back();
				if (last && last->audio == r.audio && last->rel + last->frames == r.rel && (r.audio ? last->music + last->frames : last->music) == r.music)
					last->frames += r.frames;
				else
					runs_.push_back(r);
			};
			add({(uint64_t)at, sent_frames_, frames, true});
			// The rest of the packet silence: the music has ended, or did not come in time.
			add({(uint64_t)at + frames, sent_frames_ + frames, kFramesPerPacket - frames, false});
			if (!finishing_ && frames < kFramesPerPacket) starved_ += (double)(kFramesPerPacket - frames) / kRate;
			send_packet(samples.data(), frames);
			run_sent_ += kFramesPerPacket;
			sent_frames_ += frames;
		}
		if (now - synced_ >= std::chrono::seconds(1)) send_sync(false);
		changed_.wait_for(lock, std::chrono::milliseconds(2));
	}
}

uint64_t AirPlayOutput::written_bytes() const {
	std::lock_guard lock(mutex_);
	return written_frames_ * fmt_.frame_bytes();
}

uint64_t AirPlayOutput::played_bytes() const {
	std::lock_guard lock(mutex_);
	return heard_frames() * fmt_.frame_bytes();
}

double AirPlayOutput::starved_seconds() const {
	std::lock_guard lock(mutex_);
	return starved_;
}

DeviceCaps AirPlayOutput::capabilities() const {
	DeviceCaps caps;
	caps.id = options_.device.where();
	caps.name = options_.device.name;
	caps.hardware = true;
	caps.rates = {kRate};
	caps.max_bits = 16;
	caps.channels = 2;
	caps.channels_why = (options_.device.name.empty() ? std::string("an AirPlay receiver") : options_.device.name) + " is sent two channels by AirPlay (it carries no more)";
	DeviceLayout stereo;
	stereo.channels = 2;
	stereo.speakers[0] = Channel::FL;
	stereo.speakers[1] = Channel::FR;
	caps.layouts.push_back(stereo);
	return caps;
}

bool AirPlayOutput::failed() const {
	std::lock_guard lock(mutex_);
	return failed_;
}

std::string AirPlayOutput::last_error() const {
	std::lock_guard lock(mutex_);
	return error_;
}

bool AirPlayOutput::can_retry() const {
	std::lock_guard lock(mutex_);
	return retry_;
}

bool AirPlayOutput::set_gain(double linear) {
	volume_.set_gain(linear);
	return true;
}

OutputPath AirPlayOutput::path() const {
	std::lock_guard lock(mutex_);
	OutputPath p;
	p.device = options_.device.name;
	p.device_bits = 16;
	const double gain = volume_.gain();
	std::string text;
	if (gain != 1.0) {
		char words[64];
		if (gain <= 0) std::snprintf(words, sizeof words, "silenced by Arietta; ");
		else std::snprintf(words, sizeof words, "volume %.1f dB by Arietta; ", 20 * std::log10(gain));
		text = words;
	}
	const bool dither = dither_ != nullptr;
	const bool as_it_is = gain == 1.0 && !dither;
	const std::string there = options_.device.name + " over the network by AirPlay (Apple Lossless, " + rate_words() + ", 16 bits" + (as_it_is ? "" : " with dither") + ")" + kPlayedThere;
	p.text = text + (as_it_is ? "as it is to " : "to ") + there;
	if (as_it_is) p.text_untouched = "every sample unchanged to " + there;
	p.sent = {SentAway::Form::AppleLossless, options_.device.name, "AirPlay", 44100, 16, as_it_is, false};
	p.changes = (gain != 1.0 ? 1 : 0) + (dither ? 1 : 0);
	p.unchanged = p.changes == 0;
	p.own_gain = gain;
	return p;
}

}  // namespace arietta
