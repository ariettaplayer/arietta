// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Windows names the loudspeakers of a stream with a mask of bits (WAVEFORMATEXTENSIBLE's
// dwChannelMask, SPEAKER_FRONT_LEFT = 1, ...), and the channels come in the order of those bits.
// Pure logic, so that it is tested on every system.
#include <cstdint>
#include <string>

#include "engine/audio_format.h"

namespace arietta {

// The loudspeakers of `mask` in the order of its bits; places beyond the mask's bits are Unknown.
ChannelLayout layout_of_mask(uint32_t mask, uint32_t channels);
// The mask of a layout whose channels are named, each once, in the order of the bits; 0 if the
// layout cannot be said that way (a name twice, a channel without a name, another order).
uint32_t mask_of_layout(const ChannelLayout& layout, uint32_t channels);
// The usual mask for a count of channels (what Windows takes for a stream that names none).
uint32_t usual_mask(uint32_t channels);
// A count of channels and the mask a format gave with it, in words for a report: "2 channels
// (mask 0x3)", or where it gave none "2 channels (no mask; taken as 0x3)": a driver that names no
// loudspeakers is what such a report is for.
std::string mask_words(uint32_t channels, uint32_t given_mask);

}  // namespace arietta
