// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An AirPlay receiver for the tests (airplay.h): RTSP's orders on a connection, the audio as RTP
// packets of Apple Lossless over UDP, and the two small streams beside it, as the open-source
// receivers take them. It plays by the sender's sync packets, as a receiver does: the frame they
// name is heard at the time they name, what has not come by its time is silence, and a FLUSH
// throws away what was not heard yet. What it "heard" (`heard()`: every frame, silence
// included, from the first sync on) is there to be looked at; it makes no sound.
//
// It notes the orders it was given (`orders()`) and what no sender should do to it (`faults()`:
// being told to set its volume, a packet it cannot read, audio before it was told to play), and
// can lose packets and ask for them again, refuse a stream, or go away.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/airplay.h"
#include "engine/net.h"

namespace fake {

struct AirPlayWays {
	int refuse_announce = 0;                       // the status ANNOUNCE is answered with (453: in use, 401: a password); 0 takes it
	int lose_every = 0;                            // the n-th audio packet is lost the first time, and asked for again
	int gone_after_ms = 0;                         // after so long playing it closes the connection and answers no more
	bool taken_only = false;                       // ... or, another device having taken it, closes the connection and lets the next sender in
	bool silent_after = false;                     // ... or keeps the connection, and answers nothing any more
	// It wants to be introduced (POST /auth-setup) before a stream is described, and refuses
	// ANNOUNCE with 403 otherwise, as an AV receiver of 2026 does (AirTunes 366.0, et=0,4).
	bool wants_auth_setup = false;
	// It asks the sender the time at SETUP, before it answers (an AV receiver gave no answer to
	// SETUP while its questions could not reach the sender); asked in vain, "500" after so long.
	bool asks_time_at_setup = true;
	int time_wait_ms = 3000;
	// A firewall at the sender drops its questions about the time: they never get there, and it
	// holds its answer to SETUP back, for ever (as an AV receiver did).
	bool firewalled = false;
	int slow_orders_ms = 0;                        // OPTIONS and SET_PARAMETER are answered so late once it plays
	std::atomic<bool>* hangs = nullptr;            // set: from then on it answers nothing
	uint32_t audio_latency = 11025;                // what it says it needs, in its answer to RECORD (0: says nothing)
	std::vector<std::string> txt = {"et=0", "cn=0,1", "tp=UDP", "am=Stand-in"};
};

class AirPlay {
public:
	using Clock = std::chrono::steady_clock;

	explicit AirPlay(AirPlayWays ways = {}) : ways_(std::move(ways)) {
		listener_.listen(0, nullptr, true);
		server_ = std::thread([this] { serve(); });
	}
	~AirPlay() {
		stop_ = true;
		if (server_.joinable()) server_.join();
		end_streams();
		listener_.close();
	}
	AirPlay(const AirPlay&) = delete;
	AirPlay& operator=(const AirPlay&) = delete;

	arietta::AirPlayDevice device() const {
		arietta::AirPlayDevice d;
		d.address = "127.0.0.1";
		d.port = listener_.port();
		d.name = "Test AirPlay";
		d.model = "Stand-in";
		d.txt = ways_.txt;
		return d;
	}
	std::vector<std::string> orders() const {
		std::lock_guard lock(mutex_);
		return orders_;
	}
	std::vector<std::string> faults() const {
		std::lock_guard lock(mutex_);
		return faults_;
	}
	// What it was told to show: "Title|Artist|Album @RTP" and "progress START/NOW/END @RTP".
	std::vector<std::string> shown() const {
		std::lock_guard lock(mutex_);
		return shown_;
	}
	// The RTP time of the first audio packet after the last RECORD or FLUSH (its frame 0).
	uint32_t base() const {
		std::lock_guard lock(mutex_);
		return base_;
	}
	// Left and right in turn, from the first sync on.
	std::vector<int16_t> heard() const {
		std::lock_guard lock(mutex_);
		return heard_;
	}
	int resent() const {
		std::lock_guard lock(mutex_);
		return resent_;
	}
	// The port the sender named for the time at the last SETUP.
	uint16_t client_timing_port() const {
		std::lock_guard lock(mutex_);
		return client_timing_;
	}
	int timing_answers() const {
		std::lock_guard lock(mutex_);
		return timing_answers_;
	}
	uint32_t latency() const {
		std::lock_guard lock(mutex_);
		return latency_;
	}

private:
	struct Request {
		std::string method, uri;
		std::vector<std::pair<std::string, std::string>> headers;
		std::string body;
		std::string header(const std::string& name) const {
			for (const auto& [n, v] : headers)
				if (n == name) return v;
			return {};
		}
	};

	static std::string rtp_info(const Request& r) {
		const std::string info = r.header("rtp-info");
		const size_t at = info.find("rtptime=");
		return at == std::string::npos ? std::string("?") : info.substr(at + 8);
	}
	// DMAP's list item: its name, artist and album, each a tag, a length and the text.
	static std::string dmap_names(const std::string& body) {
		std::string title, artist, album;
		const auto walk = [&](const std::string& in, auto&& self) -> void {
			size_t at = 0;
			while (at + 8 <= in.size()) {
				const std::string tag = in.substr(at, 4);
				const uint32_t n = (uint32_t)(uint8_t)in[at + 4] << 24 | (uint32_t)(uint8_t)in[at + 5] << 16 | (uint32_t)(uint8_t)in[at + 6] << 8 | (uint8_t)in[at + 7];
				if (at + 8 + n > in.size()) return;
				const std::string value = in.substr(at + 8, n);
				if (tag == "mlit") self(value, self);
				else if (tag == "minm") title = value;
				else if (tag == "asar") artist = value;
				else if (tag == "asal") album = value;
				at += 8 + n;
			}
		};
		walk(body, walk);
		return title + "|" + artist + "|" + album;
	}

	static std::string lower(std::string s) {
		for (char& c : s)
			if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
		return s;
	}

	bool read_request(arietta::net::Stream& c, Request& r) {
		std::string head;
		char ch;
		while (head.find("\r\n\r\n") == std::string::npos) {
			if (stop_) return false;
			const long got = c.read(&ch, 1, 100);
			if (got == 0) return false;
			if (got < 0) {
				if (!head.empty() || c.ended()) return false;      // (a connection cut in the middle of an answer is no end on Windows)
				continue;
			}
			head.push_back(ch);
			if (head.size() > 16384) return false;
		}
		size_t at = head.find("\r\n");
		const std::string first = head.substr(0, at);
		const size_t space = first.find(' ');
		r.method = first.substr(0, space);
		r.uri = first.substr(space + 1, first.find(' ', space + 1) - space - 1);
		at += 2;
		while (at < head.size()) {
			const size_t end = head.find("\r\n", at);
			const std::string line = head.substr(at, end - at);
			at = end + 2;
			if (line.empty()) break;
			const size_t colon = line.find(':');
			std::string value = line.substr(colon + 1);
			while (!value.empty() && value.front() == ' ') value.erase(value.begin());
			r.headers.emplace_back(lower(line.substr(0, colon)), value);
		}
		const size_t length = (size_t)std::atol(r.header("content-length").c_str());
		r.body.resize(length);
		size_t got = 0;
		while (got < length) {
			const long n = c.read(r.body.data() + got, length - got, 2000);
			if (n <= 0) return false;
			got += (size_t)n;
		}
		return true;
	}

	void answer(arietta::net::Stream& c, const Request& r, int status, const std::string& reason, const std::string& more = {}) {
		const std::string text = "RTSP/1.0 " + std::to_string(status) + " " + reason + "\r\nCSeq: " + r.header("cseq") + "\r\nServer: AirTunes/366.0\r\n" + more + "\r\n";
		c.write_all(text.data(), text.size(), 2000);
	}

	static std::string transport_part(const std::string& transport, const std::string& name) { return arietta::transport_value(transport, name); }

	// The time asked of the sender, at its timing port, from this receiver's; true once an answer
	// came that names the question.
	bool time_told() {
		const Clock::time_point until = Clock::now() + std::chrono::milliseconds(ways_.time_wait_ms);
		if (ways_.firewalled) {
			while (Clock::now() < until && !stop_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
			return false;
		}
		Clock::time_point asked{};
		uint64_t asked_ntp = 0;
		while (Clock::now() < until && !stop_) {
			if (Clock::now() - asked > std::chrono::milliseconds(500)) {
				asked = Clock::now();
				asked_ntp = ntp_now();
				std::string q(32, '\0');
				q[0] = (char)0x80;
				q[1] = (char)0xD2;
				q[3] = 7;
				for (int i = 0; i < 8; ++i) q[24 + (size_t)i] = (char)(asked_ntp >> (56 - 8 * i));
				timing_.send("127.0.0.1", client_timing_, q);
			}
			std::string p, from;
			if (!timing_.receive(p, from, 20)) continue;
			if (p.size() >= 32 && (uint8_t)p[1] == 0xD3 && ((uint64_t)get32(p, 8) << 32 | get32(p, 12)) == asked_ntp) {
				std::lock_guard lock(mutex_);
				++timing_answers_;
				return true;
			}
		}
		return false;
	}

	void serve() {
		while (!stop_) {
			arietta::net::Stream c = listener_.accept(100);
			if (!c.valid()) continue;
			const Clock::time_point began = Clock::now();
			bool recording = false, introduced = false;
			Request r;
			bool silent = false;
			while (!stop_) {
				if (ways_.gone_after_ms && recording && Clock::now() - began > std::chrono::milliseconds(ways_.gone_after_ms)) {
					if (ways_.silent_after) silent = true;
					else {
						// Taken by another device: it closes the connection, and the stream ends.
						end_streams();
						{
							std::lock_guard lock(mutex_);
							orders_.push_back("(taken by another device)");
						}
						if (!ways_.taken_only) gone_ = true;
						break;
					}
				}
				Request q;
				if (!c.readable(50)) continue;
				if (!read_request(c, q)) break;
				if (silent || (ways_.hangs && *ways_.hangs)) continue;
				r = q;
				if (recording && (r.method == "OPTIONS" || r.method == "SET_PARAMETER")) std::this_thread::sleep_for(std::chrono::milliseconds(ways_.slow_orders_ms));
				{
					std::lock_guard lock(mutex_);
					const std::string type = r.header("content-type");
					orders_.push_back(r.method != "SET_PARAMETER" ? r.method
					                  : type == "application/x-dmap-tagged" ? std::string("SET_PARAMETER names")
					                                                         : "SET_PARAMETER " + r.body.substr(0, r.body.find(':')));
					if (r.method == "SET_PARAMETER" && r.body.rfind("volume", 0) == 0) faults_.push_back("its volume was set");
					// What its display would show: the names, and where the track is.
					if (r.method == "SET_PARAMETER" && type == "application/x-dmap-tagged") shown_.push_back(dmap_names(r.body) + " @" + rtp_info(r));
					if (r.method == "SET_PARAMETER" && type == "text/parameters" && r.body.rfind("progress: ", 0) == 0)
						shown_.push_back("progress " + r.body.substr(10, r.body.find('\r') - 10) + " @" + rtp_info(r));
				}
				if (r.method == "OPTIONS") {
					answer(c, r, 200, "OK", "Public: ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER, POST\r\n");
				} else if (r.method == "POST" && r.uri == "/auth-setup") {
					// A byte for "not encrypted" and a public key of 32; its answer is its own key,
					// a certificate and a signature (made up here: the sender does not check them).
					if (r.body.size() != 33 || r.body[0] != 0x01 || r.header("content-type") != "application/octet-stream") {
						std::lock_guard lock(mutex_);
						faults_.push_back("an introduction not as AirPlay's: " + std::to_string(r.body.size()) + " bytes");
						answer(c, r, 400, "Bad Request");
						continue;
					}
					introduced = true;
					std::string body(1076, '\0');
					for (size_t i = 0; i < body.size(); ++i) body[i] = (char)(i * 37 + 11);
					const std::string text = "RTSP/1.0 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\nContent-Type: application/octet-stream\r\nServer: AirTunes/366.0\r\nCSeq: " +
					                         r.header("cseq") + "\r\n\r\n" + body;
					c.write_all(text.data(), text.size(), 2000);
				} else if (r.method == "ANNOUNCE") {
					if (ways_.refuse_announce) {
						answer(c, r, ways_.refuse_announce, ways_.refuse_announce == 453 ? "Not Enough Bandwidth" : "Unauthorized");
						continue;
					}
					if (ways_.wants_auth_setup && !introduced) {
						answer(c, r, 403, "Forbidden");
						continue;
					}
					if (introduced && r.body.find("a=min-latency:") == std::string::npos) {
						std::lock_guard lock(mutex_);
						faults_.push_back("introduced, and not told the least lateness");
					}
					if (r.body.find("a=rtpmap:96 AppleLossless") == std::string::npos || r.body.find("a=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100") == std::string::npos) {
						std::lock_guard lock(mutex_);
						faults_.push_back("a stream it was not told the form of: " + r.body);
					}
					answer(c, r, 200, "OK");
				} else if (r.method == "SETUP") {
					const std::string t = r.header("transport");
					{
						std::lock_guard lock(mutex_);
						client_control_ = (uint16_t)std::atoi(transport_part(t, "control_port").c_str());
						client_timing_ = (uint16_t)std::atoi(transport_part(t, "timing_port").c_str());
					}
					end_streams();
					audio_.open(0);
					control_.open(0);
					timing_.open(0);
					if (ways_.asks_time_at_setup && !time_told()) {
						if (!ways_.firewalled) answer(c, r, 500, "Internal Server Error");
						continue;
					}
					stop_streams_ = false;
					streams_ = std::thread([this] { take_packets(); });
					answer(c, r, 200, "OK",
					       "Transport: RTP/AVP/UDP;unicast;mode=record;server_port=" + std::to_string(audio_.port()) + ";control_port=" + std::to_string(control_.port()) +
					           ";timing_port=" + std::to_string(timing_.port()) + "\r\nSession: 1\r\nAudio-Jack-Status: connected; type=analog\r\n");
				} else if (r.method == "RECORD") {
					recording = true;
					{
						std::lock_guard lock(mutex_);
						recording_ = true;
					}
					answer(c, r, 200, "OK", ways_.audio_latency ? "Audio-Latency: " + std::to_string(ways_.audio_latency) + "\r\n" : std::string());
				} else if (r.method == "FLUSH") {
					{
						std::lock_guard lock(mutex_);
						// What has not been heard is thrown away, and nothing plays until the next sync;
						// packets from before the time it names that are still on their way are too.
						packets_.clear();
						playing_ = false;
						const std::string rtptime = transport_part(r.header("rtp-info"), "rtptime");
						if (!rtptime.empty()) {
							flushed_ = true;
							flush_until_ = rel((uint32_t)std::strtoul(rtptime.c_str(), nullptr, 10));
						}
					}
					answer(c, r, 200, "OK");
				} else if (r.method == "TEARDOWN") {
					answer(c, r, 200, "OK");
					end_streams();
					std::lock_guard lock(mutex_);
					recording_ = false;
					playing_ = false;
					packets_.clear();
				} else {
					answer(c, r, 200, "OK");
				}
			}
			if (gone_) {
				// It answers nobody any more.
				while (!stop_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
		}
	}

	void end_streams() {
		stop_streams_ = true;
		if (streams_.joinable()) streams_.join();
		audio_.close();
		control_.close();
		timing_.close();
	}

	static uint64_t ntp_now() {
		const auto since = std::chrono::system_clock::now().time_since_epoch();
		const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(since);
		const uint64_t nanos = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(since - seconds).count();
		return ((uint64_t)seconds.count() + 2208988800ull) << 32 | ((nanos << 32) / 1000000000ull);
	}
	static double seconds_of(uint64_t ntp) { return (double)(ntp >> 32) + (double)(ntp & 0xFFFFFFFFu) / 4294967296.0; }
	static uint32_t get32(const std::string& p, size_t at) {
		return (uint32_t)(uint8_t)p[at] << 24 | (uint32_t)(uint8_t)p[at + 1] << 16 | (uint32_t)(uint8_t)p[at + 2] << 8 | (uint8_t)p[at + 3];
	}
	static uint16_t get16(const std::string& p, size_t at) { return (uint16_t)((uint8_t)p[at] << 8 | (uint8_t)p[at + 1]); }

	// The mutex is held.
	int64_t rel(uint32_t rtp) {
		if (!based_) {
			based_ = true;
			base_ = rtp;
		}
		return (int64_t)(int32_t)(rtp - base_);
	}

	void take_audio(const std::string& p, bool again) {
		// The mutex is held.
		if (p.size() < 12 || ((uint8_t)p[1] & 0x7F) != 0x60) {
			faults_.push_back("a packet that is no audio on the audio port");
			return;
		}
		if (!recording_) faults_.push_back("audio before it was told to play");
		std::vector<int16_t> samples;
		if (!arietta::alac_unframe((const uint8_t*)p.data() + 12, p.size() - 12, samples) || samples.size() != 352 * 2) {
			faults_.push_back("a packet it could not read");
			return;
		}
		const uint16_t seq = get16(p, 2);
		if (!again && ways_.lose_every && ++count_ % ways_.lose_every == 0) {
			// Lost on the way: asked for again.
			std::string ask("\x80\xD5\x00\x01", 4);
			ask += (char)(seq >> 8);
			ask += (char)seq;
			ask += std::string("\x00\x01", 2);
			control_.send("127.0.0.1", client_control_, ask);
			return;
		}
		if (again) ++resent_;
		if (based_on_sync_) {
			// The music counts, not the sync that came before it.
			const int64_t off = (int32_t)(get32(p, 4) - base_);
			base_ = get32(p, 4);
			anchor_ -= off;
			cursor_ -= off;
			based_on_sync_ = false;
		}
		const int64_t at = rel(get32(p, 4));
		if (playing_ && at + 352 <= cursor_) return;          // too late: heard as silence already
		if (flushed_ && at < flush_until_) return;              // thrown away by a FLUSH
		packets_[at] = std::move(samples);
	}

	void take_packets() {
		Clock::time_point asked{};
		uint64_t asked_ntp = 0;
		while (!stop_streams_) {
			std::string p, from;
			bool any = false;
			while (audio_.receive(p, from, 0)) {
				std::lock_guard lock(mutex_);
				take_audio(p, false);
				any = true;
			}
			while (control_.receive(p, from, 0)) {
				any = true;
				std::lock_guard lock(mutex_);
				if (p.size() >= 20 && (uint8_t)p[1] == 0xD4) {
					// Sync: the frame `now - latency` is heard at the time it names.
					const uint32_t minus = get32(p, 4), now = get32(p, 16);
					latency_ = now - minus;
					// (The two ports are read one after the other, so the first sync can come before the first music.)
					if (!based_) {
						rel(now);
						based_on_sync_ = true;
					}
					anchor_ = rel(minus);
					anchor_at_ = seconds_of((uint64_t)get32(p, 8) << 32 | get32(p, 12));
					if ((uint8_t)p[0] & 0x10 || !playing_) {
						playing_ = true;
						cursor_ = anchor_;
					}
				} else if (p.size() > 16 && (uint8_t)p[1] == 0xD6) {
					take_audio(p.substr(4), true);
				} else {
					faults_.push_back("a packet it did not understand on the control port");
				}
			}
			while (timing_.receive(p, from, 0)) {
				any = true;
				std::lock_guard lock(mutex_);
				if (p.size() >= 32 && (uint8_t)p[1] == 0xD3 && ((uint64_t)get32(p, 8) << 32 | get32(p, 12)) == asked_ntp) ++timing_answers_;
			}
			if (Clock::now() - asked > std::chrono::milliseconds(500) && client_timing_) {
				// What is the time on your clock?
				asked = Clock::now();
				asked_ntp = ntp_now();
				std::string q(32, '\0');
				q[0] = (char)0x80;
				q[1] = (char)0xD2;
				q[3] = 7;
				for (int i = 0; i < 8; ++i) q[24 + (size_t)i] = (char)(asked_ntp >> (56 - 8 * i));
				timing_.send("127.0.0.1", client_timing_, q);
			}
			play();
			if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}

	void play() {
		std::lock_guard lock(mutex_);
		if (!playing_) return;
		const double now = seconds_of(ntp_now());
		const int64_t due = anchor_ + (int64_t)((now - anchor_at_) * 44100.0);
		while (cursor_ < due) {
			auto it = packets_.upper_bound(cursor_);
			const std::vector<int16_t>* packet = nullptr;
			int64_t from = 0;
			if (it != packets_.begin()) {
				--it;
				if (cursor_ < it->first + 352) {
					packet = &it->second;
					from = it->first;
				}
			}
			if (packet) {
				const size_t i = (size_t)(cursor_ - from) * 2;
				heard_.push_back((*packet)[i]);
				heard_.push_back((*packet)[i + 1]);
			} else {
				heard_.push_back(0);
				heard_.push_back(0);
			}
			++cursor_;
		}
		while (!packets_.empty() && packets_.begin()->first + 352 <= cursor_) packets_.erase(packets_.begin());
	}

	AirPlayWays ways_;
	arietta::net::Listener listener_;
	std::atomic<bool> stop_{false}, stop_streams_{false}, gone_{false};
	std::thread server_, streams_;
	arietta::net::Packets audio_, control_, timing_;
	uint16_t client_control_ = 0, client_timing_ = 0;
	mutable std::mutex mutex_;
	std::vector<std::string> orders_, faults_, shown_;
	std::vector<int16_t> heard_;
	std::map<int64_t, std::vector<int16_t>> packets_;
	bool recording_ = false, playing_ = false, based_ = false, based_on_sync_ = false, flushed_ = false;
	int64_t flush_until_ = 0;
	uint32_t base_ = 0, latency_ = 0;
	int64_t anchor_ = 0, cursor_ = 0;
	double anchor_at_ = 0;
	int count_ = 0, resent_ = 0, timing_answers_ = 0;
};

}  // namespace fake
