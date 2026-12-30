// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How Arietta talks to an endpoint of its own: `arietta-endpoint`, a small program on a computer
// beside a DAC that plays what Arietta sends through its own output there, with the DAC's clock
// setting the pace, and says what happens to every sample on its side (endpoint_server.h; the
// sending side is endpoint_output.h).
//
// **Two connections a session, to one port** (`kPort`, TCP):
// - the *control* connection: orders that must not wait behind audio (a jump, a pause, the
//   volume), and everything the endpoint says (that a stream opened, where it is, its signal path,
//   its abilities, that something failed);
// - the *audio* connection: the stream in order (open, samples, "that is all for now", close). The
//   endpoint reads it only as fast as its device plays, and says how much of it it has read
//   (`Status::received`); the sender never has more than about a second in flight, so a jump
//   throws away little that is on its way.
// A jump begins a new *generation*: samples of an older one that still arrive are read and
// dropped, so what is heard after the jump is the new place's audio and nothing of the old.
//
// **Every piece of samples carries its CRC-32**, checked before it is played: together with the
// endpoint's own signal path (that of an ordinary output there, examined as it always is) that
// is what makes "bit-perfect" provable at the far end of a network.
//
// **Nobody plays to an endpoint without its key.** An endpoint shows six figures; who types them
// is given a key of 32 random bytes, kept on both sides. From then on each connection proves the
// key without sending it (HMAC-SHA-256 over a value the other side made up for that connection),
// and the endpoint proves it too, so neither side can be stood in for. Five wrong figures shut
// pairing for a minute, ten until the endpoint makes new ones. Messages are framed as a length
// (four bytes, little-endian), a kind (one byte) and the body; nothing longer than `kLargest`.
//
// **What must be there for a stream to be right comes with the stream**: a stream is opened with the
// volume it is to begin at, in one message, whatever of the control connection is late or lost. Either side
// that cannot say what of a message has arrived ends the session (both connections), and begins another.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/device_caps.h"
#include "engine/net.h"
#include "engine/output.h"
#include "engine/sha256.h"
#include "engine/wire.h"

namespace arietta::endpoint {

constexpr uint16_t kPort = 19871;
// 2 since 1.0.0: a stream is opened with its volume. In version 1 (0.4.0 to 0.6.5) the volume came by the
// control connection alone, and nothing said whether one was on its way: a stream could begin at full
// volume for a listener who had silenced it. So the two versions do not speak to each other, and say so.
constexpr uint16_t kVersion = 2;
constexpr uint32_t kLargest = (1u << 20) + 64;    // a message, kind and body
constexpr size_t kPiece = 32 << 10;              // samples in one message at most

using Id = std::array<uint8_t, 16>;
using Key = std::array<uint8_t, 32>;
using Nonce = std::array<uint8_t, 32>;

Id random_id();
Key random_key();
Nonce random_nonce();
std::string id_text(const Id& id);
bool id_from_text(const std::string& text, Id& id);
bool key_from_text(const std::string& text, Key& key);

// HMAC-SHA-256 with the key over what a proof is for ("control", "audio", "endpoint") and the
// other side's value made up for this connection, and the session where there is one.
Digest proof(const Key& key, const std::string& what, const Nonce& nonce, const Id* session = nullptr);

enum class Kind : uint8_t {
	// The endpoint's first word on every connection: version, its id, its name, a value of its own.
	Challenge = 1,
	// The sender's answer, which says what the connection is:
	Pair = 2,        // version, its id, its name, the figures typed, a value of its own
	Control = 3,     // version, its id, a value of its own, proof("control", the endpoint's value)
	Audio = 4,       // version, the session, a value of its own, proof("audio", the endpoint's value, the session)
	// The endpoint, to those:
	Welcome = 5,     // proof("endpoint", the sender's value), the session, its abilities
	Key = 6,         // the key, after the right figures (Welcome follows)
	Refused = 7,     // words; the connection then ends
	// Control, sender to endpoint:
	Discard = 10,    // the new generation
	Pause = 11,      // 1 or 0
	Gain = 12,       // the volume as a factor, and its number: of two, the one of the higher number holds
	AskCaps = 13,    // the number of this question
	Bye = 14,
	Ping = 15,       // "still here", every two seconds
	// Control, endpoint to sender:
	Opened = 20,     // stream, 1 or 0, words, can be tried again, moved
	Status = 21,     // see Status
	Path = 22,       // stream, OutputPath
	Caps = 23,       // the number of the question, DeviceCaps
	// Audio, sender to endpoint, in order:
	Open = 30,       // stream, AudioFormat, the volume and its number (as Gain's): nothing is heard at another
	Samples = 31,    // generation, CRC-32, the bytes
	Finish = 32,     // generation, which "finish" it is
	Softly = 33,     // generation
	Close = 34,      // stream
};

struct Message {
	Kind kind{};
	std::vector<uint8_t> body;
};

// What the endpoint says of its stream, several times a second.
struct Status {
	uint32_t stream = 0, generation = 0;
	uint64_t received = 0;     // bytes of samples of this generation read from the audio connection
	uint64_t played = 0;       // ... and played (thrown away by a jump counts as played)
	uint32_t finish = 0;       // the last "finish" taken
	bool finished = false;     // ... and everything before it has been played, nothing written since
	double starved = 0;
	uint32_t taken = 0;        // messages of the audio connection taken from it in this session
	bool failed = false, can_retry = false;
	std::string error, moved;
};

void put(wire::Writer& w, const AudioFormat& f);
bool take(wire::Reader& r, AudioFormat& f);          // false: no format Arietta plays
void put(wire::Writer& w, const DeviceCaps& c);
bool take(wire::Reader& r, DeviceCaps& c);
void put(wire::Writer& w, const OutputPath& p);
bool take(wire::Reader& r, OutputPath& p);
void put(wire::Writer& w, const Status& s);
bool take(wire::Reader& r, Status& s);

// What an endpoint that has not this Arietta's key says to it (part of the protocol: it is known by it).
inline constexpr const char* kUnknownSender = "This endpoint does not know this Arietta: pair it with the figures the endpoint shows.";

// One message as it goes over the connection; empty where it is longer than one may be.
std::vector<uint8_t> message_of(Kind kind, const std::vector<uint8_t>& body);

// Sends one message (all of it, or false). Callers that share a connection between threads
// hold a lock around it.
bool send(net::Stream& s, Kind kind, const std::vector<uint8_t>& body, int timeout_ms);
inline bool send(net::Stream& s, Kind kind, const wire::Writer& w, int timeout_ms) { return send(s, kind, w.data(), timeout_ms); }

// Whole messages from a connection, as they come.
class Inbox {
public:
	enum class Got { Message, Nothing, Gone };
	explicit Inbox(net::Stream& s) : s_(s) {}
	// The next message, or Nothing if none was whole within the time, or Gone (the other side left,
	// or sent what is no message: `broken()` then says which).
	Got next(Message& m, int timeout_ms);
	bool broken() const { return broken_; }

private:
	net::Stream& s_;
	std::vector<uint8_t> have_;
	bool broken_ = false;
};

// The keys files of both sides: lines of text, written for their owner alone, whole or not at all.
// `text` is empty where there is no such file; false: there is one, and it cannot be read (what it
// holds must not be written over then).
bool read_keys_file(const std::string& file, std::string& text);
bool write_keys_file(const std::string& file, const std::string& text);

// Takes apart what can arrive (for the fuzzer): every kind of message's body, read as the two
// sides read it. Never fails on anything.
void read_any(Kind kind, const uint8_t* data, size_t size);

}  // namespace arietta::endpoint
