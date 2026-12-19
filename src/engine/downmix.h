// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Mixing channels down, for a device that lacks loudspeakers the audio has (5.1 on a stereo DAC).
//
// The rules are the usual ones (ITU-R BS.775): a channel whose loudspeaker is missing goes to the
// nearest ones the device has, 3 dB down where it is split between two; the centre to left and
// right, a surround to the front on its own side, a back centre to both surrounds. The channel for
// low-frequency effects is left out, as the standards recommend: it is meant to be played 10 dB
// louder than the others by a subwoofer and would swamp ordinary loudspeakers.
//
// The whole mix is then lowered so far that it cannot clip even if all channels are at full scale
// at once (7.7 dB for 5.1 to stereo). That costs level, never detail: the mix is made in floating
// point, and the listener has a volume control.
//
// The listener may choose other levels (MixLevels): the centre at -4.5 or -6 dB (the levels a
// Dolby Digital stream may ask for, and which other decoders offer), the surrounds at -6 dB or
// left out, and the bass effects channel mixed in (where its loudspeaker is missing, to the
// fronts at -3 dB each, like the centre: at the level it was recorded at, not 10 dB up).
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_format.h"

namespace arietta {

// In dB as Dolby counts them: every 3 dB halves the power (-3 dB: 0.7071, -4.5: 0.5946, -6: 0.5).
struct MixLevels {
	double centre_db = -3;             // the centre to left and right, each
	double surround_db = -3;           // a surround to the front on its side; below -90: left out
	bool lfe = false;                  // the bass effects channel mixed in where it has no loudspeaker
	bool mono = false;                 // after any downmix to left and right
	bool usual() const { return !mono && centre_db == -3 && surround_db == -3 && !lfe; }
	bool operator==(const MixLevels&) const = default;
};

struct MixMatrix {
	uint32_t in_channels = 0, out_channels = 0;
	std::vector<double> gain;          // [out * in_channels + in], the lowering included
	double lowered_db = 0;             // how much the whole mix was lowered so that it cannot clip
	bool lfe_dropped = false;
	bool lfe_mixed = false;            // the bass effects channel went into other loudspeakers
	bool valid() const { return in_channels > 0 && out_channels > 0; }
	double at(uint32_t out, uint32_t in) const { return gain[out * in_channels + in]; }
};

// The matrix from one arrangement of loudspeakers to another. Not valid if a channel has no name.
MixMatrix mix_matrix(const ChannelLayout& from, uint32_t from_channels, const ChannelLayout& to, uint32_t to_channels, const MixLevels& levels = {});

}  // namespace arietta
