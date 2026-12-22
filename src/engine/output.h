// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where the player sends audio. PwOutput (PipeWire) is the real one; the tests use a fake.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "engine/audio_format.h"
#include "engine/device_caps.h"

namespace arietta {

// What an output knows about the way from the stream to the device.
struct OutputPath {
	std::string text;         // for display, e.g. "bit-perfect to <device> (44.1 kHz, S32LE)"
	std::string device;       // the device or sink the stream ends up in, if known
	bool resampled = false;   // the sound system runs at another rate than the stream
	uint32_t system_rate = 0; // the rate the sound system runs at, if known
	unsigned device_bits = 0; // the bits per sample the device takes, if known
	bool unchanged = false;   // nothing is known to change the samples on the way
	bool verified = false;    // ... and everything that could change them has been checked
	// The device gets the stream's own samples (or bits, for DSD), and that is checked: what the
	// words "bit-perfect", "native DSD" and "DSD over PCM" mean when nothing is in doubt. Not
	// so for audio decoded from a lossy codec, which has no samples of its own to keep.
	bool exact = false;
	bool shaped = false;      // the output's own volume stage dithers with noise shaping (dither.h)
	double own_gain = 1.0;    // the output's own volume stage (Arietta's volume), 1 where it does nothing
};

class Output {
public:
	virtual ~Output() = default;

	// Start a stream for `fmt`. On failure returns false and a reason a person can read.
	virtual bool open(const AudioFormat& fmt, std::string* error) = 0;
	// Can the final DSP stage leave rounding to this output?
	virtual bool accepts_double_pcm() const { return false; }
	// Before open, for outputs converting floats after live gain. Same
	// convention as Player::set_output_bits (auto, off or a requested depth).
	virtual void set_float_bits(int bits) { float_bits_ = bits; }
	virtual void close() = 0;
	virtual bool is_open() const = 0;
	virtual const AudioFormat& format() const = 0;

	// Queue audio in the format given to open(). Blocks while the buffer is full.
	// Returns false if `abort` became true or the output failed.
	virtual bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) = 0;
	// Nothing more will be written for now: play out what is queued. Does not wait.
	virtual void finish() = 0;
	// True once everything written before finish() has been played. Writing again is allowed.
	virtual bool finished() const = 0;
	// Throw away what is queued (seek, skip). Afterwards played_bytes() == written_bytes().
	virtual void discard() = 0;
	virtual void set_paused(bool paused) = 0;

	virtual double bytes_per_second() const = 0;
	// Counted since open(). Discarded audio counts as played.
	virtual uint64_t written_bytes() const = 0;
	virtual uint64_t played_bytes() const = 0;

	// How long the output had to send silence in this stream because no audio was ready in time.
	// Pauses, seeks and the end of a stream do not count.
	virtual double starved_seconds() const { return 0.0; }
	// Device underruns recovered during playback since open(), where reported. Their duration is unknown.
	virtual uint64_t recovered_underruns() const { return 0; }
	// The sound system moved a playing stream without a reopen. Report once
	// even if several changes came before the next player update.
	virtual bool take_route_change() { return false; }
	// Before reusing a stream for another track, check whether a move
	// requires new channel placement or downmixing.
	virtual bool needs_layout_update() const { return false; }

	// What the device behind this output can do, as far as the output can tell before a stream is
	// opened. Nothing known: an empty answer.
	virtual DeviceCaps capabilities() const { return {}; }

	virtual bool failed() const = 0;
	virtual std::string last_error() const = 0;
	// After a failure: true if closing the output and opening it again may work (for example DSD
	// over PCM had to stop because something else started to play; the player then reopens and the
	// audio goes out another way).
	virtual bool can_retry() const { return false; }
	// After a failure that may be retried: not empty if it was no fault at all but the place it
	// plays to that changed (the system's default output is another one now, and this output was
	// opened as "the default"): words for the listener, and opened again it plays there. The
	// player does not count such a move among the failures it gives up after.
	virtual std::string moved() const { return {}; }
	// Volume applied by the output itself as the samples leave for the device (see volume.h), so that
	// a change is heard at once. 1.0 is full volume and leaves every sample alone. The setting stays
	// for the streams that follow. False if this stream cannot have a volume (DSD that goes out as
	// DSD) or the output has none.
	virtual bool set_gain(double linear) { return linear == 1.0; }
	// The audio written next does not follow what was heard before and starts in mid-music (after a
	// seek): let it come up over a moment instead of starting with a step. An output that can cut
	// softly also does so by itself where it cuts: at a pause and its end, in discard() and close().
	virtual void begin_softly() {}
	virtual OutputPath path() const = 0;
	// What is heard now: a track has become audible (also after a jump in it, `at` seconds into
	// it; `length` 0 where it is not known), or a station has said what it plays. An output that
	// shows it somewhere (a receiver's display) may pass it on; it is called on the player's
	// thread, so it must not wait for anything.
	struct Heard {
		std::string title, artist, album;
		double at = 0, length = 0;
	};
	virtual void now_heard(const Heard&) {}

protected:
	bool allow_float_to_16() const { return float_bits_ == 0 || (float_bits_ > 0 && float_bits_ <= 16); }
	unsigned conversion_bits(PcmFormat format, unsigned device_bits) const {
		if (floating_pcm(format) && float_bits_ >= 8 && float_bits_ <= 24 && unsigned(float_bits_) < device_bits)
			return unsigned(float_bits_);
		return device_bits;
	}

private:
	int float_bits_ = 0;
};

}  // namespace arietta
