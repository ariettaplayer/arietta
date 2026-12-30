// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Another speed and another pitch, each without the other: an audiobook or a talk at one and a
// half times its speed with the voice as it is, a piece a semitone lower to play along with it.
//
// The stretching and the shift of pitch are Rubber Band's (Rubber Band Library, by Breakfast
// Quay; its R3 engine, "finer"), which is what the best programs for it use: it keeps a voice a
// voice and a chord a chord where a plain stretch makes them flutter or echo. It is optional at
// build time; without it the setting is there and does nothing, and says why.
//
// Off unless the listener asks for it, PCM only, and never for a station (what is live cannot
// be heard faster than it comes). Timing is exact, as in every stage of Arietta: N frames in
// are N / speed frames out (rounded to the frame), the first of them where the first frame
// in would be heard, so the player's place in the track (which it works out from what was
// played, times the speed) and the beginning of the next track are where they should be.
#include <string>

#include "engine/phrase.h"

namespace arietta {

struct SpeedSetting {
	double speed = 1.0;                // 1: as recorded; 1.5: faster, 0.75: slower (kLowest to kHighest)
	double semitones = 0;              // the pitch, up or down, in semitones (-kMostSemitones to kMostSemitones)
	static constexpr double kLowest = 0.25, kHighest = 4.0, kMostSemitones = 12;
	bool on() const { return speed != 1.0 || semitones != 0; }
	bool operator==(const SpeedSetting&) const = default;
	// Held within the limits; anything not a number is as recorded.
	SpeedSetting held() const;
	// For the path line: "played at 1.5 times its speed, the pitch kept", "2 semitones higher".
	Fact said() const;
	std::string words() const { return said().words; }
};

// Whether this build can change speed and pitch (it has Rubber Band), and its version.
bool speed_available();
std::string speed_library();

// Talk rather than music (an audiobook, a podcast, a radio play, a lecture): it has a speed of
// its own (Processing::talk_speed), so that a book heard faster leaves the music as it is. Told
// by the file (an audiobook's .m4b) or by its genre ("Audiobook", "Podcast", "Speech", "Spoken
// Word", "Hörbuch", "Hörspiel"), as the library tells where a long track goes on from.
bool is_talk(const std::string& path, const std::string& genre);

}  // namespace arietta
