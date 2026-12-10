// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the listener has switched on to change the sound: an equaliser, a correction filter,
// crossfeed. All of it is off unless asked for, works on PCM only, and each stage says in the
// path line what it does. One set of these belongs to a stream from its opening to its end;
// another set means the stream is built anew at the place it is at.
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/correction.h"
#include "engine/crossfeed.h"
#include "engine/downmix.h"
#include "engine/dsd_to_pcm.h"
#include "engine/eq.h"
#include "engine/speed.h"

namespace arietta {

struct Processing {
	std::shared_ptr<const EqProfile> equaliser;
	std::shared_ptr<const Correction> correction;
	CrossfeedSetting crossfeed;
	// How channels are mixed down where the device lacks loudspeakers (the mix itself is decided
	// by the device: see Player::set_downmix_mode).
	MixLevels downmix;
	// How DSD is converted where it becomes PCM (not a stage that is "at work" on DSD that goes
	// out as DSD: that is left alone).
	DsdConversion dsd_to_pcm;
	// Pre-emphasis undone where the disc or its sheet says it was mastered with it (deemphasis.h).
	bool deemphasis = true;
	// The middle of the stereo picture taken out where the voice is, for singing along (voice.h);
	// about the music, not the output. For a station too: it is PCM like any other.
	bool voice_quieter = false;
	// Another speed or pitch (speed.h), for whatever is not a station: one for music, one for
	// talk (is_talk).
	SpeedSetting speed, talk_speed;
	const SpeedSetting& speed_for(bool talk) const { return talk ? talk_speed : speed; }

	// Which of them would work on audio like this (its channels as they are after any mixing
	// down), by name: "making the voice quieter", "the equaliser", "the correction filter", "the crossfeed".
	std::vector<std::string> at_work_on(const AudioFormat& audio, bool talk = false) const;
};

// "the equaliser is", "the equaliser and the crossfeed are" ...
std::string named_with_verb(const std::vector<std::string>& names, const char* one, const char* several);

}  // namespace arietta
