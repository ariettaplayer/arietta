// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Playing to an endpoint of Arietta's own (endpoint_protocol.h) as to any output: the player
// writes, pauses, jumps and asks where the music is, and this sends it on and hears back what
// the endpoint's device has played, its signal path and its abilities.
//
// - What is written waits here (`queue_seconds` at most: write() waits while that is full) and
//   is sent by a thread of its own, never more than `in_flight_seconds` ahead of what the
//   endpoint has read: so the pace is the endpoint device's, and a jump throws away little.
// - Where the music is, is what the endpoint says it has played.
// - The path is the endpoint's own, with the way there named: "bit-perfect" only where its
//   output says so, every byte having been checked on arrival.
// - A connection that breaks (the endpoint switched off, the network gone) fails the output in a
//   way that may be tried again: the player opens it anew, which connects anew. An endpoint that
//   another Arietta took over says so, and is not tried again by itself.
// - The key of each endpoint, and this Arietta's own id, are kept in `keys_file`; an endpoint
//   that has none for this Arietta is paired with the figures given (`figures`).
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "engine/endpoint_protocol.h"
#include "engine/stall_watch.h"

namespace arietta {

class EndpointOutput final : public Output {
public:
	struct Options {
		std::string host;
		uint16_t port = endpoint::kPort;
		std::string keys_file;
		std::string name = "Arietta";          // what this Arietta is called at the endpoint
		std::string figures;                   // the endpoint's figures, to pair where it has no key for this one
		double queue_seconds = 0.5;
		double in_flight_seconds = 1.0;
		int answer_ms = 5000;
		// The endpoint is there and says that nothing of the audio comes through to it, for so long
		// while nothing is paused: the stream is lost. (Longer than its own output waits for its device.)
		int stalled_ms = 12000;
	};
	explicit EndpointOutput(Options options);
	~EndpointOutput() override;

	// Connects (pairing where figures were given and it is needed) without opening a stream:
	// for listing what an endpoint is and can do. False and the reason where that fails.
	bool reach(std::string* error);
	// The endpoint's name, once reached.
	std::string endpoint_name() const;

	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override { return open_.load(); }
	const AudioFormat& format() const override { return format_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void asked(bool waiting) override;
	void finish() override;
	bool finished() const override;
	void discard() override;
	void set_paused(bool paused) override;
	double bytes_per_second() const override;
	uint64_t written_bytes() const override;
	uint64_t played_bytes() const override;
	double starved_seconds() const override;
	DeviceCaps capabilities() const override;
	bool failed() const override;
	std::string last_error() const override;
	bool can_retry() const override;
	std::string moved() const override;
	bool set_gain(double linear) override;
	void begin_softly() override;
	OutputPath path() const override;

private:
	struct Item {
		explicit Item(endpoint::Kind k) : kind(k) {}
		endpoint::Kind kind;
		uint32_t generation = 0, n = 0;
		std::vector<uint8_t> bytes;
		size_t at = 0;
		AudioFormat format;
	};
	bool connect(std::string* error);
	// `anew`: paired by the figures though a key is there. `forgotten`: the endpoint has not got it.
	bool connect_once(std::string* error, bool anew, bool& forgotten);
	bool send_patiently(const wire::Writer& samples);
	void drop_connection();
	void lose(const std::string& words, bool retry);
	void read_loop();
	void send_loop();
	// On the control connection: whole, or the session is over (what of it arrived cannot be known).
	bool tell(endpoint::Kind kind, const wire::Writer& w);
	// The session is over, here and at the endpoint, which lets go of its device: both connections end now,
	// and the next stream begins with others. From any thread, with neither mutex_ nor sending_ held.
	void let_go();
	// With mutex_ held: whether what is to come through to the endpoint and be played there has come no
	// further for so long. The whole session's: a jump, a close or another stream changes nothing of it.
	bool stalled_for(int ms, int64_t now);
	bool finished_held() const;                // finished(), with mutex_ held
	std::string named() const;
	std::string named_held() const;            // the same, with mutex_ held

	Options options_;
	mutable std::mutex connecting_;            // connect() and drop_connection()
	mutable std::mutex sending_;               // sends on the control connection
	mutable std::mutex mutex_;                 // everything below that is not atomic
	mutable std::condition_variable changed_;
	net::Stream control_, audio_;
	std::atomic<bool> asked_{false};           // something the listener asked waits for the thread that writes
	std::thread reading_, sending_thread_;
	std::atomic<bool> connected_{false}, quit_{false}, open_{false};
	endpoint::Id own_{}, endpoint_id_{}, session_{};
	endpoint::Key key_{};
	std::string endpoint_name_;
	DeviceCaps caps_;
	int64_t caps_at_ms_ = 0;
	uint32_t caps_asked_ = 0, caps_answered_ = 0;      // the numbers of those questions
	double gain_ = 1.0;                        // the volume, which every stream is opened with, and its number
	uint32_t gain_n_ = 1;
	AudioFormat format_;
	uint32_t stream_ = 0, generation_ = 0, finish_n_ = 0;
	uint64_t written_ = 0, base_ = 0, sent_ = 0;
	size_t queued_bytes_ = 0;
	bool written_since_finish_ = false;
	bool paused_ = false, opening_ = false;
	uint32_t went_out_ = 0, taken_ = 0;        // messages of the audio connection in this session: sent, and taken there
	uint64_t came_on_ = 0;                     // messages taken and bytes played there, all of this session's
	StallWatch coming_;
	std::deque<Item> items_;
	endpoint::Status status_;
	bool opened_said_ = false, opened_ok_ = false, opened_retry_ = false;
	std::string opened_words_, opened_moved_;
	OutputPath path_;
	bool failed_ = false, retry_ = false;
	std::string error_;
};

// An endpoint by where it is: "192.168.1.30", or with ":PORT" where that is not kPort.
struct EndpointPlace {
	std::string host;
	uint16_t port = endpoint::kPort;
	std::string name;        // what it calls itself (endpoint_at)
	bool paired = false;     // this Arietta has its key (endpoint_at)
	bool other_release = false;      // one is there, of a release that does not play with this one (endpoint_at, which then says false)
	std::string where() const;
};
bool parse_endpoint_where(const std::string& where, EndpointPlace& place);
// What answers there, asked without a key: its name, and whether the keys file has its key.
// False and the reason where nothing answers, or what answers is no endpoint of Arietta's.
bool endpoint_at(const std::string& where, const std::string& keys_file, EndpointPlace& place, std::string* why, int answer_ms = 3000);

}  // namespace arietta
