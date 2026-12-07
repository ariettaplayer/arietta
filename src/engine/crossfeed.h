// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Crossfeed, for headphones. From loudspeakers, each ear hears both of them: the one on its own
// side directly, the other a little later and, in the low notes, a little softer (the head is in
// the way). Headphones give each ear one channel only, and a recording made for loudspeakers
// then sounds as if its halves sat inside the two ears, which tires on old recordings with an
// instrument on one side only. Crossfeed gives each ear some of the other channel, low notes
// only, as the head would.
//
// How it is done here: the difference between the channels (right minus left) goes through one
// low-pass filter of first order with a gain g below one half, and the result is added to the
// left channel and taken from the right one:
//
//   d = lowpass(R - L);   left' = L + d;   right' = R - d
//
// Three things follow from this form:
//   - what is the same in both channels (a voice in the middle) has no difference, so it goes
//     through untouched;
//   - a sound in one channel only reaches the other ear g times as loud in the low notes, and
//     its own ear 1 - g times as loud: together as loud as before;
//   - the low-pass delays what crosses over, as the way round the head does: by
//     1 / (2 pi hz (1 - g)), a third of a millisecond for the usual settings.
//
// A setting is two numbers: the frequency below which sound crosses over (`hz`), and how much
// softer the other ear hears a sound from one side, in the low notes (`db`).
//
// It is played a fraction of a dB lower: a tone can come out of this louder than it went in when
// the two channels carry it out of step, by at most what highest_gain() says.
#include <cstddef>
#include <cstdint>
#include <string>

namespace arietta {

struct CrossfeedSetting {
	double hz = 0;                    // 0: off
	double db = 0;
	std::string name;                 // "light", "medium", "strong", or empty for numbers of one's own

	bool on() const { return hz > 0 && db > 0; }
	bool operator==(const CrossfeedSetting& other) const { return hz == other.hz && db == other.db; }
	// How much of the difference crosses over in the low notes (g above).
	double share() const;
	// How much later the other ear hears a low note from one side, in seconds.
	double delay_seconds() const;
	// The most a single tone can gain, as a factor of 1 or a little more.
	double highest_gain() const;
	// What the other ear gets of a tone in one channel, and what its own ear keeps, as factors
	// without the lowering.
	double across(double tone_hz) const;
	double direct(double tone_hz) const;
};

// The ready-made settings: "light" (650 Hz, 9.5 dB), "medium" (700 Hz, 6 dB), "strong" (700 Hz,
// 4.5 dB). The numbers are the ones long in use for headphone amplifiers and their imitations
// in software. Anything else gives a setting that is off.
CrossfeedSetting crossfeed_preset(const std::string& name);
// "light", "medium", "strong", "off", or "HZ,DB" (300 to 2000 Hz, 1 to 20 dB). False if it is none of them.
bool parse_crossfeed(const std::string& text, CrossfeedSetting& setting);

// The filter at work on two channels.
class Crossfeed {
public:
	Crossfeed(const CrossfeedSetting& setting, uint32_t rate);
	// Interleaved stereo frames, in place.
	void process(double* samples, size_t frames);
	void reset() { x1_ = y1_ = 0; }
	double lowered_db() const { return lowered_db_; }

private:
	double b_ = 0, a_ = 0, gain_ = 1, lowered_db_ = 0;
	double x1_ = 0, y1_ = 0;
};

}  // namespace arietta
