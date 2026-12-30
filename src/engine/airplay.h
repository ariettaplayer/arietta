// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// AirPlay: receivers, loudspeakers and televisions that take sound the way Apple's programs
// send it. What is spoken here is the first AirPlay's audio ("RAOP", which every AirPlay
// receiver of today still takes where it says so: an `et` of 0 among what it lists, "no
// encryption"); AirPlay 2's own way needs a pairing with keys that only Apple's programs
// have, and is not done.
//
// How it goes (as the open-source senders and receivers document it): a connection to the
// receiver's port, on which RTSP's orders go (OPTIONS, ANNOUNCE with a description of the
// stream, SETUP, RECORD, FLUSH, TEARDOWN); the audio as RTP packets over UDP to the port it
// names, 352 frames each, as Apple Lossless (here in its uncompressed form: every sample as it
// is, which every decoder of it reads), 44.1 kHz, 16 bits, two channels, nothing else. Beside
// it, two small streams of packets: the receiver asks the time of this computer's clock
// (timing) and asks again for packets that did not arrive (control), and Arietta says once a
// second which frame the receiver is to be playing now (sync).
//
// **The receiver plays what it is sent two seconds after it was sent** (`latency`): that is
// how it rides out a network's hiccups. So Arietta's own volume is heard two seconds after it
// was turned. A pause and a jump are at once: the receiver is told to throw away what it has
// not played (FLUSH). What it threw away at a pause is kept here and sent again when the pause
// ends, so nothing is lost; nothing fades it out there, which the receiver may or may not do
// by itself.
//
// **Arietta never sets the receiver's volume** (no SET_PARAMETER of the volume): full volume
// here must not mean full volume on a receiver. Its own volume is in the samples.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/dither.h"
#include "engine/net.h"
#include "engine/output.h"
#include "engine/volume.h"

namespace arietta {

struct MdnsService;

struct AirPlayDevice {
	std::string address;
	uint16_t port = 7000;
	std::string name, model, id;
	std::vector<std::string> txt;          // what it says of itself ("et=0,4", "cn=0,1", ...)
	// "192.168.1.30:7000", the id an output is kept under.
	std::string where() const;
	// Whether it says it takes a stream with no encryption (et=0) in Apple Lossless (cn has 1)
	// over UDP: what Arietta sends. (It says nothing: taken to.)
	bool takes_plain() const;
	// Whether it says it wants to be introduced first (et has 4, "MFi-SAP"): a POST to
	// /auth-setup before the stream is described, or it refuses the description with 403. An
	// AV receiver of 2026 does so (AirTunes 366.0). Unknown (nothing said) is false; the
	// output asks again with it after such a 403 all the same.
	bool asks_auth_setup() const;
};
// "192.168.1.30:7000", "192.168.1.30" (port 7000) in their parts; false for anything else.
bool parse_airplay_where(const std::string& where, AirPlayDevice& out);
// Those that answer on the local network within `wait_ms` (multicast DNS, "_raop._tcp").
std::vector<AirPlayDevice> airplay_find(int wait_ms);
// What a multicast DNS answer of the kind "_raop._tcp" says of a device.
AirPlayDevice airplay_device_of(const MdnsService& service);
// The device at an address the listener typed: asked by multicast DNS directly, else by an
// RTSP question at its port (7000 if none is given, then 5000).
bool airplay_at(const std::string& where, AirPlayDevice& device, std::string* error = nullptr);

// One frame of Apple Lossless in its uncompressed form: two channels of 16 bits, `frames`
// of them (352 in a packet; fewer only in the last). `samples`: left and right in turn.
std::vector<uint8_t> alac_frame(const int16_t* samples, size_t frames);
// The other way (for tests and fuzzing): the samples of such a frame; false for anything else.
bool alac_unframe(const uint8_t* data, size_t bytes, std::vector<int16_t>& samples);

// An answer to an RTSP order.
struct RtspAnswer {
	int status = 0;                        // 0: none came
	std::string reason;
	std::vector<std::pair<std::string, std::string>> headers;      // names in small letters
	std::string body;
	std::string header(const std::string& name) const;
};
// The head of an RTSP answer ("RTSP/1.0 200 OK" and its lines), as it came; false for anything else.
bool parse_rtsp_head(const std::string& head, RtspAnswer& out);
// "RTP/AVP/UDP;unicast;mode=record;server_port=6000;control_port=6001" -> the value of one part.
std::string transport_value(const std::string& transport, const std::string& name);

class AirPlayOutput final : public Output {
public:
	static constexpr uint32_t kRate = 44100;
	static constexpr size_t kFramesPerPacket = 352;
	static constexpr uint32_t kLeastLatency = 11025;       // a quarter second
	static constexpr uint32_t kMostLatency = 4 * 44100;
	struct Options {
		AirPlayDevice device;
		// Frames between sending and hearing, so also how long a jump or a resume takes to be heard:
		// half a second (Apple's programs had two, PipeWire's sender has 1.5; a quarter second at
		// the least, which an AV receiver on a wired network played without a fault); more where
		// the receiver says it needs more (Audio-Latency). Shorter needs a network that delays and
		// loses less.
		uint32_t latency = 22050;
		int timeout_ms = 4000;             // for an answer to an order
		int setup_ms = 10000;              // for an answer to SETUP and RECORD (a receiver may ask the time first)
		int keep_alive_ms = 15000;         // an order this often, so that a receiver that has gone is noticed
		// Where the receiver asks this computer the time: the port of Arietta's one firewall rule
		// (the door's, UDP here), since a receiver may ask before anything has gone out to it
		// (an AV receiver did not answer SETUP until it had been told the time). Where it is
		// taken, any port.
		int port_wait_ms = 4000;                   // how long that port is waited for where something else has it
		uint16_t timing_port = 19870;
		// Tests only: each run begins as if it had been sent for so many frames already (2^32 of
		// them is 27 hours at 44.1 kHz).
		uint64_t run_aged = 0;
		// Tests only: called when what is heard is about to be told to the receiver, with nothing held.
		std::function<void()> before_showing;
	};
	explicit AirPlayOutput(Options options);
	~AirPlayOutput() override;

	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override;
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void finish() override;
	bool finished() const override;
	void discard() override;
	void set_paused(bool paused) override;
	double bytes_per_second() const override { return (double)kRate * fmt_.frame_bytes(); }
	uint64_t written_bytes() const override;
	uint64_t played_bytes() const override;
	double starved_seconds() const override;
	DeviceCaps capabilities() const override;
	bool failed() const override;
	std::string last_error() const override;
	bool can_retry() const override;
	// A receiver that answers when it is opened and then no more shows it at the next order that
	// keeps the session, a quarter of a minute and the wait for its answer later.
	double steady_after() const override { return options_.keep_alive_ms * 2 / 1000.0; }
	bool set_gain(double linear) override;
	OutputPath path() const override;
	// Passed on to the receiver's display where it shows such things (`md` in what it says of
	// itself has 0 for the names, 2 for the place; where it says nothing, both are sent), by the
	// sending thread once what it names is heard there.
	void now_heard(const Heard& heard) override;

private:
	using Clock = std::chrono::steady_clock;
	// What a stretch of the packets sent carried: from which RTP time of the run (counted from its
	// beginning), music from which frame of what was written, or silence (nothing had come in time,
	// or the music had ended) after that frame.
	struct Run {
		uint64_t rel = 0;
		uint64_t music = 0;
		uint64_t frames = 0;
		bool audio = true;
	};
	RtspAnswer order(const std::string& method, const std::string& uri, std::vector<std::pair<std::string, std::string>> headers, const std::string& body = {},
	                 const std::string& type = {}, int wait_ms = 0, uint64_t connection = 0);
	// The connection is replaced (by none: `{}`) once no order is on its way through it.
	void change_connection(net::Stream to);
	// The receiver's questions about the time are answered by a thread of their own, from the
	// moment the port is open (before SETUP: a receiver may ask while it holds its answer back)
	// to the end of the session, at once and back to the port each came from.
	uint32_t wanted_latency() const;               // the option, within what may be asked
	void start_clock();
	void stop_clock();
	void clock_answers();
	// `introduce`: POST /auth-setup first. `forbidden` is set where the description of the
	// stream was refused with 403 (and nothing was introduced): worth asking again with it.
	bool connect_session(std::string* error, bool introduce, bool* forbidden = nullptr);
	void end_session();
	void run();                                    // the sending thread
	void ask();                                    // the one whose orders wait for answers meanwhile
	void send_packet(const int16_t* samples, size_t music);
	void send_sync(bool first);
	void answer_packets();
	double played_in_run() const;                  // frames of the present run the receiver has played (may be < 0)
	// Of the music written, how much the receiver has played (`behind`: as it was so many frames ago).
	uint64_t heard_frames(double behind = 0) const;
	void fail(const std::string& why);
	void ended_there();                        // the receiver has closed the connection
	bool keep_alive(std::unique_lock<std::mutex>& lock);
	void show(std::unique_lock<std::mutex>& lock);

	Options options_;
	AudioFormat fmt_;
	// The connection for orders, and what the session is.
	// These change only with `rtsp_mutex_` held, and only on the thread that opens and closes (which may
	// read them without it): an order on its way is never left with another connection under it.
	net::Stream rtsp_;
	std::mutex rtsp_mutex_;
	uint64_t connection_ = 0;                      // which one: another number after each change
	int cseq_ = 0;
	std::string session_, url_, client_;
	uint16_t server_port_ = 0, control_port_ = 0, timing_port_ = 0;
	uint32_t latency_ = 22050;                     // the session's: the option, or what the receiver needs
	net::Packets control_, timing_;
	std::string own_address_, peer_;

	mutable std::mutex mutex_;
	std::condition_variable changed_;
	bool open_ = false, paused_ = false, finishing_ = false, failed_ = false, retry_ = false;
	std::string error_;
	// The music written, as 16-bit samples, from `kept_from_` (frames) on: what the receiver may
	// not have played yet is kept, to be sent again after a FLUSH.
	std::deque<int16_t> kept_;
	uint64_t kept_from_ = 0, written_frames_ = 0, sent_frames_ = 0;
	uint64_t heard_frozen_ = 0;                    // what was heard when the pause began
	std::unique_ptr<Dither> dither_;
	std::vector<double> doubles_;
	std::vector<int32_t> ints_;
	VolumeKernel volume_;
	// The RTP side: the next packet's number and time, when the present run began and with which
	// time, and the music each sent packet carried.
	uint16_t seq_ = 0;
	uint32_t rtp_ = 0;
	bool run_live_ = false, first_packet_ = true;
	Clock::time_point run_began_{};
	bool to_show_ = false;                  // `shown_` is to be told to the receiver
	Heard shown_;
	Clock::time_point shown_when_{};
	uint32_t run_rtp_ = 0;
	uint64_t run_sent_ = 0;             // frames sent in the present run: counted in 64 bits, as a run may last days
	std::deque<Run> runs_;
	double starved_ = 0;
	std::deque<std::pair<uint16_t, std::vector<uint8_t>>> sent_packets_;      // for packets asked for again
	Clock::time_point synced_{}, kept_alive_{}, looked_{};
	std::atomic<bool> leaving_{false};  // the session ends: the answer to such an order is waited for no longer
	std::atomic<bool> stop_{false};
	std::thread sender_;
	std::thread asker_;                 // the orders that wait for an answer while the music goes on
	uint64_t sessions_ = 0;             // the connection of what is open: an order for it goes through no other, an answer that comes late is about its own
	std::thread clock_;
	std::atomic<bool> clock_stop_{false};
	std::atomic<int> clock_asked_{0};
};

}  // namespace arietta
