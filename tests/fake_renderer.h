// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A network player for the tests (upnp.h): it describes itself, takes orders, fetches what it
// is told to play from wherever it is told, and keeps what it fetched to be looked at. It
// "plays" at the speed of time and holds a second and a half ahead, as real ones hold a few.
// It runs on this computer alone and makes no sound.
//
// What it can be made to do wrong is what real players do wrong: not come for the stream (a
// firewall is in the way), refuse what it is offered, give up in the middle, look at the
// beginning first and come again, not say where it is at, say it takes DSD and not play it.
//
// And it notes how it is spoken to (`faults()`): a real receiver's network part stopped
// answering for good when its stream was ended under it and it was told to stop and to play
// something else in the same moment. What it notes: being told what to play while it is not
// at rest, and being told to stop after its stream has been ended under it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "engine/http_lite.h"
#include "engine/net.h"
#include "engine/upnp.h"
#include "engine/xml_lite.h"

namespace fake {

struct RendererWays {
	bool comes = true;                 // fetches what it is told to play
	bool takes = true;                 // accepts what it is offered at all
	bool pauses = true;
	bool says_where = true;            // answers where it is in what it plays
	bool looks_first = false;          // fetches the first bytes, leaves, and comes again for all of it
	double gives_up_after = 0;         // seconds of audio after which it stops fetching and playing; 0: never
	bool only_plain = false;           // falls silent on anything above 48 kHz or 16 bits
	bool only_bare = false;            // refuses everything but bare samples ("audio/L16")
	bool says_dsd = false;             // says it takes DSD files (DSF and DSDIFF)
	bool no_dsf = false;               // ... and refuses a DSF when it is offered one
	bool drops_dsf = false;            // ... or fetches it and falls silent
	bool ignores_dsf = false;          // ... or never comes for it
	bool drops_dsd = false;            // falls silent on DSD of either form
	double pretends_for = 0;           // what it falls silent on it says it plays first, at zero, for so many seconds (0: it plays a moment of it)
	int stop_takes_ms = 0;             // told to stop, it is "TRANSITIONING" for so long before it is "STOPPED"
	// Ways real players have, which the plain stand-in is too well-behaved for.
	double starts_after = 0;           // seconds between "play" and the first sound, while it fills up ...
	bool playing_while_filling = true; // ... saying "PLAYING" all the while (else "TRANSITIONING")
	bool whole_seconds = false;        // says where it is in whole seconds
	double stale_for = 0;              // told what to play next, it goes on answering about what it played before for so long
	double holds = 1.5;                // how many seconds it fetches ahead of what it plays
	// Its network holds next to nothing on the way to it, as one between two computers does. (Within
	// one computer the system holds megabytes, seconds of music that the player never asked for.)
	bool narrow = false;
	double slow_after = 0;             // after so many seconds played ...
	double slow_rate = 0;              // ... its network carries so many bytes a second (0: whatever comes), and when it has nothing left to play it stops
	// While it fetches faster than twice as fast as it plays, its answers hold nothing (no state,
	// no time) and come this late: an AV receiver, while it filled its buffer.
	int blank_while_busy_ms = -1;      // -1: never
	// Paused or stopped and set going again at its own remote, it fetches the stream anew and plays
	// it from the first byte, counting from zero: an AV receiver, whose pause key stops a stream
	// that names no end.
	bool begins_again = false;
	bool keeps_old_open = false;       // ... and does not close the connection it had
	std::string name = "Test Player";
};

class Renderer {
public:
	using Ways = RendererWays;
	struct Fetch {
		std::string address, kind;     // what it was told to play, and what kind of audio the answer said it is
		std::string request;           // the first line of what it asked for last
		std::vector<uint8_t> body;     // everything it got, as it came
	};

	explicit Renderer(Ways ways = {}) : ways_(std::move(ways)) {
		listener_.listen(0, nullptr, true);
		server_ = std::thread([this] { serve(); });
	}
	~Renderer() {
		stop_ = true;
		end_fetch();
		if (server_.joinable()) server_.join();
		listener_.close();
	}
	Renderer(const Renderer&) = delete;
	Renderer& operator=(const Renderer&) = delete;

	std::string description() const { return "http://127.0.0.1:" + std::to_string(listener_.port()) + "/desc/player.xml"; }
	arietta::UpnpPlayer player() const {
		arietta::UpnpPlayer p;
		arietta::upnp_describe(description(), p);
		return p;
	}
	std::vector<std::string> orders() const {
		std::lock_guard lock(mutex_);
		return orders_;
	}
	std::vector<Fetch> fetched() const {
		std::lock_guard lock(mutex_);
		return fetched_;
	}
	std::string state() const {
		std::lock_guard lock(mutex_);
		return state_;
	}
	// It says no to the next "play this", whatever it is (busy with something, for a moment).
	void refuse_once() { refuses_next_ = true; }
	// How often it was asked what it is doing and where it is.
	int questions() const {
		std::lock_guard lock(mutex_);
		return questions_;
	}
	double played_seconds() const {
		std::lock_guard lock(mutex_);
		return played_now();
	}
	// How many times a read of the stream brought something: how many pieces it was sent in, near enough.
	int reads() const {
		std::lock_guard lock(mutex_);
		return reads_;
	}
	// How it was spoken to in ways a delicate player does not survive.
	std::vector<std::string> faults() const {
		std::lock_guard lock(mutex_);
		return faults_;
	}
	// The audio of a DSD stream it fetched, as Arietta holds DSD (the channels' bytes in turn, the
	// first sample in the highest bit), and what its header says it is. Read here by the layout
	// of the two kinds of file as their descriptions give it, not by Arietta's own readers
	// (those are asked too, in the tests, with the stream written to a file).
	struct Dsd {
		std::string form;              // "dsf", "dff", or "" if it is neither
		uint32_t rate = 0, channels = 0;
		std::vector<uint8_t> audio;
	};
	static Dsd dsd_of(const Fetch& fetch) {
		Dsd d;
		const std::vector<uint8_t>& b = fetch.body;
		const auto le32 = [&](size_t at) { return (uint32_t)b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 | (uint32_t)b[at + 3] << 24; };
		const auto be32 = [&](size_t at) { return (uint32_t)b[at] << 24 | (uint32_t)b[at + 1] << 16 | (uint32_t)b[at + 2] << 8 | (uint32_t)b[at + 3]; };
		if (b.size() >= 92 && std::memcmp(b.data(), "DSD ", 4) == 0 && std::memcmp(b.data() + 28, "fmt ", 4) == 0 && std::memcmp(b.data() + 80, "data", 4) == 0) {
			d.form = "dsf";
			d.channels = le32(52);
			d.rate = le32(56);
			const bool lowest_first = le32(60) == 1;
			const size_t block = le32(72), group = block * d.channels;
			if (block == 0 || d.channels == 0) return d;
			for (size_t at = 92; at + group <= b.size(); at += group)
				for (size_t i = 0; i < block; ++i)
					for (uint32_t c = 0; c < d.channels; ++c) {
						uint8_t v = b[at + c * block + i];
						if (lowest_first) {
							uint8_t r = 0;
							for (int bit = 0; bit < 8; ++bit)
								if (v & (1 << bit)) r |= (uint8_t)(0x80 >> bit);
							v = r;
						}
						d.audio.push_back(v);
					}
		} else if (b.size() >= 16 && std::memcmp(b.data(), "FRM8", 4) == 0 && std::memcmp(b.data() + 12, "DSD ", 4) == 0) {
			d.form = "dff";
			size_t at = 16;
			while (at + 12 <= b.size()) {
				const uint64_t size = (uint64_t)be32(at + 4) << 32 | be32(at + 8);
				if (std::memcmp(b.data() + at, "DSD ", 4) == 0) {
					d.audio.assign(b.begin() + (long)(at + 12), b.end());
					break;
				}
				if (std::memcmp(b.data() + at, "PROP", 4) == 0) {
					for (size_t in = at + 16; in + 12 <= at + 12 + size && in + 12 <= b.size();) {
						const uint64_t inner = (uint64_t)be32(in + 4) << 32 | be32(in + 8);
						if (std::memcmp(b.data() + in, "FS  ", 4) == 0) d.rate = be32(in + 12);
						if (std::memcmp(b.data() + in, "CHNL", 4) == 0) d.channels = (uint32_t)b[in + 12] << 8 | b[in + 13];
						in += 12 + (size_t)inner + (inner & 1);
					}
				}
				at += 12 + (size_t)size + (size & 1);
			}
		}
		return d;
	}

private:
	using Clock = std::chrono::steady_clock;

	double played_now() const {
		if (too_much_ && ways_.pretends_for > 0) return 0;
		double played = played_;
		if (state_ == "PLAYING") played += std::chrono::duration<double>(Clock::now() - since_).count();
		// Not beyond what it has: a player with nothing left to play stands still.
		return byte_rate_ > 0 ? std::min(played, (double)audio_bytes_ / byte_rate_) : 0.0;
	}
	// The mutex is held. It has had enough: of anything after a while, or of what it cannot play; or
	// its network is too slow for it, and it has nothing left.
	bool gives_up() const {
		if (byte_rate_ <= 0) return false;
		const double played = played_now();
		if (ways_.gives_up_after > 0 && played >= ways_.gives_up_after) return true;
		if (too_much_ && ways_.pretends_for > 0) return state_ == "PLAYING" && std::chrono::duration<double>(Clock::now() - since_).count() >= ways_.pretends_for;
		if (too_much_) return played >= 0.2;
		return ways_.slow_rate > 0 && played > ways_.slow_after && (double)audio_bytes_ / byte_rate_ - played < 0.001;
	}
	// A connection to a program on this computer through a small window and in small packets.
	static arietta::net::Stream narrow_connection(uint16_t port) {
#ifdef _WIN32
		return arietta::net::connect_to("127.0.0.1", port, 2000);
#else
		const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) return {};
		const int window = 32 << 10, packet = 1400;
		::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &window, sizeof window);
		::setsockopt(fd, IPPROTO_TCP, TCP_MAXSEG, &packet, sizeof packet);
		sockaddr_in to{};
		to.sin_family = AF_INET;
		to.sin_port = htons(port);
		to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (::connect(fd, (const sockaddr*)&to, sizeof to) != 0) {
			::close(fd);
			return {};
		}
		return arietta::net::Stream(fd);
#endif
	}
	void set_state(const std::string& state) {
		// The mutex is held. The clock runs while it plays.
		if (state_ == "PLAYING") played_ += std::chrono::duration<double>(Clock::now() - since_).count();
		since_ = Clock::now();
		state_ = state;
	}

	void serve() {
		while (!stop_) {
			arietta::net::Stream connection = listener_.accept(100);
			if (!connection.valid()) continue;
			arietta::HttpRequest request;
			if (!arietta::read_request(connection, request, 3000)) continue;
			std::string body;
			int status = 200;
			if (request.method == "GET" && request.target == "/desc/player.xml") body = describe();
			else if (request.method == "POST") body = obey(request, status);
			else status = 404;
			int late = 0;
			{
				std::lock_guard lock(mutex_);
				late = busy_ ? std::max(0, ways_.blank_while_busy_ms) : 0;
			}
			if (late > 0) std::this_thread::sleep_for(std::chrono::milliseconds(late));
			const std::string head = arietta::http_head(status, {{"Content-Type", "text/xml; charset=\"utf-8\""}, {"Content-Length", std::to_string(body.size())}, {"Connection", "close"}});
			connection.write_all(head.data(), head.size(), 3000);
			connection.write_all(body.data(), body.size(), 3000);
		}
	}

	std::string describe() const {
		// A device that holds the player, as receivers have it, with a part beside it that serves
		// music and has a "what it takes" of its own, which is not the player's.
		return "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device><deviceType>urn:schemas-test:device:Box:1</deviceType>"
		       "<friendlyName>" + arietta::xml_escape(ways_.name) + "</friendlyName><manufacturer>Made Up &amp; Sons</manufacturer><modelName>Model T</modelName><UDN>uuid:box</UDN>"
		       "<deviceList><device><deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType><UDN>uuid:server</UDN><serviceList><service>"
		       "<serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/control/other</controlURL></service></serviceList></device>"
		       "<device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><UDN>uuid:test-player</UDN><serviceList>"
		       "<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>/control/play</controlURL></service>"
		       "<service><serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType><controlURL>volume</controlURL></service>"
		       "<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/control/takes</controlURL></service>"
		       "</serviceList></device></deviceList></device></root>";
	}

	static std::string answer_to(const std::string& action, const std::string& kind, const std::string& values) {
		return "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" + action + "Response xmlns:u=\"" + kind + "\">" + values + "</u:" +
		       action + "Response></s:Body></s:Envelope>";
	}
	static std::string refusal(int code, const std::string& words) {
		return "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail>"
		       "<UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>" + std::to_string(code) + "</errorCode><errorDescription>" + words +
		       "</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
	}

	std::string obey(const arietta::HttpRequest& request, int& status) {
		// "urn:...:AVTransport:1#Play", in quotes.
		std::string said = request.headers.count("soapaction") ? request.headers.at("soapaction") : std::string();
		said.erase(std::remove(said.begin(), said.end(), '"'), said.end());
		const size_t hash = said.find('#');
		const std::string kind = said.substr(0, hash), action = hash == std::string::npos ? std::string() : said.substr(hash + 1);
		if (request.target == "/control/takes" && action == "GetProtocolInfo")
			return answer_to(action, kind, std::string("<Source></Source><Sink>http-get:*:audio/wav:*,http-get:*:audio/L16;rate=44100;channels=2:DLNA.ORG_PN=LPCM,http-get:*:audio/flac:*,http-get:*:video/mp4:*") +
			                                   (ways_.says_dsd ? ",http-get:*:audio/x-dsf:*,http-get:*:audio/x-dff:*" : "") + "</Sink>");
		if (request.target != "/control/play") {
			status = 500;
			return refusal(401, "Invalid Action");
		}
		std::unique_lock lock(mutex_);
		settle();
		if (action != "GetTransportInfo" && action != "GetPositionInfo") orders_.push_back(action);
		else ++questions_;
		if ((action == "GetTransportInfo" || action == "GetPositionInfo") && ways_.blank_while_busy_ms >= 0 && busy_) return answer_to(action, kind, "");
		if (action == "GetTransportInfo") {
			const std::string said = filling_ && ways_.playing_while_filling ? "PLAYING" : state_;
			return answer_to(action, kind, "<CurrentTransportState>" + said + "</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>");
		}
		if (action == "GetPositionInfo") {
			// For a moment after it was told what to play next, it still answers about what it played before.
			const bool stale = Clock::now() < stale_until_;
			char time[32] = "NOT_IMPLEMENTED";
			if (ways_.says_where) {
				const double at = stale ? old_place_ : played_now();
				if (ways_.whole_seconds) std::snprintf(time, sizeof time, "%d:%02d:%02d", (int)(at / 3600), (int)(at / 60) % 60, (int)at % 60);
				else std::snprintf(time, sizeof time, "%d:%02d:%06.3f", (int)(at / 3600), (int)(at / 60) % 60, at - 60 * (int)(at / 60));
			}
			return answer_to(action, kind, std::string("<Track>1</Track><TrackDuration>0:00:00</TrackDuration><TrackURI>") + arietta::xml_escape(stale ? old_address_ : address_) + "</TrackURI><RelTime>" + time + "</RelTime>");
		}
		if (action == "SetAVTransportURI") {
			if (state_ != "STOPPED" && state_ != "NO_MEDIA_PRESENT") faults_.push_back("told what to play while it was " + state_);
			if (refuses_next_.exchange(false)) {
				status = 500;
				return refusal(705, "Transport is locked");
			}
			if (!ways_.takes || (ways_.only_bare && request.body.find("audio/L16") == std::string::npos) || (ways_.no_dsf && request.body.find("audio/x-dsf") != std::string::npos)) {
				status = 500;
				return refusal(714, "Illegal MIME-type");
			}
			if (ways_.stale_for > 0 && !address_.empty()) {
				old_address_ = address_;
				old_place_ = last_place_;
				stale_until_ = Clock::now() + std::chrono::milliseconds((int)(ways_.stale_for * 1000));
			}
			lock.unlock();
			end_fetch();
			lock.lock();
			filling_ = false;
			last_played_ = 0;
			address_ = arietta::xml_value(request.body, "CurrentURI");
			described_ = arietta::xml_value(request.body, "CurrentURIMetaData");
			set_state("STOPPED");
			played_ = 0;
			audio_bytes_ = 0;
			byte_rate_ = 0;
			too_much_ = false;
			return answer_to(action, kind, "");
		}
		if (action == "Play") {
			if (address_.empty()) {
				status = 500;
				return refusal(701, "Transition not available");
			}
			const bool anew = ways_.begins_again && last_played_ > 0 && (state_ == "PAUSED_PLAYBACK" || state_ == "STOPPED");
			if (anew) {
				lock.unlock();
				end_fetch();
				lock.lock();
				set_state("STOPPED");
				played_ = last_played_ = 0;
				audio_bytes_ = 0;
			}
			const bool resume = state_ == "PAUSED_PLAYBACK";
			if (!resume && ways_.starts_after > 0) {
				// It fills up first: no sound, and no counting, for a while.
				set_state("TRANSITIONING");
				filling_ = true;
				sound_from_ = Clock::now() + std::chrono::milliseconds((int)(ways_.starts_after * 1000));
			} else {
				set_state("PLAYING");
			}
			const bool ignored = ways_.ignores_dsf && address_.size() > 4 && address_.compare(address_.size() - 4, 4, ".dsf") == 0;
			if (!resume && ways_.comes && !ignored && !fetching_) {
				fetching_ = true;
				lock.unlock();
				if (fetcher_.joinable()) fetcher_.join();
				fetcher_ = std::thread([this, address = address_] { fetch(address); });
			}
			return answer_to(action, kind, "");
		}
		if (action == "Pause") {
			if (!ways_.pauses) {
				status = 500;
				return refusal(701, "Transition not available");
			}
			set_state("PAUSED_PLAYBACK");
			last_played_ = played_now();
			return answer_to(action, kind, "");
		}
		if (action == "Stop") {
			// (A stream also ends when it is over, and a player may be told to stop while it plays
			// out the last of it. What is noted is a stream that ended a moment ago with a good deal
			// still to be played: cut off, and the order to stop sent after.)
			const double left = byte_rate_ > 0 ? (double)audio_bytes_ / byte_rate_ - played_now() : 0;
			if (ended_under_it_ && state_ == "PLAYING" && left > 0.3 && std::chrono::duration<double>(Clock::now() - ended_at_).count() < 0.5)
				faults_.push_back("told to stop after its stream had been ended under it");
			const bool was_busy = state_ == "PLAYING" || state_ == "PAUSED_PLAYBACK";
			last_place_ = last_played_ = played_now();
			lock.unlock();
			end_fetch();
			lock.lock();
			filling_ = false;
			if (was_busy && ways_.stop_takes_ms > 0) {
				set_state("TRANSITIONING");
				at_rest_from_ = Clock::now() + std::chrono::milliseconds(ways_.stop_takes_ms);
			} else if (state_ != "TRANSITIONING") {
				set_state("STOPPED");
			}
			return answer_to(action, kind, "");
		}
		status = 500;
		return refusal(401, "Invalid Action");
	}

	// The mutex is held. What has become of it since the last look: at rest a while after it was
	// told to stop; playing once it has filled up.
	void settle() {
		if (filling_ && Clock::now() >= sound_from_) {
			filling_ = false;
			set_state("PLAYING");
		}
		if (state_ == "TRANSITIONING" && !filling_ && Clock::now() >= at_rest_from_) set_state("STOPPED");
	}

	void end_fetch() {
		quit_fetch_ = true;
		if (fetcher_.joinable()) fetcher_.join();
		quit_fetch_ = false;
		std::lock_guard lock(mutex_);
		fetching_ = false;
		busy_ = false;
	}

	// Fetches what it was told to play, as a player does: asks, reads what kind it is, and takes
	// the audio as fast as it comes until it holds a second and a half more than it has played.
	void fetch(const std::string& address) {
		const arietta::Url to = arietta::parse_url(address);
		Fetch got;
		got.address = address;
		size_t index = 0;
		{
			std::lock_guard lock(mutex_);
			fetched_.push_back(got);
			index = fetched_.size() - 1;
		}
		for (int round = 0; round < (ways_.looks_first ? 2 : 1) && !quit_fetch_ && !stop_; ++round) {
			arietta::net::Stream connection = ways_.narrow ? narrow_connection(to.port) : arietta::net::connect_to(to.host, to.port, 2000);
			if (!connection.valid()) break;
			struct Keep {
				Renderer& of;
				arietta::net::Stream& it;
				~Keep() { if (of.ways_.keeps_old_open) of.old_ = std::move(it); }
			} keep{*this, connection};
			const std::string ask = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nUser-Agent: TestPlayer/1\r\n\r\n";
			connection.write_all(ask.data(), ask.size(), 2000);
			// The head of the answer, a byte at a time so that nothing of the audio is taken with it.
			std::string head;
			char c;
			while (head.find("\r\n\r\n") == std::string::npos && connection.read(&c, 1, 3000) == 1) head.push_back(c);
			std::string low = head;
			for (char& ch : low) ch = (char)std::tolower((unsigned char)ch);
			const size_t type = low.find("content-type:");
			{
				std::lock_guard lock(mutex_);
				fetched_[index].request = "GET " + to.path;
				if (type != std::string::npos) {
					fetched_[index].kind = head.substr(type + 13, head.find("\r\n", type) - type - 13);
					while (!fetched_[index].kind.empty() && fetched_[index].kind.front() == ' ') fetched_[index].kind.erase(0, 1);
				}
				fetched_[index].body.clear();          // a second look begins at the beginning
				audio_bytes_ = 0;
				ended_under_it_ = false;
				busy_ = false;
			}
			// Each GET starts at byte zero. A previous response's count would make
			// the unsigned difference below wrap when the next response is shorter.
			auto window_at = Clock::now(), slow_at = window_at;
			size_t window_bytes = 0, slow_bytes = 0;
			const bool only_looking = ways_.looks_first && round == 0;
			std::vector<uint8_t> room(64 << 10);      // as much as one piece of the stream is
			uint8_t* const buffer = room.data();
			for (;;) {
				if (quit_fetch_ || stop_) return;
				size_t have = 0;
				double played = 0, rate = 0;
				bool enough = false;
				{
					std::lock_guard lock(mutex_);
					have = fetched_[index].body.size();
					// What kind of audio it is, from the first bytes of a WAV file (or 16 bits, two channels, 44.1 kHz for bare samples).
					if (byte_rate_ == 0 && have >= 44 && std::memcmp(fetched_[index].body.data(), "RIFF", 4) == 0) {
						const uint8_t* h = fetched_[index].body.data();
						byte_rate_ = h[28] | h[29] << 8 | h[30] << 16 | (uint32_t)h[31] << 24;
						header_ = 44;
						const uint32_t rate_said = h[24] | h[25] << 8 | h[26] << 16 | (uint32_t)h[27] << 24;
						too_much_ = ways_.only_plain && (rate_said > 48000 || h[34] > 16);
					} else if (byte_rate_ == 0 && have > 0 && fetched_[index].kind.find("L16") != std::string::npos) {
						byte_rate_ = 44100 * 4;
						header_ = 0;
					} else if (byte_rate_ == 0 && have >= 200 && (std::memcmp(fetched_[index].body.data(), "DSD ", 4) == 0 || std::memcmp(fetched_[index].body.data(), "FRM8", 4) == 0)) {
						// A DSD file of one of the two kinds: its rate and channels, and where its audio begins.
						const Dsd d = dsd_of(fetched_[index]);
						byte_rate_ = d.rate / 8.0 * d.channels;
						header_ = d.form == "dsf" ? 92 : have - d.audio.size();
						too_much_ = ways_.drops_dsd || (ways_.drops_dsf && d.form == "dsf");
					}
					audio_bytes_ = have > header_ ? have - header_ : 0;
					settle();
					played = played_now();
					rate = byte_rate_;
					enough = gives_up();
				}
				if (only_looking && have >= 300) break;
				if (enough) {
					std::lock_guard lock(mutex_);
					set_state("STOPPED");
					fetching_ = false;
					return;
				}
				// Full for now: what it holds is more than a second and a half (or what its ways say) ahead of what it has played.
				if (rate > 0 && (double)(have > header_ ? have - header_ : 0) / rate - played > ways_.holds) {
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
					continue;
				}
				// How fast it fetches, over the last quarter of a second.
				{
					std::lock_guard lock(mutex_);
					const double since = std::chrono::duration<double>(Clock::now() - window_at).count();
					if (since >= 0.25) {
						busy_ = rate > 0 && (double)(have - window_bytes) / rate / since > 2.0;
						window_at = Clock::now();
						window_bytes = have;
					}
				}
				if (ways_.slow_rate > 0 && played > ways_.slow_after) {
					if (slow_bytes == 0) {
						slow_bytes = have;
						slow_at = Clock::now();
					}
					if ((double)(have - slow_bytes) > ways_.slow_rate * std::chrono::duration<double>(Clock::now() - slow_at).count()) {
						std::this_thread::sleep_for(std::chrono::milliseconds(2));
						continue;
					}
				}
				const size_t most = only_looking ? std::min<size_t>(room.size(), 300 - have) : slow_bytes > 0 ? 4096 : room.size();
				const long n = connection.read(buffer, most, 50);
				if (n == 0) {
					// The end of what there is: played out, then it stops.
					{
						std::lock_guard lock(mutex_);
						busy_ = false;                  // no more fetching while the last samples play
						ended_under_it_ = true;
						ended_at_ = Clock::now();
					}
					for (;;) {
						if (quit_fetch_ || stop_) return;
						{
							std::lock_guard lock(mutex_);
							settle();
							if (gives_up() || byte_rate_ == 0 || played_now() >= (double)audio_bytes_ / byte_rate_ - 0.01) {
								set_state("STOPPED");
								fetching_ = false;
								return;
							}
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(5));
					}
				}
				if (n < 0) continue;                   // nothing just now
				std::lock_guard lock(mutex_);
				fetched_[index].body.insert(fetched_[index].body.end(), buffer, buffer + n);
				++reads_;
			}
		}
	}

	const Ways ways_;
	arietta::net::Listener listener_;
	std::thread server_, fetcher_;
	std::atomic<bool> stop_{false}, quit_fetch_{false}, refuses_next_{false};
	mutable std::mutex mutex_;
	std::vector<std::string> orders_;
	std::vector<Fetch> fetched_;
	std::string state_ = "NO_MEDIA_PRESENT", address_, described_;
	bool fetching_ = false;
	double played_ = 0;                // seconds it has played of what it is playing
	Clock::time_point since_ = Clock::now();
	size_t audio_bytes_ = 0, header_ = 0;
	bool too_much_ = false;
	double byte_rate_ = 0;
	bool ended_under_it_ = false;      // the stream it was fetching was ended by the other side
	Clock::time_point at_rest_from_ = Clock::now(), ended_at_ = Clock::now();
	std::vector<std::string> faults_;
	int questions_ = 0;
	int reads_ = 0;
	bool busy_ = false;               // fetching faster than twice as fast as it plays
	bool filling_ = false;             // told to play, and no sound yet
	Clock::time_point sound_from_ = Clock::now(), stale_until_ = Clock::now();
	std::string old_address_;
	double last_played_ = 0;           // how far it had played what it is at when it was paused or stopped
	arietta::net::Stream old_;         // the connection it had (keeps_old_open)
	double old_place_ = 0, last_place_ = 0;
};

}  // namespace fake
