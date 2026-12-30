// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/cast.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>

#include "engine/mdns.h"
#include "engine/tls_stream.h"
#include "engine/xml_lite.h"

namespace arietta {

namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kConnection = "urn:x-cast:com.google.cast.tp.connection";
constexpr const char* kHeartbeat = "urn:x-cast:com.google.cast.tp.heartbeat";
constexpr const char* kReceiver = "urn:x-cast:com.google.cast.receiver";
constexpr const char* kMedia = "urn:x-cast:com.google.cast.media";
constexpr const char* kPlatform = "receiver-0";
constexpr const char* kSender = "sender-arietta";

// ARIETTA_CAST_DEBUG=1: every message both ways, with the time, on the error output.
bool debug() {
	static const bool on = [] {
		const char* v = std::getenv("ARIETTA_CAST_DEBUG");
		return v && *v == '1';
	}();
	return on;
}

void debug_line(const char* way, const CastMessage& m) {
	if (!debug()) return;
	static const Clock::time_point from = Clock::now();
	std::fprintf(stderr, "cast %8.3f %s %s -> %s [%s] %s\n", std::chrono::duration<double>(Clock::now() - from).count(), way, m.source.c_str(), m.destination.c_str(),
	             m.space.substr(m.space.rfind('.') + 1).c_str(), m.text.substr(0, 400).c_str());
}

int left_of(Clock::time_point until) {
	return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
}

// --- The protocol buffer (proto2), as much of it as a CastMessage takes ---

void put_varint(std::string& to, uint64_t v) {
	while (v >= 0x80) {
		to += (char)((v & 0x7F) | 0x80);
		v >>= 7;
	}
	to += (char)v;
}

void put_text(std::string& to, unsigned field, const std::string& s) {
	put_varint(to, field << 3 | 2);
	put_varint(to, s.size());
	to += s;
}

bool get_varint(std::string_view b, size_t& at, uint64_t& v) {
	v = 0;
	for (int shift = 0; shift < 64; shift += 7) {
		if (at >= b.size()) return false;
		const unsigned char c = (unsigned char)b[at++];
		v |= (uint64_t)(c & 0x7F) << shift;
		if (!(c & 0x80)) return true;
	}
	return false;
}

}  // namespace

void note_closed(std::vector<std::string>& closed, const std::string& name) {
	if (std::find(closed.begin(), closed.end(), name) != closed.end()) return;
	if (closed.size() >= 64) closed.erase(closed.begin());
	closed.push_back(name);
}

std::string cast_frame(const CastMessage& m) {
	std::string body;
	put_varint(body, 1 << 3);                      // protocol_version: CASTV2_1_0
	put_varint(body, 0);
	put_text(body, 2, m.source);
	put_text(body, 3, m.destination);
	put_text(body, 4, m.space);
	put_varint(body, 5 << 3);                      // payload_type
	put_varint(body, m.binary ? 1 : 0);
	put_text(body, m.binary ? 7 : 6, m.text);
	std::string out;
	const uint32_t n = (uint32_t)body.size();
	out += (char)(n >> 24);
	out += (char)(n >> 16 & 0xFF);
	out += (char)(n >> 8 & 0xFF);
	out += (char)(n & 0xFF);
	return out + body;
}

bool read_cast_message(std::string_view b, CastMessage& out) {
	out = CastMessage{};
	if (b.size() > kLargestCastMessage) return false;
	bool have_source = false, have_destination = false, have_space = false;
	size_t at = 0;
	while (at < b.size()) {
		uint64_t key = 0;
		if (!get_varint(b, at, key)) return false;
		const unsigned field = (unsigned)(key >> 3), wire = (unsigned)(key & 7);
		if (field == 0) return false;
		switch (wire) {
		case 0: {
			uint64_t v = 0;
			if (!get_varint(b, at, v)) return false;
			if (field == 5) out.binary = v == 1;
			break;
		}
		case 1:
			if (b.size() - at < 8) return false;
			at += 8;
			break;
		case 5:
			if (b.size() - at < 4) return false;
			at += 4;
			break;
		case 2: {
			uint64_t n = 0;
			if (!get_varint(b, at, n) || n > b.size() - at) return false;
			const std::string_view s = b.substr(at, (size_t)n);
			at += (size_t)n;
			if (field == 2) out.source = s, have_source = true;
			else if (field == 3) out.destination = s, have_destination = true;
			else if (field == 4) out.space = s, have_space = true;
			else if (field == 6 || field == 7) out.text = s;
			break;
		}
		default: return false;
		}
	}
	return have_source && have_destination && have_space;
}

std::string CastDevice::where() const { return address + ":" + std::to_string(port); }

bool parse_cast_where(const std::string& where_in, CastDevice& out) {
	std::string where = where_in;
	while (!where.empty() && (where.back() == ' ' || where.back() == '\t' || where.back() == '/')) where.pop_back();
	while (!where.empty() && (where.front() == ' ' || where.front() == '\t')) where.erase(where.begin());
	if (where.rfind("cast://", 0) == 0) where = where.substr(7);
	if (where.empty() || where.size() > 253) return false;
	CastDevice d;
	const size_t colon = where.rfind(':');
	if (colon != std::string::npos) {
		const std::string port = where.substr(colon + 1);
		if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
		const long p = std::stol(port);
		if (p < 1 || p > 65535) return false;
		d.port = (uint16_t)p;
		where = where.substr(0, colon);
	}
	// A name or an address of the network, nothing else (no path, no user, no spaces).
	if (where.empty() || !std::all_of(where.begin(), where.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-'; }))
		return false;
	d.address = where;
	out = d;
	return true;
}

CastDevice cast_device_of(const MdnsService& s) {
	CastDevice d;
	d.address = s.address;
	d.port = s.port;
	d.name = s.value("fn");
	d.model = s.value("md");
	d.id = s.value("id");
	if (d.name.empty()) d.name = s.instance;
	return d;
}

std::vector<CastDevice> cast_find(int wait_ms, uint16_t from_port) {
	std::vector<CastDevice> out;
	for (const MdnsService& s : mdns_find({"_googlecast._tcp"}, wait_ms, from_port)) out.push_back(cast_device_of(s));
	std::sort(out.begin(), out.end(), [](const CastDevice& a, const CastDevice& b) { return a.name < b.name; });
	return out;
}

// --- The connection: messages both ways, pings, answers by their request's number ---

class CastLink {
public:
	CastLink(std::unique_ptr<TlsStream> tls, int ping_ms, int silent_ms) : tls_(std::move(tls)), ping_ms_(ping_ms), silent_ms_(silent_ms) {
		heard_ = Clock::now();
		own_address_ = tls_->own_address();
		reader_ = std::thread([this] { run(); });
	}
	~CastLink() {
		stop_ = true;
		if (reader_.joinable()) reader_.join();
	}
	CastLink(const CastLink&) = delete;
	CastLink& operator=(const CastLink&) = delete;

	bool broken() const {
		std::lock_guard lock(m_);
		return broken_;
	}
	std::string own_address() const { return own_address_; }

	bool send(const std::string& space, const std::string& to, const Json& what) {
		CastMessage m;
		m.source = kSender;
		m.destination = to;
		m.space = space;
		m.text = what.dump();
		debug_line("out", m);
		const std::string frame = cast_frame(m);
		std::lock_guard io(io_);
		if (!tls_->write_all(frame.data(), frame.size(), 3000)) {
			std::lock_guard lock(m_);
			broken_ = true;
			changed_.notify_all();
			return false;
		}
		return true;
	}

	// An order with a number of its own, and its answer (none: not in time, or the connection broke).
	Json ask(const std::string& space, const std::string& to, Json order, int timeout_ms, std::string* error) {
		int id;
		{
			std::lock_guard lock(m_);
			id = ++next_id_;
			waiting_.push_back(id);
		}
		order.set("requestId", Json::of(id));
		const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
		Json answer;
		bool got = false;
		if (send(space, to, order)) {
			std::unique_lock lock(m_);
			// (In pieces: whoever asks may be asked to give up meanwhile.)
			while (!broken_ && !answers_.count(id) && !net::given_up() && Clock::now() < until)
				changed_.wait_until(lock, std::min(until, Clock::now() + std::chrono::milliseconds(100)));
			if (answers_.count(id)) {
				answer = std::move(answers_[id]);
				answers_.erase(id);
				got = true;
			}
		}
		std::lock_guard lock(m_);
		waiting_.erase(std::remove(waiting_.begin(), waiting_.end(), id), waiting_.end());
		if (!got && error) *error = broken_ ? "the connection to it was lost" : "it did not answer in time";
		return answer;
	}

	// What the device said by itself of the media since this was last asked (MEDIA_STATUS with no
	// request of ours), and whether the app has been closed under us.
	bool was_closed(const std::string& transport) {
		std::lock_guard lock(m_);
		return std::find(closed_.begin(), closed_.end(), transport) != closed_.end();
	}
	Json last_media_status(Clock::time_point& when) {
		std::lock_guard lock(m_);
		when = media_when_;
		return media_;
	}

private:
	void handle(const CastMessage& m) {
		debug_line("in ", m);
		if (m.space == kHeartbeat) {
			Json said;
			if (parse_json(m.text, said) && said["type"].str() == "PING") send(kHeartbeat, m.source, Json::object().set("type", Json::text("PONG")));
			return;
		}
		Json said;
		if (!parse_json(m.text, said) || !said.is_object()) return;
		const std::string type = said["type"].str();
		std::lock_guard lock(m_);
		if (m.space == kConnection && type == "CLOSE") {
			note_closed(closed_, m.source);
			changed_.notify_all();
			return;
		}
		if (m.space == kMedia && type == "MEDIA_STATUS") {
			media_ = said;
			media_when_ = Clock::now();
		}
		const double id = said["requestId"].num(0);
		if (id > 0 && std::find(waiting_.begin(), waiting_.end(), (int)id) != waiting_.end()) answers_[(int)id] = said;
		changed_.notify_all();
	}

	void run() {
		std::string in;
		Clock::time_point pinged = Clock::now();
		char buffer[16384];
		while (!stop_) {
			// What has come is read at once; more is waited for without the connection held, so
			// that an order goes out at once meanwhile.
			long got;
			{
				std::lock_guard io(io_);
				got = tls_->read(buffer, sizeof buffer, 0);
			}
			if (got < 0 && !tls_->broken()) tls_->readable(50);
			if (got == 0 || (got < 0 && tls_->broken())) {
				std::lock_guard lock(m_);
				broken_ = true;
				changed_.notify_all();
				return;
			}
			const Clock::time_point now = Clock::now();
			if (got > 0) {
				in.append(buffer, (size_t)got);
				std::lock_guard lock(m_);
				heard_ = now;
			}
			while (in.size() >= 4) {
				const size_t n = (size_t)(unsigned char)in[0] << 24 | (size_t)(unsigned char)in[1] << 16 | (size_t)(unsigned char)in[2] << 8 | (unsigned char)in[3];
				if (n > kLargestCastMessage) {
					std::lock_guard lock(m_);
					broken_ = true;                // nothing a device sends: the connection is no use
					changed_.notify_all();
					return;
				}
				if (in.size() < 4 + n) break;
				CastMessage m;
				if (read_cast_message(std::string_view(in).substr(4, n), m)) handle(m);
				in.erase(0, 4 + n);
			}
			if (now - pinged >= std::chrono::milliseconds(ping_ms_)) {
				pinged = now;
				send(kHeartbeat, kPlatform, Json::object().set("type", Json::text("PING")));
			}
			std::lock_guard lock(m_);
			if (now - heard_ > std::chrono::milliseconds(silent_ms_)) {
				broken_ = true;
				changed_.notify_all();
				return;
			}
		}
	}

	std::unique_ptr<TlsStream> tls_;
	const int ping_ms_, silent_ms_;
	std::string own_address_;
	std::mutex io_;                                // the encrypted connection: one at a time
	mutable std::mutex m_;
	std::condition_variable changed_;
	bool broken_ = false;
	Clock::time_point heard_;
	int next_id_ = 0;
	std::vector<int> waiting_;
	std::map<int, Json> answers_;
	std::vector<std::string> closed_;
	Json media_;
	Clock::time_point media_when_{};
	std::atomic<bool> stop_{false};
	std::thread reader_;
};

namespace {

std::unique_ptr<CastLink> open_link(const std::string& address, uint16_t port, int ping_ms, int silent_ms, int timeout_ms, std::string* error) {
	std::unique_ptr<TlsStream> tls = TlsStream::connect(address, port, timeout_ms, error);
	if (!tls) return nullptr;
	auto link = std::make_unique<CastLink>(std::move(tls), ping_ms, silent_ms);
	if (!link->send(kConnection, kPlatform, Json::object().set("type", Json::text("CONNECT")))) {
		if (error) *error = "the connection to it was lost";
		return nullptr;
	}
	return link;
}

// The app of this id among those the device says it runs: its transport and session.
bool app_in(const Json& receiver_status, const std::string& app, std::string& transport, std::string& session) {
	for (const Json& a : receiver_status["status"]["applications"].items)
		if (a["appId"].str() == app && !a["transportId"].str().empty()) {
			transport = a["transportId"].str();
			session = a["sessionId"].str();
			return true;
		}
	return false;
}

std::string clock_text(double seconds) {
	if (seconds < 0 || !std::isfinite(seconds)) return "NOT_IMPLEMENTED";
	const long long all = std::llround(seconds * 1000);
	const long whole = (long)(all / 1000);
	char text[48];
	std::snprintf(text, sizeof text, "%ld:%02ld:%02ld.%03d", whole / 3600, whole / 60 % 60, whole % 60, (int)(all % 1000));
	return text;
}

}  // namespace

bool cast_at(const std::string& where, CastDevice& device, std::string* error) {
	CastDevice asked;
	if (!parse_cast_where(where, asked)) {
		if (error) *error = "\"" + where + "\" is no address of a device on the network (it would look like 192.168.1.30)";
		return false;
	}
	// Asked directly: a Cast device answers a question put to it alone, with its name.
	for (const MdnsService& s : mdns_find({"_googlecast._tcp"}, 1500, 0, asked.address)) {
		if (where.find(':') != std::string::npos && s.port != asked.port) continue;
		device = cast_device_of(s);
		return true;
	}
	// Else at its port: a device that takes a Cast connection and answers what it runs.
	std::string why;
	std::unique_ptr<CastLink> link = open_link(asked.address, asked.port, 5000, 15000, 3000, &why);
	if (link) {
		const Json answer = link->ask(kReceiver, kPlatform, Json::object().set("type", Json::text("GET_STATUS")), 3000, &why);
		if (answer["type"].str() == "RECEIVER_STATUS") {
			device = asked;
			device.name = "Cast device at " + asked.address;
			return true;
		}
		if (why.empty()) why = "it answered, but not as a Cast device does";
	}
	if (error) *error = why;
	return false;
}

// --- The orders of AVTransport, the Cast way ---

struct CastTalk::Status {
	std::mutex one;                                // one order at a time
	std::string transport, session;                // the app's, while it runs for us
	long media = -1;                               // its media session
	std::string content;                           // the address it was told to play
	std::string state = "NO_MEDIA_PRESENT";
	double time = -1;
	Clock::time_point when{};
	std::string pending, pending_kind, pending_title, pending_artist, pending_album, pending_picture;
};

CastTalk::CastTalk(Options options) : options_(std::move(options)), status_(std::make_unique<Status>()) {}
CastTalk::~CastTalk() = default;

bool CastTalk::connected(int timeout_ms, std::string* error) {
	if (link_ && !link_->broken()) return true;
	Status& s = *status_;
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	link_.reset();
	s.transport.clear();
	link_ = open_link(options_.address, options_.port, options_.ping_ms, options_.silent_ms, timeout_ms, error);
	if (!link_) return false;
	if (s.session.empty()) return true;
	// The connection before was lost while our media player ran there: where that very one still
	// runs, back to it (its media go on under the numbers they have). Another start of the same
	// player is another sender's, and then nothing there is ours any more.
	const Json status = link_->ask(kReceiver, kPlatform, Json::object().set("type", Json::text("GET_STATUS")), std::max(left_of(until), 1000), error);
	std::string transport, session;
	if (status.is_null()) {
		link_.reset();                             // no answer: at the next order anew
		return false;
	}
	if (app_in(status, options_.app, transport, session) && session == s.session) {
		if (!link_->send(kConnection, transport, Json::object().set("type", Json::text("CONNECT")))) {
			if (error) *error = "the connection to it was lost";
			return false;
		}
		s.transport = transport;
	} else {
		s.session.clear();
		s.media = -1;
		s.state = s.content.empty() ? "NO_MEDIA_PRESENT" : "STOPPED";
	}
	return true;
}

bool CastTalk::app_up(int timeout_ms, std::string* error) {
	Status& s = *status_;
	if (!s.transport.empty() && !link_->was_closed(s.transport)) return true;
	s.transport.clear();
	s.media = -1;
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	Json status = link_->ask(kReceiver, kPlatform, Json::object().set("type", Json::text("GET_STATUS")), left_of(until), error);
	if (status.is_null()) return false;
	if (!app_in(status, options_.app, s.transport, s.session)) {
		status = link_->ask(kReceiver, kPlatform, Json::object().set("type", Json::text("LAUNCH")).set("appId", Json::text(options_.app)), left_of(until), error);
		const std::string type = status["type"].str();
		if (type == "LAUNCH_ERROR" || type == "INVALID_REQUEST") {
			if (error) *error = "it did not start its media player (" + type + (status["reason"].str().empty() ? std::string() : ": " + status["reason"].str()) + ")";
			return false;
		}
		// The app may be on its way: asked again until it says where it is.
		while (!app_in(status, options_.app, s.transport, s.session)) {
			if (left_of(until) == 0) {
				if (error && error->empty()) *error = "it did not start its media player in time";
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
			status = link_->ask(kReceiver, kPlatform, Json::object().set("type", Json::text("GET_STATUS")), left_of(until), error);
		}
	}
	return link_->send(kConnection, s.transport, Json::object().set("type", Json::text("CONNECT")));
}

void CastTalk::take(const Json& answer) {
	Status& s = *status_;
	const Json& all = answer["status"];
	const Json* mine = nullptr;
	for (const Json& one : all.items)
		if (s.media < 0 || (long)one["mediaSessionId"].num(-1) == s.media) mine = &one;
	s.when = Clock::now();
	if (!mine) {
		// No media (any more): at rest.
		s.state = s.content.empty() ? "NO_MEDIA_PRESENT" : "STOPPED";
		s.media = -1;
		return;
	}
	s.media = (long)(*mine)["mediaSessionId"].num((double)s.media);
	const std::string state = (*mine)["playerState"].str();
	if (state == "PLAYING") s.state = "PLAYING";
	else if (state == "PAUSED") s.state = "PAUSED_PLAYBACK";
	else if (state == "BUFFERING" || state == "LOADING") s.state = "TRANSITIONING";
	else if (state == "IDLE") s.state = "STOPPED";
	const double t = (*mine)["currentTime"].num(-1);
	if (t >= 0) s.time = t;
	const std::string content = (*mine)["media"]["contentId"].str();
	if (!content.empty()) s.content = content;
}

bool CastTalk::media_status(int timeout_ms, std::string* error) {
	const Json answer = link_->ask(kMedia, status_->transport, Json::object().set("type", Json::text("GET_STATUS")), timeout_ms, error);
	if (answer.is_null()) return false;
	take(answer);
	return true;
}

UpnpAnswer CastTalk::tell(const std::string& action, const std::vector<std::pair<std::string, std::string>>& with, int timeout_ms) {
	Status& s = *status_;
	std::lock_guard one(s.one);
	UpnpAnswer a;
	const auto value = [&](const char* name) {
		for (const auto& [n, v] : with)
			if (n == name) return v;
		return std::string();
	};
	const auto answered = [&](std::string body) {
		a.ok = true;
		a.status = 200;
		a.body = std::move(body);
		a.own_address = link_ ? link_->own_address() : std::string();
		return a;
	};
	const auto no = [&](const std::string& why, int status) {
		a.ok = false;
		a.status = status;
		a.what = why;
		a.own_address = link_ ? link_->own_address() : std::string();
		return a;
	};
	const Clock::time_point until = Clock::now() + std::chrono::milliseconds(timeout_ms);
	std::string why;
	if (!connected(timeout_ms, &why)) return no(why, 0);
	// Its media player was closed under us (another phone cast something else): nothing is ours there now.
	if (!s.transport.empty() && link_->was_closed(s.transport)) {
		s.transport.clear();
		s.media = -1;
		s.state = s.content.empty() ? "NO_MEDIA_PRESENT" : "STOPPED";
	}

	if (action == "GetTransportInfo" || action == "GetPositionInfo") {
		// What came by itself less than a moment ago is as good as an answer (the two questions come together).
		Clock::time_point came;
		const Json by_itself = link_->last_media_status(came);
		const bool fresh = Clock::now() - s.when < std::chrono::milliseconds(400);
		if (!s.transport.empty() && !fresh) {
			if (came > s.when && Clock::now() - came < std::chrono::milliseconds(400)) take(by_itself);
			else if (!media_status(left_of(until), &why)) return no(why, 0);
		}
		// (Its media player is not ours any more, though music from here was in it: known, where a player otherwise only stands still.)
		if (action == "GetTransportInfo")
			return answered("<CurrentTransportState>" + s.state + "</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus>" +
			                (s.transport.empty() && !s.content.empty() ? "<TakenOver>1</TakenOver>" : ""));
		return answered("<RelTime>" + clock_text(s.state == "STOPPED" || s.state == "NO_MEDIA_PRESENT" ? 0.0 : s.time) + "</RelTime><TrackURI>" + xml_escape(s.content) + "</TrackURI>");
	}
	if (action == "SetAVTransportURI") {
		s.pending = value("CurrentURI");
		const std::string described = value("CurrentURIMetaData");
		s.pending_title = xml_value(described, "title");
		s.pending_artist = xml_value(described, "artist");
		s.pending_album = xml_value(described, "album");
		s.pending_picture = xml_value(described, "albumArtURI");
		s.pending_kind.clear();
		const size_t at = described.find("http-get:*:");
		if (at != std::string::npos) {
			const size_t from = at + 11, end = described.find(':', from);
			if (end != std::string::npos) s.pending_kind = described.substr(from, end - from);
		}
		return s.pending.empty() ? no("no address was given", 500) : answered({});
	}
	if (action == "Play" && !s.pending.empty()) {
		if (!app_up(std::max(left_of(until), 8000), &why)) return no(s.transport.empty() && why.empty() ? std::string("its media player could not be started") : why, 0);
		Json media = Json::object();
		media.set("contentId", Json::text(s.pending)).set("contentUrl", Json::text(s.pending)).set("streamType", Json::text("BUFFERED"));
		media.set("contentType", Json::text(s.pending_kind.empty() ? std::string("audio/wav") : s.pending_kind));
		// (3: a track of music. Its names and its picture, for the television.)
		Json about = Json::object();
		about.set("metadataType", Json::of(3)).set("title", Json::text(s.pending_title.empty() ? std::string("Arietta") : s.pending_title));
		if (!s.pending_artist.empty()) about.set("artist", Json::text(s.pending_artist));
		if (!s.pending_album.empty()) about.set("albumName", Json::text(s.pending_album));
		if (!s.pending_picture.empty()) about.set("images", Json::array().push(Json::object().set("url", Json::text(s.pending_picture))));
		media.set("metadata", about);
		Json order = Json::object();
		order.set("type", Json::text("LOAD")).set("sessionId", Json::text(s.session)).set("media", media).set("autoplay", Json::yes_no(true)).set("currentTime", Json::of(0));
		s.content = s.pending;
		s.pending.clear();
		s.media = -1;
		s.state = "TRANSITIONING";
		s.time = 0;
		s.when = Clock::now();
		const Json answer = link_->ask(kMedia, s.transport, order, left_of(until), &why);
		const std::string type = answer["type"].str();
		if (type == "LOAD_FAILED" || type == "LOAD_CANCELLED" || type == "INVALID_REQUEST") {
			s.state = "STOPPED";
			return no("it did not load it (" + type + (answer["reason"].str().empty() ? std::string() : ": " + answer["reason"].str()) + ")", 500);
		}
		if (type == "MEDIA_STATUS") take(answer);
		// No answer yet: it may still be filling up. Whether it plays, the questions that follow say.
		if (answer.is_null() && link_->broken()) return no(why, 0);
		return answered({});
	}
	if (action == "Play" || action == "Pause" || action == "Stop") {
		if (action == "Stop" && (s.transport.empty() || s.media < 0)) {
			s.state = s.content.empty() ? "NO_MEDIA_PRESENT" : "STOPPED";
			return answered({});
		}
		if (s.transport.empty() || s.media < 0) return no("it has nothing to " + std::string(action == "Play" ? "play" : "pause"), 500);
		Json order = Json::object();
		order.set("type", Json::text(action == "Play" ? "PLAY" : action == "Pause" ? "PAUSE" : "STOP")).set("mediaSessionId", Json::of((double)s.media));
		const Json answer = link_->ask(kMedia, s.transport, order, left_of(until), &why);
		const std::string type = answer["type"].str();
		if (type == "MEDIA_STATUS") take(answer);
		else if (!answer.is_null()) return no("it said " + type, 500);
		else return no(why, 0);
		if (action == "Stop") s.media = -1;
		return answered({});
	}
	return no("Google Cast has no such order: " + action, 500);
}

UpnpPlayer cast_player(const CastDevice& device) {
	UpnpPlayer p;
	p.name = device.name.empty() ? "Cast device at " + device.address : device.name;
	p.model = device.model;
	p.id = device.id.empty() ? "cast:" + device.where() : device.id;
	p.transport = "cast://" + device.where();
	p.transport_kind = "Google Cast";
	// What Google says its devices play, of what Arietta sends: WAV. (No DSD and no bare samples.)
	p.takes = {"audio/wav", "audio/x-wav", "audio/flac", "audio/mpeg", "audio/mp4", "audio/ogg", "audio/webm"};
	return p;
}

UpnpOutput::Options cast_output_options(const CastDevice& device) {
	UpnpOutput::Options o;
	o.player = cast_player(device);
	CastTalk::Options talk;
	talk.address = device.address;
	talk.port = device.port;
	o.talk = std::make_shared<CastTalk>(talk);
	o.highest_rate = 96000;
	o.most_bits = 24;
	o.dsd_as = "off";
	o.bare_too = false;
	o.by = "Google Cast";
	return o;
}

}  // namespace arietta
