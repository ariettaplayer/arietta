// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A station on the network for the tests: a server on this computer that answers the way an
// Icecast or SHOUTcast server does, sends audio as it is made, says what it plays within the
// stream ("icy-metaint"), and misbehaves on demand. Tests never talk to a real station.
//
// The audio is a WAV of 24-bit samples that count: frame i of the station's own clock holds
// i + 1 in every channel (wrapping at 2^23), so a test can tell from what was heard whether
// anything was lost, doubled or jumped over.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "engine/net.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

namespace fake {

struct StationOptions {
	uint32_t rate = 48000;
	unsigned channels = 2;
	double speed = 0;               // how fast it sends against real time; 0: as fast as it is taken
	double burst = 2.0;             // with a speed: seconds sent at once to a new listener
	size_t metaint = 0;             // bytes of the stream between two pieces of what it says (0: says nothing)
	std::vector<std::pair<uint64_t, std::string>> titles;   // from which frame on it says it plays what
	std::string name;               // its "icy-name"
	std::string genre;
	uint64_t drop_after = 0;        // the first connection ends after so many frames of audio
	uint64_t drop_after_return = 0; // and every later one after so many
	int drops = 1 << 30;            // how many connections in all end so; those after them go on
	uint64_t skip_on_return = 0;    // a listener who comes again finds it this many frames further on
	uint32_t rate_on_return = 0;    // not 0: a listener who comes again finds it sending at this rate
	bool empty_on_return = false;   // a listener who comes again gets a WAV's head and nothing in it
	uint64_t stall_after = 0;       // in the first connection, stops sending after so many frames...
	double stall_for = 0;           // ... for so long
	int refuse = 0;                 // the first so many connections get "503"
	bool mute = false;              // takes connections and never answers
	std::string redirect;           // answers every request with "302" to this
	uint64_t length = 0;            // frames; not 0: a file on a web server that says how long it is
	bool ranges = false;            // such a file: the server takes "Range: bytes=N-" (and says so)
	// Not empty: a file on a web server that is these bytes (as fast as taken; `ranges` as above),
	// sent as `file_type`. The station's own counting WAV and what it says are not sent then.
	std::vector<uint8_t> file;
	std::string file_type = "application/octet-stream";
	bool no_length = false;         // such a file sent without a word of how long it is
	std::vector<uint8_t> file_on_return;   // not empty: what a listener who comes again gets in place of it
	// A station of HTTP Live Streaming: segments listed in a playlist that grows as time goes on
	// (three at once to begin with). Each segment is 0.96 s of MPEG audio (Layer II, 40 frames,
	// made by FFmpeg's encoder) holding a tone of its own, `hls_tone(n)` Hz, so that a segment
	// heard twice or not at all shows; one after the other they are one stream.
	bool hls = false;
};

class Station {
public:
	explicit Station(StationOptions o) : o_(std::move(o)) {
		listener_.listen(0, nullptr, true);
		thread_ = std::thread([this] { serve(); });
	}
	~Station() { stop(); }

	std::string url() const { return "http://127.0.0.1:" + std::to_string(listener_.port()) + (o_.hls ? "/live.m3u8" : "/live"); }

	static constexpr unsigned kHlsFrames = 40;               // MPEG audio frames of 1152 samples a segment
	static double hls_tone(uint64_t n) { return 400.0 + 100.0 * (double)(n % 30); }
	int connections() const { return connections_.load(); }
	uint64_t frames_sent() const { return frames_sent_.load(); }    // to every listener so far (not of `file` or `hls`)
	std::string first_request() const {
		std::lock_guard lock(mutex_);
		return requests_.empty() ? std::string() : requests_.front();
	}
	std::vector<std::string> requests() const {
		std::lock_guard lock(mutex_);
		return requests_;
	}
	void stop() {
		if (stopping_.exchange(true)) return;
		if (thread_.joinable()) thread_.join();
		std::vector<std::thread> talks;
		{
			std::lock_guard lock(mutex_);
			talks.swap(talks_);
		}
		for (std::thread& t : talks) t.join();
		listener_.close();
	}

	// What frame i holds in each channel.
	static int32_t value_of(uint64_t i) { return (int32_t)((i + 1) & 0x7FFFFF); }

private:
	void serve() {
		while (!stopping_) {
			arietta::net::Stream connection = listener_.accept(50);
			if (!connection.valid()) continue;
			std::lock_guard lock(mutex_);
			talks_.emplace_back([this, c = std::make_shared<arietta::net::Stream>(std::move(connection))] { talk(*c); });
		}
	}

	void send_file(arietta::net::Stream& c, const std::string& head) {
		std::string folded = head;
		std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char x) { return (char)std::tolower(x); });
		const std::vector<uint8_t>& file = connections_ > 1 && !o_.file_on_return.empty() ? o_.file_on_return : o_.file;
		const uint64_t total = file.size();
		uint64_t from = 0;
		std::string answer = "HTTP/1.0 200 OK\r\nContent-Type: " + o_.file_type + "\r\n";
		if (o_.ranges) {
			const size_t r = folded.find("range: bytes=");
			if (r != std::string::npos) {
				from = std::strtoull(folded.c_str() + r + 13, nullptr, 10);
				if (from >= total) {
					const std::string no = "HTTP/1.0 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
					c.write_all(no.data(), no.size(), 1000);
					return;
				}
				answer.replace(0, answer.find("\r\n"), "HTTP/1.0 206 Partial Content");
				answer += "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(total - 1) + "/" + std::to_string(total) + "\r\n";
			}
			answer += "Accept-Ranges: bytes\r\n";
		}
		if (!o_.no_length) answer += "Content-Length: " + std::to_string(total - from) + "\r\n";
		answer += "\r\n";
		if (!c.write_all(answer.data(), answer.size(), 2000)) return;
		for (uint64_t at = from; at < total && !stopping_;) {
			const size_t n = (size_t)std::min<uint64_t>(65536, total - at);
			if (!c.write_all(reinterpret_cast<const char*>(file.data() + at), n, 2000)) return;
			at += n;
		}
	}

	std::string wav_head(uint32_t rate) const {
		std::string h;
		const auto u32 = [&](uint32_t v) {
			for (int b = 0; b < 4; ++b) h.push_back((char)(v >> (8 * b)));
		};
		const auto u16 = [&](uint16_t v) {
			h.push_back((char)v);
			h.push_back((char)(v >> 8));
		};
		const uint32_t data = o_.length ? (uint32_t)(o_.length * o_.channels * 3) : 0xFFFFFFFFu;
		h += "RIFF";
		u32(o_.length ? data + 36 : 0xFFFFFFFFu);
		h += "WAVEfmt ";
		u32(16);
		u16(1);
		u16((uint16_t)o_.channels);
		u32(rate);
		u32(rate * o_.channels * 3);
		u16((uint16_t)(o_.channels * 3));
		u16(24);
		h += "data";
		u32(data);
		return h;
	}

	std::string title_at(uint64_t frame) const {
		std::string t;
		for (const auto& [from, what] : o_.titles)
			if (from <= frame) t = what;
		return t;
	}

	void talk(arietta::net::Stream& c) {
		const int which = ++connections_;
		// The request's head.
		std::string head;
		char ch[1024];
		while (head.find("\r\n\r\n") == std::string::npos && head.size() < 16384 && !stopping_) {
			const long n = c.read(ch, sizeof ch, 100);
			if (n == 0) return;
			if (n > 0) head.append(ch, (size_t)n);
		}
		{
			std::lock_guard lock(mutex_);
			requests_.push_back(head);
		}
		if (o_.mute) {
			while (!stopping_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
			return;
		}
		if (which <= o_.refuse) {
			const std::string no = "HTTP/1.0 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n";
			c.write_all(no.data(), no.size(), 1000);
			return;
		}
		if (!o_.redirect.empty()) {
			const std::string there = "HTTP/1.0 302 Found\r\nLocation: " + o_.redirect + "\r\nContent-Length: 0\r\n\r\n";
			c.write_all(there.data(), there.size(), 1000);
			return;
		}
		if (o_.hls) {
			hls(c, head);
			return;
		}
		if (!o_.file.empty()) {
			send_file(c, head);
			return;
		}
		std::string folded = head;
		std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char x) { return (char)std::tolower(x); });
		const bool says = o_.metaint > 0 && !o_.length && folded.find("icy-metadata: 1") != std::string::npos;
		std::string answer = "HTTP/1.0 200 OK\r\nContent-Type: audio/wav\r\n";
		if (!o_.name.empty()) answer += "icy-name: " + o_.name + "\r\n";
		if (!o_.genre.empty()) answer += "icy-genre: " + o_.genre + "\r\n";
		if (says) answer += "icy-metaint: " + std::to_string(o_.metaint) + "\r\n";
		const uint32_t rate = which > 1 && o_.rate_on_return ? o_.rate_on_return : o_.rate;
		const std::string wav = wav_head(rate);
		if (which > 1 && o_.empty_on_return) {
			answer += "\r\n" + wav;
			c.write_all(answer.data(), answer.size(), 2000);
			return;
		}
		const uint64_t total = wav.size() + o_.length * o_.channels * 3;
		// A file on a server that takes ranges: from the byte asked for.
		uint64_t from_byte = 0;
		if (o_.length && o_.ranges) {
			const size_t r = folded.find("range: bytes=");
			if (r != std::string::npos) from_byte = std::strtoull(folded.c_str() + r + 13, nullptr, 10);
			if (from_byte >= total) {
				const std::string no = "HTTP/1.0 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n";
				c.write_all(no.data(), no.size(), 1000);
				return;
			}
			if (r != std::string::npos) {
				answer.replace(0, answer.find("\r\n"), "HTTP/1.0 206 Partial Content");
				answer += "Content-Range: bytes " + std::to_string(from_byte) + "-" + std::to_string(total - 1) + "/" + std::to_string(total) + "\r\n";
			}
			answer += "Accept-Ranges: bytes\r\n";
		}
		if (o_.length) answer += "Content-Length: " + std::to_string(total - from_byte) + "\r\n";
		answer += "\r\n";
		if (!c.write_all(answer.data(), answer.size(), 2000)) return;

		// The body: the WAV's head, then frames from where the station's clock is.
		uint64_t frame;
		{
			std::lock_guard lock(mutex_);
			if (which > 1) next_frame_ += o_.skip_on_return;
			frame = o_.length ? 0 : next_frame_;
		}
		std::string body = wav;
		size_t since_meta = 0;
		std::string said;
		uint64_t sent = 0;
		const auto start = std::chrono::steady_clock::now();
		const size_t fb = o_.channels * 3;
		size_t drop = 0;                 // bytes of the first frame before the one asked for
		if (from_byte >= wav.size()) {
			body.clear();
			frame = sent = (from_byte - wav.size()) / fb;
			drop = (size_t)((from_byte - wav.size()) % fb);
		} else {
			body.erase(0, (size_t)from_byte);
		}
		const uint64_t first = sent;
		const uint64_t piece = std::max<uint64_t>(1, rate / 100);   // 10 ms
		while (!stopping_) {
			if (o_.length && sent >= o_.length) break;
			if (which == 1 && o_.drop_after && sent >= o_.drop_after) break;
			if (which > 1 && which <= o_.drops && o_.drop_after_return && sent - first >= o_.drop_after_return) break;
			if (which == 1 && o_.stall_after && sent == o_.stall_after) {
				const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(o_.stall_for);
				while (!stopping_ && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			uint64_t n = piece;
			if (o_.speed > 0) {
				const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
				const uint64_t due = (uint64_t)((o_.burst + t * o_.speed) * rate);
				if (sent - first >= due) {
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
					continue;
				}
				n = std::min<uint64_t>(n, due - (sent - first));
			}
			if (o_.length) n = std::min<uint64_t>(n, o_.length - sent);
			if (which == 1 && o_.drop_after) n = std::min<uint64_t>(n, o_.drop_after - sent);
			if (which == 1 && o_.stall_after && sent < o_.stall_after) n = std::min<uint64_t>(n, o_.stall_after - sent);
			for (uint64_t i = 0; i < n; ++i) {
				const int32_t v = value_of(frame + i);
				for (unsigned k = 0; k < o_.channels; ++k)
					for (int b = 0; b < 3; ++b) body.push_back((char)(v >> (8 * b)));
			}
			if (drop) {
				body.erase(0, drop);
				drop = 0;
			}
			// What it says goes in after every `metaint` bytes, saying what plays at the first
			// frame behind it (a block of zero length where nothing changed).
			std::string out;
			const size_t head_in_body = sent == 0 ? wav.size() : 0;
			if (says) {
				size_t at = 0;
				while (at < body.size()) {
					const size_t take = std::min(body.size() - at, o_.metaint - since_meta);
					out.append(body, at, take);
					at += take;
					since_meta += take;
					if (since_meta == o_.metaint) {
						since_meta = 0;
						const uint64_t behind = frame + (at > head_in_body ? (at - head_in_body + fb - 1) / fb : 0);
						const std::string now = title_at(behind);
						if (now != said) {
							said = now;
							std::string block = "StreamTitle='" + now + "';";
							const size_t units = (block.size() + 15) / 16;
							block.resize(units * 16, '\0');
							out.push_back((char)units);
							out += block;
						} else {
							out.push_back('\0');
						}
					}
				}
			} else {
				out = body;
			}
			body.clear();
			if (!c.write_all(out.data(), out.size(), 2000)) return;
			frame += n;
			sent += n;
			frames_sent_ += n;
			if (!o_.length) {
				std::lock_guard lock(mutex_);
				next_frame_ = std::max(next_frame_, frame);
			}
		}
	}

	// HTTP Live Streaming: the playlist, or a segment of it.
	void hls(arietta::net::Stream& c, const std::string& head) {
		const size_t space = head.find(' ');
		const std::string path = space == std::string::npos ? std::string() : head.substr(space + 1, head.find(' ', space + 1) - space - 1);
		const double seconds = kHlsFrames * 1152.0 / 48000.0;
		std::string body, type;
		{
			std::lock_guard lock(mutex_);
			if (hls_start_ == std::chrono::steady_clock::time_point{}) hls_start_ = std::chrono::steady_clock::now();
		}
		if (path == "/live.m3u8") {
			const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - hls_start_).count();
			const uint64_t listed = std::min<uint64_t>(3 + (uint64_t)(t / seconds), kHlsSegments);
			body = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:0\n";
			for (uint64_t n = 0; n < listed; ++n) body += "#EXTINF:0.960,\nseg-" + std::to_string(n) + ".mp2\n";
			type = "application/vnd.apple.mpegurl";
		} else if (path.rfind("/seg-", 0) == 0) {
			const uint64_t n = std::strtoull(path.c_str() + 5, nullptr, 10);
			std::lock_guard lock(mutex_);
			if (hls_segments_.empty()) hls_segments_ = make_hls_segments();
			if (n < hls_segments_.size()) body = hls_segments_[n];
			type = "audio/mpeg";
		} else {
			const std::string no = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
			c.write_all(no.data(), no.size(), 1000);
			return;
		}
		const std::string answer = "HTTP/1.0 200 OK\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
		if (c.write_all(answer.data(), answer.size(), 2000)) c.write_all(body.data(), body.size(), 5000);
	}

	// The segments: one stream of MPEG audio, encoded as a whole and cut at its frames.
	static constexpr uint64_t kHlsSegments = 30;
	static std::vector<std::string> make_hls_segments() {
		std::vector<std::string> out(kHlsSegments);
		const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MP2);
		if (!codec) return out;
		AVCodecContext* ctx = avcodec_alloc_context3(codec);
		ctx->sample_rate = 48000;
		ctx->sample_fmt = AV_SAMPLE_FMT_S16;
		ctx->bit_rate = 192000;
		av_channel_layout_default(&ctx->ch_layout, 2);
		if (avcodec_open2(ctx, codec, nullptr) < 0) {
			avcodec_free_context(&ctx);
			return out;
		}
		AVFrame* frame = av_frame_alloc();
		AVPacket* packet = av_packet_alloc();
		frame->nb_samples = 1152;
		frame->format = AV_SAMPLE_FMT_S16;
		av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
		frame->sample_rate = 48000;
		av_frame_get_buffer(frame, 0);
		std::vector<std::string> packets;
		const auto take = [&] {
			while (avcodec_receive_packet(ctx, packet) == 0) {
				packets.emplace_back((const char*)packet->data, (size_t)packet->size);
				av_packet_unref(packet);
			}
		};
		double phase = 0;
		for (uint64_t f = 0; f < kHlsSegments * kHlsFrames; ++f) {
			av_frame_make_writable(frame);
			const double step = 2 * 3.14159265358979323846 * hls_tone(f / kHlsFrames) / 48000.0;
			int16_t* s = (int16_t*)frame->data[0];
			for (int i = 0; i < 1152; ++i) {
				s[2 * i] = s[2 * i + 1] = (int16_t)std::lround(8000 * std::sin(phase));
				phase += step;
			}
			frame->pts = (int64_t)(f * 1152);
			avcodec_send_frame(ctx, frame);
			take();
		}
		avcodec_send_frame(ctx, nullptr);
		take();
		for (size_t p = 0; p < packets.size(); ++p)
			if (p / kHlsFrames < kHlsSegments) out[p / kHlsFrames] += packets[p];
		av_packet_free(&packet);
		av_frame_free(&frame);
		avcodec_free_context(&ctx);
		return out;
	}

	StationOptions o_;
	std::vector<std::string> hls_segments_;
	std::chrono::steady_clock::time_point hls_start_{};
	arietta::net::Listener listener_;
	std::atomic<bool> stopping_{false};
	std::atomic<int> connections_{0};
	std::atomic<uint64_t> frames_sent_{0};
	mutable std::mutex mutex_;
	std::vector<std::string> requests_;
	std::vector<std::thread> talks_;
	uint64_t next_frame_ = 0;
	std::thread thread_;
};

}  // namespace fake
