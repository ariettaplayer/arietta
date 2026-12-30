// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The end of one track laid over the beginning of the next (the listener's crossfade; off unless
// asked for).
//
// It works on what leaves the stages, just before the output: each track has had everything done
// to it with its own settings (its level, the speed), and the two are only added. The player holds
// back the last seconds of a track (`hold`) and, where the next track joins the same stream, lays
// the next one's beginning over them (`begin`, then `mix`); where it does not, what is held is
// written as it is (`release`). The end fades out as the beginning fades in, by a raised cosine
// whose two gains add up to one, so the sum can never go over full scale. Integers are dithered
// at the stream's significant bits (32 bits are rounded), floats are left as they come out.
// PCM only: DSD and coded streams cannot be added.
#include "audio_format.h"
#include "dither.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace arietta {

struct CrossfadeSetting {
	double seconds = 0;           // 0: off
	bool within_albums = false;   // also between tracks of one album (which mostly run into each other as they are)
	bool on() const { return seconds > 0; }
	bool operator==(const CrossfadeSetting&) const = default;
};

// The longest crossfade that may be set, in seconds.
constexpr double kLongestCrossfade = 12.0;

// Whether a stream of this format can be crossfaded.
bool can_crossfade(const AudioFormat& stream);

class Crossfader {
public:
	// Nothing held, nothing being laid over.
	void reset();
	bool idle() const { return !mixing_ && held_.empty(); }
	bool mixing() const { return mixing_; }
	size_t held_bytes() const { return held_.size(); }

	// The end of a track, held back.
	void hold(const uint8_t* data, size_t bytes);
	// The first `bytes` of what is held (whole frames of `frame` bytes), given up as they are: the
	// output would run dry before the next track came.
	void give_up_front(size_t bytes, size_t frame, std::vector<uint8_t>& out);
	// The next track begins in the same stream, of format `stream`: the next `extra` bytes that
	// come are still the track before's (what its stages held), then the next one's are laid over
	// all that is held. The first `plain` of the bytes that come go out as they are before that
	// (where the stages held more than the fade is long; nothing is held then). Returns the length
	// of the fade in bytes.
	size_t begin(const AudioFormat& stream, size_t extra, size_t plain = 0);
	// What to write for `bytes` of what comes now.
	void mix(const uint8_t* data, size_t bytes, std::vector<uint8_t>& out);
	// What is left: what is held, as it is (no next track after all), or the rest of the fade with
	// nothing laid over it (the next track ended first).
	void release(std::vector<uint8_t>& out);

private:
	std::vector<uint8_t> held_;
	bool mixing_ = false;
	AudioFormat format_;
	size_t plain_ = 0;            // bytes still to go out as they are before the fade
	size_t extra_ = 0;            // bytes still to be added to what is held
	size_t done_ = 0;             // bytes of the fade written
	size_t length_ = 0;           // the fade's whole length in bytes, once begun (held_ with extra_)
	std::unique_ptr<Dither> dither_;
	std::vector<double> a_, b_;
	std::vector<int32_t> ints_;

	void lay_over(const uint8_t* next, size_t bytes, std::vector<uint8_t>& out);
};

}  // namespace arietta
