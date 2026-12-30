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
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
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
	int most_rate = 48000;             // (`only_plain`: the most it plays of that)
	int most_bits = 16;
	std::string what_then;             // ... or it does not fall silent (also at what it does not play for `wants_length` and `only_endless`): "error", it says so; "loads", it is TRANSITIONING for ever;
	                                   // "rests", it is PAUSED_PLAYBACK a moment after "play", at zero, and closes the connection after 1.2 s;
	                                   // "stands", it says that it plays, and nothing moves (see `left_over`);
	                                                   // "counts", it shows the error on its own screen alone, says that it plays and counts, and stops
	double counts_for = 14;            // ... after so many seconds
	double left_over = -1;             // the place it gives for a new stream until its first sound (0.6 s): where it was in what it played before, this at first (below 0: zero)
	bool comes_twice = false;          // it opens two connections for a stream at once, and reads one of them
	std::atomic<int>* finds_nothing = nullptr;          // so many orders of what to play are answered "Resource not found", at once and without a look
	bool lets_go = false;              // ... having let go of the stream once it held what it `holds`
	std::string lists_wav = "audio/wav";       // the name it has for a WAV in the list of what it takes
	bool only_listed = false;          // ... and it refuses one under any other name
	std::string only_called;           // ... or under any but this one, whatever it lists
	int finds_nothing_at_first = 0;    // (`finds_nothing`, a number of its own)
	bool wants_length = false;         // stops at once at a stream whose length it is not told
	bool only_endless = false;         // does not play a stream that says how long it is
	bool head_first = false;           // asks for the head alone before it comes for the audio, and says that it cannot play what gives none
	bool wants_ranges = false;         // asks for "bytes=0-", and plays only what is answered as a part of a file
	bool looks_at_the_end = false;     // of a file that has a length: at its last bytes first, for names, and then goes on behind the head
	double in_parts = 0;               // takes so many seconds, closes the connection, and comes again for what follows shortly before it runs out
	bool zero_for_ever = false;        // plays, and says "0:00:00" all along
	int answers_ms = 0;                // every answer comes so late
	bool only_bare = false;            // refuses everything but bare samples ("audio/L16")
	bool says_dsd = false;             // says it takes DSD files (DSF and DSDIFF)
	bool no_dsf = false;               // ... and refuses a DSF when it is offered one
	bool drops_dsf = false;            // ... or fetches it and falls silent
	bool ignores_dsf = false;          // ... or never comes for it
	bool drops_dsd = false;            // falls silent on DSD of either form
	double pretends_for = 0;           // what it falls silent on it says it plays first, at zero, for so many seconds (0: it plays a moment of it)
	int play_takes_ms = 0;             // its answer to "play" comes so late
	std::atomic<bool>* hangs = nullptr;                 // set: from then on it answers nothing
	std::atomic<int>* no_word_of_takes = nullptr;       // so many questions about what it takes are left without an answer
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
	int sticks_from = 1, sticks_to = 1000000;          // (`sticks_after`: in which of its streams, the first is 1)
	double sticks_after = 0;           // so many seconds into a stream it stands still: it goes on saying that it plays, and takes nothing more (0: never)
	// What it answers meanwhile: "" where it is; "nothing" of where it is; "back and forth", that place and one
	// a second before it in turn; "filling", that it is TRANSITIONING; "another" and no answer in turn: another's stream.
	std::string stuck_says;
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
	// What it does with the track that comes next ("SetNextAVTransportURI"): "" it has no such order. "gapless": fetches it
	// when it has all of the one before, and goes over to it without a gap; "names early": so does GStreamer's, and names
	// it as what it plays from when it fetches it; "names never": ... and goes on naming the first one; "counts on": ... and
	// its time runs on from the one before; "late": fetches it when the one before is over, after a moment; "ignores": says
	// yes, and stops at the end; "refuses": says no; "at once": plays it at once; "twice": plays the one before again
	// first; "again": plays the last one it was told of again when that is over.
	std::string next;
	// Told to jump to a time in what it plays ("Seek"): "": it has no such order; "anew": it lets go of what it fetches and
	// comes for the rest from there, as a television does; "within": ... but only where it has not fetched that place
	// yet; "refuses": says no; "nowhere": says yes, and comes for nothing.
	std::string jumps;
	// Told what to play while it plays something: "": it goes over to that, where it takes what it is sent as files (any other
	// is not to be told so); "refuses": says no; "nowhere": says yes, and comes for nothing.
	std::string over;
	// Told to stop, it says that it has; and its reader goes on for half a second with what it had open. Cut off there, it
	// asks again, and told that there is no such thing it shows "file not supported": its player closes 1.5 s
	// later, whatever that plays by then, and it goes on saying that it plays. (A television.)
	bool reads_on = false;
	double begins_for = 0;             // told to stop within so many seconds of "play", it loads the next one for ever (an AV receiver)
	int loads = 0;                     // the how manieth of its streams it loads for ever, taking the music (1: the first; 0: none)
	std::string name = "Test Player";
};

class Renderer {
public:
	using Ways = RendererWays;
	struct Fetch {
		std::string address, kind;     // what it was told to play, and what kind of audio the answer said it is
		std::string request;           // the first line of what it asked for last
		std::vector<uint8_t> body;     // everything it got, as it came
		std::string head, described;   // the head of the answer, and what it was told about the audio
		double played = 0;             // seconds of it that were heard
		size_t header = 0;             // bytes before the audio in it
		double byte_rate = 0;
	};
	// The music in a stream: what stands behind the head of a WAV (all of bare samples). One that says how long it is goes
	// on with silence behind it, until the player is told to stop: that is left out.
	static std::vector<uint8_t> music_of(const Fetch& fetch) {
		const bool wav = fetch.body.size() >= 44 && std::memcmp(fetch.body.data(), "RIFF", 4) == 0;
		std::vector<uint8_t> audio(fetch.body.begin() + (wav ? 44 : 0), fetch.body.end());
		if (fetch.head.find("Content-Length: ") == std::string::npos) return audio;
		const size_t frame = wav ? std::max<size_t>(1, fetch.body[32]) : 4;
		size_t end = audio.size() / frame * frame;
		while (end >= frame && std::all_of(audio.begin() + (long)(end - frame), audio.begin() + (long)end, [](uint8_t b) { return b == 0; })) end -= frame;
		audio.resize(end);
		return audio;
	}
	// What was heard of all it was told to play, one after the other.
	std::vector<uint8_t> heard() const {
		std::lock_guard lock(mutex_);
		std::vector<uint8_t> all;
		for (const Fetch& f : fetched_) {
			if (f.byte_rate <= 0 || f.body.size() <= f.header) continue;
			const size_t frame = f.header >= 44 ? (size_t)(f.body[32] | f.body[33] << 8) : 4;
			const size_t n = std::min(f.body.size() - f.header, (size_t)(f.played * f.byte_rate / (double)frame + 0.5) * frame);
			all.insert(all.end(), f.body.begin() + (long)f.header, f.body.begin() + (long)(f.header + n));
		}
		return all;
	}

	explicit Renderer(Ways ways = {}) : ways_(std::move(ways)) {
		listener_.listen(0, nullptr, true);
		server_ = std::thread([this] { serve(); });
	}
	~Renderer() {
		stop_ = true;
		end_fetch();
		if (reader_.joinable()) reader_.join();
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
	// How much of its nth stream it has, without a copy of it all (asked again and again, those copies kept
	// the player itself from getting on, on a slow machine).
	size_t fetched_bytes(size_t nth) const {
		std::lock_guard lock(mutex_);
		return nth < fetched_.size() ? fetched_[nth].body.size() : 0;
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
	double jumped_within() const {
		std::lock_guard lock(mutex_);
		return jumped_within_;
	}
	int errors_shown() const { return errors_shown_; }
	// The time it shows.
	double shows() const {
		std::lock_guard lock(mutex_);
		return counted_before_ + played_now();
	}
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

	// The mutex is held. How far it has really got in what it plays now is written down with it.
	void note_played() {
		if (fetched_.empty() || too_much_ || byte_rate_ <= 0) return;
		fetched_.back().played = std::max(fetched_.back().played, played_now());
		fetched_.back().header = header_;
		fetched_.back().byte_rate = byte_rate_;
	}
	double played_now() const {
		if (closed_) return closed_at_;
		if (too_much_ && !counts() && (ways_.pretends_for > 0 || !ways_.what_then.empty())) return 0;
		double played = played_;
		if (state_ == "PLAYING") played += std::chrono::duration<double>(Clock::now() - since_).count();
		if (counts()) return played;
		if (sticks()) played = std::min(played, ways_.sticks_after);
		// Not beyond what it has: a player with nothing left to play stands still.
		return byte_rate_ > 0 ? std::min(played, (double)audio_bytes_ / byte_rate_) : 0.0;
	}
	// The mutex is held. It plays nothing of this, and counts.
	bool counts() const { return too_much_ && ways_.what_then == "counts"; }
	// The mutex is held. It stands still, whatever it says.
	bool stuck() const { return sticks() && played_now() >= ways_.sticks_after; }
	bool sticks() const { return ways_.sticks_after > 0 && (int)fetched_.size() >= ways_.sticks_from && (int)fetched_.size() <= ways_.sticks_to; }
	// The mutex is held. The place it gives though it has not begun to play this stream.
	bool still_at_the_old() const { return ways_.left_over >= 0 && ((too_much_ && ways_.what_then == "stands") || Clock::now() < told_at_ + std::chrono::milliseconds(600)); }
	// The mutex is held. It has had enough: of anything after a while, or of what it cannot play; or
	// its network is too slow for it, and it has nothing left.
	bool gives_up() const {
		if (counts()) return played_now() >= ways_.counts_for;
		if (byte_rate_ > 0 && ways_.wants_length && !told_length_ && ways_.what_then.empty()) return true;
		if (byte_rate_ <= 0 || (too_much_ && !ways_.what_then.empty())) return false;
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
		note_played();
		if (state_ == "PLAYING") played_ += std::chrono::duration<double>(Clock::now() - since_).count();
		since_ = Clock::now();
		state_ = state;
	}

	void serve() {
		std::vector<arietta::net::Stream> held;            // whoever is not answered
		while (!stop_) {
			arietta::net::Stream connection = listener_.accept(100);
			if (!connection.valid()) continue;
			arietta::HttpRequest request;
			if (!arietta::read_request(connection, request, 3000)) continue;
			if ((ways_.hangs && *ways_.hangs) || (ways_.no_word_of_takes && request.target == "/control/takes" && (*ways_.no_word_of_takes)-- > 0)) {
				held.push_back(std::move(connection));
				continue;
			}
			std::string body;
			int status = 200;
			if (request.method == "GET" && request.target == "/desc/player.xml") body = describe();
			else if (request.method == "GET" && request.target == "/desc/orders.xml") body = lists_orders();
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

	std::string lists_orders() const {
		std::string all = "<?xml version=\"1.0\"?><scpd xmlns=\"urn:schemas-upnp-org:service-1-0\"><actionList>";
		for (const char* one : {"SetAVTransportURI", "SetNextAVTransportURI", "GetTransportInfo", "GetPositionInfo", "Play", "Pause", "Stop", "Seek"})
			if ((!ways_.next.empty() || std::string(one) != "SetNextAVTransportURI") && (!ways_.jumps.empty() || std::string(one) != "Seek"))
				all += "<action><name>" + std::string(one) + "</name><argumentList><argument><name>InstanceID</name><direction>in</direction></argument></argumentList></action>";
		return all + "</actionList></scpd>";
	}

	std::string describe() const {
		// A device that holds the player, as receivers have it, with a part beside it that serves
		// music and has a "what it takes" of its own, which is not the player's.
		return "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><device><deviceType>urn:schemas-test:device:Box:1</deviceType>"
		       "<friendlyName>" + arietta::xml_escape(ways_.name) + "</friendlyName><manufacturer>Made Up &amp; Sons</manufacturer><modelName>Model T</modelName><UDN>uuid:box</UDN>"
		       "<deviceList><device><deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType><UDN>uuid:server</UDN><serviceList><service>"
		       "<serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType><controlURL>/control/other</controlURL></service></serviceList></device>"
		       "<device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><UDN>uuid:test-player</UDN><serviceList>"
		       "<service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><SCPDURL>/desc/orders.xml</SCPDURL><controlURL>/control/play</controlURL></service>"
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
			return answer_to(action, kind, std::string("<Source></Source><Sink>http-get:*:") + ways_.lists_wav + std::string(":*,http-get:*:audio/L16;rate=44100;channels=2:DLNA.ORG_PN=LPCM,http-get:*:audio/flac:*,http-get:*:video/mp4:*") +
			                                   (ways_.says_dsd ? ",http-get:*:audio/x-dsf:*,http-get:*:audio/x-dff:*" : "") + "</Sink>");
		if (request.target != "/control/play") {
			status = 500;
			return refusal(401, "Invalid Action");
		}
		if (ways_.answers_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ways_.answers_ms));
		std::unique_lock lock(mutex_);
		settle();
		note_played();
		if (action != "GetTransportInfo" && action != "GetPositionInfo") orders_.push_back(action);
		else ++questions_;
		if ((action == "GetTransportInfo" || action == "GetPositionInfo") && ways_.blank_while_busy_ms >= 0 && busy_) return answer_to(action, kind, "");
		if (action == "GetTransportInfo") {
			if (too_much_ && !counts() && !ways_.what_then.empty() && ways_.what_then != "stands" && ways_.what_then != "rests" && (state_ == "PLAYING" || state_ == "TRANSITIONING"))
				return answer_to(action, kind, "<CurrentTransportState>TRANSITIONING</CurrentTransportState><CurrentTransportStatus>" + std::string(ways_.what_then == "error" ? "ERROR_OCCURRED" : "OK") + "</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>");
			const std::string said = stuck() && ways_.stuck_says == "filling" ? "TRANSITIONING" : filling_ && ways_.playing_while_filling ? "PLAYING" : state_;
			return answer_to(action, kind, "<CurrentTransportState>" + said + "</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>");
		}
		if (action == "GetPositionInfo") {
			// For a moment after it was told what to play next, it still answers about what it played before.
			const bool stale = Clock::now() < stale_until_;
			char time[32] = "NOT_IMPLEMENTED";
			const std::string stuck_says = stuck() ? ways_.stuck_says : std::string();
			const bool turn = stuck() && ++stuck_answers_ % 2 == 0;
			if (stuck_says == "another") {
				if (turn) {
					status = 500;
					return refusal(501, "Action Failed");
				}
				return answer_to(action, kind, "<Track>1</Track><TrackDuration>0:00:00</TrackDuration><TrackURI>http://10.0.0.9/other.wav</TrackURI><RelTime>0:00:07</RelTime>");
			}
			if (ways_.says_where && stuck_says != "nothing") {
				const double at = ways_.zero_for_ever ? 0 : stale ? old_place_ : still_at_the_old() ? left_at_ : counted_before_ + played_now() - (stuck_says == "back and forth" && turn ? 1.0 : 0.0);
				if (ways_.whole_seconds) std::snprintf(time, sizeof time, "%d:%02d:%02d", (int)(at / 3600), (int)(at / 60) % 60, (int)at % 60);
				else std::snprintf(time, sizeof time, "%d:%02d:%06.3f", (int)(at / 3600), (int)(at / 60) % 60, at - 60 * (int)(at / 60));
			}
			return answer_to(action, kind, std::string("<Track>1</Track><TrackDuration>0:00:00</TrackDuration><TrackURI>") + arietta::xml_escape(stale ? old_address_ : ways_.next == "names never" && !named_first_.empty() ? named_first_ : ways_.next == "names early" && !named_ahead_.empty() ? named_ahead_ : address_) + "</TrackURI><RelTime>" + time + "</RelTime>");
		}
		if (action == "SetNextAVTransportURI") {
			if (ways_.next.empty() || ways_.next == "refuses") {
				status = 500;
				return refusal(ways_.next.empty() ? 401 : 701, ways_.next.empty() ? "Invalid Action" : "Transition not available");
			}
			// (By what it says of itself: one that says it plays while it still fills up cannot complain.)
			if (state_ != "PLAYING" && !(filling_ && ways_.playing_while_filling)) faults_.push_back("told of the next track while it was " + state_);
			next_address_ = arietta::xml_value(request.body, "NextURI");
			next_described_ = arietta::xml_value(request.body, "NextURIMetaData");
			if (ways_.next == "at once" && !next_address_.empty()) {
				note_played();
				lock.unlock();
				end_fetch();
				lock.lock();
				last_played_ = 0;
				address_ = std::exchange(next_address_, "");
				described_ = next_described_;
				set_state("STOPPED");
				played_ = 0;
				audio_bytes_ = 0;
				byte_rate_ = 0;
				too_much_ = false;
				set_state("PLAYING");
				fetching_ = true;
				fetcher_ = std::thread([this, address = address_] { fetch(address); });
			}
			return answer_to(action, kind, "");
		}
		if (action == "SetAVTransportURI") {
			if (state_ == "PLAYING" && ways_.over == "refuses") {
				status = 500;
				return refusal(705, "Transport is locked");
			}
			if (state_ != "STOPPED" && state_ != "NO_MEDIA_PRESENT" && !(state_ == "PLAYING" && ways_.wants_ranges)) faults_.push_back("told what to play while it was " + state_);
			goes_nowhere_ = state_ == "PLAYING" && ways_.over == "nowhere";
			closed_ = false;
			if (ways_.finds_nothing && *ways_.finds_nothing > 0) {
				--*ways_.finds_nothing;
				status = 500;
				return refusal(716, "Resource not found");
			}
			if (at_first_ > 0) {
				--at_first_;
				status = 500;
				return refusal(716, "Resource not found");
			}
			if (refuses_next_.exchange(false)) {
				status = 500;
				return refusal(705, "Transport is locked");
			}
			if (!ways_.takes || (ways_.only_listed && request.body.find(":" + ways_.lists_wav + ":") == std::string::npos) || (!ways_.only_called.empty() && request.body.find(":" + ways_.only_called + ":") == std::string::npos) || (ways_.only_bare && request.body.find("audio/L16") == std::string::npos) || (ways_.no_dsf && request.body.find("audio/x-dsf") != std::string::npos)) {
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
			told_at_ = Clock::now();
			next_address_.clear();
			named_ahead_.clear();
			named_first_.clear();
			counted_before_ = 0;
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
			play_at_ = Clock::now();
			if (!resume && ((ways_.loads > 0 && (int)fetched_.size() + 1 == ways_.loads) || std::exchange(upset_, false))) {
				set_state("TRANSITIONING");
				filling_ = true;
				sound_from_ = Clock::now() + std::chrono::hours(1);
			} else if (!resume && ways_.starts_after > 0) {
				// It fills up first: no sound, and no counting, for a while.
				set_state("TRANSITIONING");
				filling_ = true;
				sound_from_ = Clock::now() + std::chrono::milliseconds((int)(ways_.starts_after * 1000));
			} else {
				set_state("PLAYING");
			}
			const bool ignored = ways_.ignores_dsf && address_.size() > 4 && address_.compare(address_.size() - 4, 4, ".dsf") == 0;
			if (!resume && ways_.comes && !ignored && !goes_nowhere_ && !fetching_) {
				fetching_ = true;
				lock.unlock();
				if (fetcher_.joinable()) fetcher_.join();
				fetcher_ = std::thread([this, address = address_] { fetch(address); });
			}
			if (lock.owns_lock()) lock.unlock();
			std::this_thread::sleep_for(std::chrono::milliseconds(ways_.play_takes_ms));
			return answer_to(action, kind, "");
		}
		if (action == "Seek") {
			const double target = arietta::upnp_seconds(arietta::xml_value(request.body, "Target"));
			if (described_.find("DLNA.ORG_OP=01") == std::string::npos) faults_.push_back("told to jump in what it was not told it may jump in");
			if (arietta::xml_value(request.body, "Unit") != "REL_TIME" || target < 0 || std::floor(target) != target) faults_.push_back("told to jump to nowhere");
			if (ways_.jumps.empty() || ways_.jumps == "refuses" || target < 0 || byte_rate_ <= 0) {
				status = 500;
				return refusal(710, "Seek mode not supported");
			}
			const uint64_t place = (uint64_t)(target * byte_rate_);
			const double there = target - counted_before_;
			if (ways_.jumps == "within" && there >= 0 && there * byte_rate_ < (double)audio_bytes_) {
				set_state(state_);
				played_ = there;
				jumped_within_ = target;
				return answer_to(action, kind, "");
			}
			const std::string head(fetched_.back().body.begin(), fetched_.back().body.begin() + 44);
			lock.unlock();
			end_fetch();
			lock.lock();
			set_state("STOPPED");
			played_ = last_played_ = 0;
			audio_bytes_ = 0;
			byte_rate_ = 0;
			counted_before_ = target;
			set_state("PLAYING");
			if (ways_.jumps == "nowhere") return answer_to(action, kind, "");
			fetching_ = true;
			fetcher_ = std::thread([this, address = address_, place, head] { fetch(address, 44 + place, head); });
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
			if (was_busy && std::chrono::duration<double>(Clock::now() - play_at_).count() < ways_.begins_for) upset_ = true;
			if (!still_at_the_old()) left_at_ = played_now();
			last_place_ = last_played_ = played_now();
			const size_t had = fetching_ && !fetched_.empty() ? fetched_.back().body.size() : 0;
			const std::string of = address_;
			closed_ = false;
			lock.unlock();
			end_fetch();
			if (ways_.reads_on && was_busy && had > 0) {
				if (reader_.joinable()) reader_.join();
				reader_ = std::thread([this, of, had] { read_on(of, had); });
			}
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
	// told to stop; playing once it has filled up; paused by itself at what it does not play.
	void settle() {
		if (too_much_ && ways_.what_then == "rests" && state_ == "PLAYING" && Clock::now() >= since_ + std::chrono::milliseconds(300)) set_state("PAUSED_PLAYBACK");
		if (filling_ && Clock::now() >= sound_from_) {
			filling_ = false;
			set_state("PLAYING");
		}
		if (state_ == "TRANSITIONING" && !filling_ && Clock::now() >= at_rest_from_) set_state("STOPPED");
	}

	// What it had open when it was told to stop (`reads_on`).
	void read_on(const std::string& address, size_t from) {
		const arietta::Url to = arietta::parse_url(address);
		const auto until = Clock::now() + std::chrono::milliseconds(500);
		while (Clock::now() < until && !stop_) {
			arietta::net::Stream it = arietta::net::connect_to(to.host, to.port, 2000);
			const std::string ask = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nRange: bytes=" + std::to_string(from) + "-\r\nUser-Agent: TestPlayer/1\r\n\r\n";
			it.write_all(ask.data(), ask.size(), 2000);
			std::string head;
			char c;
			while (head.find("\r\n\r\n") == std::string::npos && it.read(&c, 1, 3000) == 1) head.push_back(c);
			if (head.find("HTTP/1.1 206") != 0) {
				for (int i = 0; i < 30 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
				std::lock_guard lock(mutex_);
				++errors_shown_;
				if (address_ == address || stop_) return;
				note_played();
				closed_at_ = played_now();
				closed_ = true;
				return;
			}
			std::vector<char> some(64 << 10);
			while (Clock::now() < until && !stop_) {
				const long n = it.read(some.data(), some.size(), 50);
				if (n == 0) break;                     // cut off: it asks again
				if (n > 0) from += (size_t)n;
			}
		}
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
	// (`from`: from this byte on, behind a jump, with the head it had.)
	void fetch(const std::string& address, uint64_t from = 0, const std::string& head_it_had = {}) {
		const arietta::Url to = arietta::parse_url(address);
		Fetch got;
		got.address = address;
		size_t index = 0;
		{
			std::lock_guard lock(mutex_);
			got.described = described_;
			fetched_.push_back(got);
			index = fetched_.size() - 1;
		}
		for (int round = 0; round < (ways_.looks_first ? 2 : 1) && !quit_fetch_ && !stop_; ++round) {
			arietta::net::Stream connection = ways_.narrow ? narrow_connection(to.port) : arietta::net::connect_to(to.host, to.port, 2000);
			if (!connection.valid()) break;
			arietta::net::Stream beside = ways_.comes_twice ? narrow_connection(to.port) : arietta::net::Stream();
			if (beside.valid()) {
				const std::string same = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nRange: bytes=0-\r\nUser-Agent: TestPlayer/1\r\n\r\n";
				beside.write_all(same.data(), same.size(), 2000);
			}
			struct Keep {
				Renderer& of;
				arietta::net::Stream& it;
				~Keep() { if (of.ways_.keeps_old_open) of.old_ = std::move(it); }
			} keep{*this, connection};
			// What it wants to see before it takes the audio; one that does not get it cannot play this.
			const auto cannot = [&] {
				std::lock_guard lock(mutex_);
				fetching_ = false;
				if (!quit_fetch_) set_state("STOPPED");
			};
			if (ways_.head_first && round == 0) {
				std::string head, body;
				if (!ask_beside(to, "HEAD", "", head, body, 0) || head.find("HTTP/1.1 200") != 0) return cannot();
			}
			size_t begins_at = 0;                  // (behind the head, once it has looked at the end)
			std::string its_head;
			if (from > 0) begins_at = (size_t)from, its_head = head_it_had;
			if (from == 0 && ways_.looks_at_the_end && !only_look(round)) {
				std::string head, end, end_head;
				if (!ask_beside(to, "GET", "bytes=0-43", head, its_head, 44)) return cannot();
				const size_t total = head.find("bytes 0-43/");
				if (head.find("HTTP/1.1 206") == 0 && total != std::string::npos && head[total + 11] != '*') {
					const uint64_t length = std::strtoull(head.c_str() + total + 11, nullptr, 10);
					if (!ask_beside(to, "GET", "bytes=" + std::to_string(length - 128) + "-" + std::to_string(length - 1), end_head, end, 128)) return cannot();
					if (end_head.find("HTTP/1.1 206") != 0 && end_head.find("HTTP/1.1 416") != 0) return cannot();
					if (its_head.size() == 44) begins_at = 44;
				}
			}
			std::string ask = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nUser-Agent: TestPlayer/1\r\n";
			if (ways_.wants_ranges || begins_at > 0) ask += "Range: bytes=" + std::to_string(begins_at) + "-\r\n";
			ask += "\r\n";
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
				fetched_[index].head = head;
				told_length_ = low.find("content-length:") != std::string::npos;
				stated_ = told_length_ ? (from > 0 ? 44 : begins_at) + std::strtoull(low.c_str() + low.find("content-length:") + 15, nullptr, 10) : 0;
				if (type != std::string::npos) {
					fetched_[index].kind = head.substr(type + 13, head.find("\r\n", type) - type - 13);
					while (!fetched_[index].kind.empty() && fetched_[index].kind.front() == ' ') fetched_[index].kind.erase(0, 1);
				}
				fetched_[index].body.clear();          // a second look begins at the beginning
				if (begins_at > 0) fetched_[index].body.assign(its_head.begin(), its_head.end());
				audio_bytes_ = 0;
				ended_under_it_ = false;
				busy_ = false;
			}
			if ((ways_.wants_ranges || begins_at > 0) && head.find("HTTP/1.1 206") != 0) return cannot();
			const auto began = Clock::now();
			size_t part_from = begins_at;
			// Each GET starts at byte zero. A previous response's count would make
			// the unsigned difference below wrap when the next response is shorter.
			auto window_at = Clock::now(), slow_at = window_at;
			size_t window_bytes = 0, slow_bytes = 0;
			const bool only_looking = ways_.looks_first && round == 0;
			std::vector<uint8_t> room(64 << 10);      // as much as one piece of the stream is
			uint8_t* const buffer = room.data();
			for (;;) {
				if (quit_fetch_ || stop_ || closed_) return;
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
						too_much_ = (ways_.only_plain && ((int)rate_said > ways_.most_rate || h[34] > ways_.most_bits)) || cannot_for_its_length();
					} else if (byte_rate_ == 0 && have > 0 && fetched_[index].kind.find("L16") != std::string::npos) {
						byte_rate_ = 44100 * 4;
						if (const size_t at = fetched_[index].kind.find("rate="); at != std::string::npos) byte_rate_ = 4 * std::atoi(fetched_[index].kind.c_str() + at + 5);
						header_ = 0;
						too_much_ = cannot_for_its_length();
					} else if (byte_rate_ == 0 && have >= 200 && (std::memcmp(fetched_[index].body.data(), "DSD ", 4) == 0 || std::memcmp(fetched_[index].body.data(), "FRM8", 4) == 0)) {
						// A DSD file of one of the two kinds: its rate and channels, and where its audio begins.
						const Dsd d = dsd_of(fetched_[index]);
						byte_rate_ = d.rate / 8.0 * d.channels;
						header_ = d.form == "dsf" ? 92 : have - d.audio.size();
						too_much_ = ways_.drops_dsd || (ways_.drops_dsf && d.form == "dsf");
					}
					audio_bytes_ = have > header_ ? have - header_ : 0;
					settle();
					note_played();
					played = played_now();
					rate = byte_rate_;
					enough = gives_up();
				}
				// It has paused by itself: it reads on for a moment, and lets go.
				if (rests() && (Clock::now() > began + std::chrono::milliseconds(1200) || have > 1960000)) return;
				// It fetches in parts: enough for now; and again, from where it was, before it runs out.
				bool whole = false;                    // (it knows how long the file is)
				if (ways_.in_parts > 0) {
					std::lock_guard lock(mutex_);
					whole = told_length_ && have >= stated_;
				}
				if (ways_.in_parts > 0 && !whole && rate > 0 && !only_looking && connection.valid() && (double)(have - part_from) >= rate * ways_.in_parts) connection.close();
				if (ways_.in_parts > 0 && !whole && !connection.valid()) {
					if ((double)(have > header_ ? have - header_ : 0) / rate - played > 0.8 && !enough) {
						std::this_thread::sleep_for(std::chrono::milliseconds(5));
						continue;
					}
					connection = arietta::net::connect_to(to.host, to.port, 2000);
					if (!connection.valid()) return cannot();
					const std::string next = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nRange: bytes=" + std::to_string(have) + "-\r\nUser-Agent: TestPlayer/1\r\n\r\n";
					connection.write_all(next.data(), next.size(), 2000);
					std::string answered;
					while (answered.find("\r\n\r\n") == std::string::npos && connection.read(&c, 1, 3000) == 1) answered.push_back(c);
					if (answered.find("HTTP/1.1 206") != 0 || answered.find("Content-Range: bytes " + std::to_string(have) + "-") == std::string::npos) return cannot();
					part_from = have;
				}
				if (only_looking && have >= 300) break;
				if (ways_.lets_go) {
					bool shows_error = false;
					{
						std::lock_guard lock(mutex_);
						shows_error = counts();
					}
					if (shows_error && !enough && (!connection.valid() || (double)(have > header_ ? have - header_ : 0) >= rate * ways_.holds)) {
						if (connection.valid()) connection.close();
						std::this_thread::sleep_for(std::chrono::milliseconds(5));
						continue;
					}
				}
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
				bool sticks_now = false;
				{
					std::lock_guard lock(mutex_);
					sticks_now = sticks();
				}
				if (sticks_now && played >= ways_.sticks_after) {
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
						// (Some take it for a fault, and throw away what they hold.)
						if (stated_ > fetched_[index].body.size() && !quit_fetch_ && address_ == address) faults_.push_back("its stream ended before the length it had said");
						busy_ = false;                  // no more fetching while the last samples play
						ended_under_it_ = !told_length_ || stated_ > fetched_[index].body.size();       // (a file it has all of is none)
						ended_at_ = Clock::now();
					}
					Fetch ahead;                       // the next track, as far as it has it before this one is over
					arietta::net::Stream its_connection;
					bool goes_over = false;
					for (;;) {
						if (quit_fetch_ || stop_) return;
						const bool in_time = ways_.next == "gapless" || ways_.next == "again" || ways_.next.find(' ') != std::string::npos;       // (and those that name or count it otherwise)
						if (std::string next = next_told(); !next.empty() && in_time) {
							if (ahead.address != next) {
								ahead = Fetch{};
								ahead.address = next;
								its_connection = begin_next(next, ahead);
							}
							for (long n = 1; its_connection.valid() && n > 0 && ahead.body.size() < (size_t)(byte_rate_now() * ways_.holds) + 44;) {
								n = its_connection.read(buffer, room.size(), 1);
								if (n > 0) ahead.body.insert(ahead.body.end(), buffer, buffer + n);
							}
						}
						{
							std::unique_lock lock(mutex_);
							settle();
							const double all = byte_rate_ > 0 ? (double)audio_bytes_ / byte_rate_ : 0;
							const bool over = !gives_up() && byte_rate_ > 0 && state_ == "PLAYING" && played_now() >= all - 0.01;
							if (over && !next_address_.empty() && ways_.next == "twice" && !played_twice_) {
								// This one again first: it asks for it once more, and stops when it does not get it.
								played_twice_ = true;
								lock.unlock();
								Fetch once_more;
								const arietta::net::Stream again = begin_next(address_now(), once_more);
								lock.lock();
								if (again.valid()) faults_.push_back("it was given a track again that was over");
							}
							if (over && !next_address_.empty() && ways_.next == "late") {
								lock.unlock();
								std::this_thread::sleep_for(std::chrono::milliseconds(700));
								ahead.address = next_told();
								its_connection = begin_next(ahead.address, ahead);
								lock.lock();
							}
							if (over && !ahead.address.empty() && its_connection.valid()) {
								note_played();
								fetched_.back().played = all;
								if (named_first_.empty()) named_first_ = address_;
								if (ways_.next == "counts on") counted_before_ += all;
								address_ = ahead.address;
								if (ways_.next != "again") next_address_.clear();
								named_ahead_.clear();
								ahead.described = next_described_;
								fetched_.push_back(ahead);
								index = fetched_.size() - 1;
								played_ = 0;
								since_ = Clock::now();
								byte_rate_ = 0;
								header_ = audio_bytes_ = 0;
								const size_t length = ahead.head.find("Content-Length: ");
								told_length_ = length != std::string::npos;
								stated_ = told_length_ ? std::strtoull(ahead.head.c_str() + length + 16, nullptr, 10) : 0;
								ended_under_it_ = false;
								goes_over = true;
							}
						}
						if (goes_over) break;
						{
							std::lock_guard lock(mutex_);
							const bool gave_up = gives_up() || byte_rate_ == 0;
							if (gave_up || played_now() >= (double)audio_bytes_ / byte_rate_ - 0.01) {
								if (!gave_up && address_ == address_of(index)) fetched_[index].played = (double)audio_bytes_ / byte_rate_;
								set_state("STOPPED");
								fetching_ = false;
								return;
							}
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(5));
					}
					connection = std::move(its_connection);
					window_bytes = slow_bytes = 0;
					window_at = Clock::now();
					part_from = 0;
					continue;
				}
				if (n < 0) continue;                   // nothing just now
				std::lock_guard lock(mutex_);
				fetched_[index].body.insert(fetched_[index].body.end(), buffer, buffer + n);
				++reads_;
			}
		}
	}

	std::string next_told() const {
		std::lock_guard lock(mutex_);
		return next_address_ == address_ && ways_.next != "again" ? std::string() : next_address_;
	}
	std::string address_of(size_t index) const { return index < fetched_.size() ? fetched_[index].address : std::string(); }
	std::string address_now() const {
		std::lock_guard lock(mutex_);
		return address_;
	}
	double byte_rate_now() const {
		std::lock_guard lock(mutex_);
		return byte_rate_ > 0 ? byte_rate_ : 176400;
	}
	// It asks for the track that comes next, on a connection of its own: with its head read, or none if it was refused.
	arietta::net::Stream begin_next(const std::string& address, Fetch& got) {
		const arietta::Url to = arietta::parse_url(address);
		arietta::net::Stream one = ways_.narrow ? narrow_connection(to.port) : arietta::net::connect_to(to.host, to.port, 2000);
		const std::string ask = "GET " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nUser-Agent: TestPlayer/1\r\n\r\n";
		if (!one.valid() || !one.write_all(ask.data(), ask.size(), 2000)) return {};
		char c;
		while (got.head.find("\r\n\r\n") == std::string::npos && one.read(&c, 1, 3000) == 1) got.head.push_back(c);
		got.request = "GET " + to.path;
		if (const size_t type = got.head.find("Content-Type: "); type != std::string::npos) got.kind = got.head.substr(type + 14, got.head.find("\r\n", type) - type - 14);
		if (got.head.find("HTTP/1.1 200") != 0) return {};
		std::lock_guard lock(mutex_);
		named_ahead_ = address;
		return one;
	}

	// The mutex is held. It does not play what says how long it is, or what does not.
	bool cannot_for_its_length() const { return (ways_.wants_length && !told_length_) || (ways_.only_endless && told_length_); }
	bool rests() const {
		std::lock_guard lock(mutex_);
		return too_much_ && ways_.what_then == "rests";
	}
	bool only_look(int round) const { return ways_.looks_first && round == 0; }
	// A question on a connection of its own, beside the one the audio comes on: `most` bytes of what is answered.
	static bool ask_beside(const arietta::Url& to, const std::string& method, const std::string& range, std::string& head, std::string& body, size_t most) {
		arietta::net::Stream one = arietta::net::connect_to(to.host, to.port, 2000);
		const std::string ask = method + " " + to.path + " HTTP/1.1\r\nHost: " + to.host + "\r\nUser-Agent: TestPlayer/1\r\n" + (range.empty() ? "" : "Range: " + range + "\r\n") + "\r\n";
		if (!one.valid() || !one.write_all(ask.data(), ask.size(), 2000)) return false;
		char c;
		while (head.find("\r\n\r\n") == std::string::npos && one.read(&c, 1, 3000) == 1) head.push_back(c);
		while (body.size() < most && one.read(&c, 1, 3000) == 1) body.push_back(c);
		return head.find("\r\n\r\n") != std::string::npos;
	}

	const Ways ways_;
	arietta::net::Listener listener_;
	std::thread server_, fetcher_, reader_;
	std::atomic<bool> closed_{false};  // its player has closed after an error (`reads_on`) ...
	double closed_at_ = 0;             // ... at this place
	std::atomic<int> errors_shown_{0};
	bool goes_nowhere_ = false, upset_ = false;
	Clock::time_point play_at_{};
	std::atomic<bool> stop_{false}, quit_fetch_{false}, refuses_next_{false};
	mutable std::mutex mutex_;
	std::vector<std::string> orders_;
	std::vector<Fetch> fetched_;
	std::string state_ = "NO_MEDIA_PRESENT", address_, described_;
	std::string next_address_, next_described_;            // what it was told comes next
	std::string named_first_, named_ahead_;                // what it names in place of what it plays (`next`)
	double counted_before_ = 0;        // ... and what it had counted before this one
	double jumped_within_ = -1;        // where it jumped to within what it had
	bool played_twice_ = false;
	bool fetching_ = false;
	double played_ = 0;                // seconds it has played of what it is playing
	Clock::time_point since_ = Clock::now();
	size_t audio_bytes_ = 0, header_ = 0;
	bool too_much_ = false, told_length_ = false;
	uint64_t stated_ = 0;              // how many bytes there are to come, as it was told
	double byte_rate_ = 0;
	bool ended_under_it_ = false;      // the stream it was fetching was ended by the other side
	Clock::time_point at_rest_from_ = Clock::now(), ended_at_ = Clock::now();
	std::vector<std::string> faults_;
	int questions_ = 0;
	int at_first_ = ways_.finds_nothing_at_first;
	int stuck_answers_ = 0;
	int reads_ = 0;
	bool busy_ = false;               // fetching faster than twice as fast as it plays
	bool filling_ = false;             // told to play, and no sound yet
	Clock::time_point sound_from_ = Clock::now(), stale_until_ = Clock::now();
	std::string old_address_;
	double last_played_ = 0;           // how far it had played what it is at when it was paused or stopped
	arietta::net::Stream old_;         // the connection it had (keeps_old_open)
	double old_place_ = 0, last_place_ = 0;
	double left_at_ = ways_.left_over; // what it goes on giving as its place until the next stream's first sound (left_over)
	Clock::time_point told_at_ = Clock::now();
};

}  // namespace fake
