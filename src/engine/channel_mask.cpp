// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/channel_mask.h"

#include <cstdio>

namespace arietta {

namespace {

// The bits in their order, and the loudspeaker each one is (ksmedia.h: SPEAKER_...).
constexpr Channel kBits[] = {
	Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR, Channel::FLC, Channel::FRC, Channel::BC,
	Channel::SL, Channel::SR, Channel::TC, Channel::TFL, Channel::TFC, Channel::TFR, Channel::TBL, Channel::TBC, Channel::TBR,
};
constexpr int kCount = sizeof kBits / sizeof kBits[0];

int bit_of(Channel c) {
	if (c == Channel::Mono) c = Channel::FC;
	for (int i = 0; i < kCount; ++i)
		if (kBits[i] == c) return i;
	return -1;
}

}  // namespace

ChannelLayout layout_of_mask(uint32_t mask, uint32_t channels) {
	ChannelLayout out{};
	uint32_t at = 0;
	for (int i = 0; i < kCount && at < channels && at < kMaxChannels; ++i)
		if (mask & (1u << i)) out[at++] = kBits[i];
	return out;
}

uint32_t mask_of_layout(const ChannelLayout& layout, uint32_t channels) {
	if (channels == 0 || channels > kMaxChannels) return 0;
	uint32_t mask = 0;
	int last = -1;
	for (uint32_t i = 0; i < channels; ++i) {
		const int bit = bit_of(layout[i]);
		if (bit <= last) return 0;   // unnamed, named twice, or out of the bits' order
		mask |= 1u << bit;
		last = bit;
	}
	return mask;
}

uint32_t usual_mask(uint32_t channels) {
	switch (channels) {
	case 1: return 0x4;           // centre
	case 2: return 0x3;           // left, right
	case 3: return 0x7;           // left, right, centre
	case 4: return 0x33;          // left, right, back left, back right
	case 5: return 0x607;         // left, right, centre, side left, side right
	case 6: return 0x60F;         // 5.1 with side surrounds, as Windows' own "5.1" (KSAUDIO_SPEAKER_5POINT1_SURROUND)
	case 7: return 0x70F;         // 6.1: back centre too
	case 8: return 0x63F;         // 7.1: back and side surrounds
	default: return 0;
	}
}

std::string mask_words(uint32_t channels, uint32_t given_mask) {
	char text[96];
	if (given_mask) std::snprintf(text, sizeof text, "%u channels (mask 0x%x)", channels, given_mask);
	else if (const uint32_t usual = usual_mask(channels)) std::snprintf(text, sizeof text, "%u channels (no mask; taken as 0x%x)", channels, usual);
	else std::snprintf(text, sizeof text, "%u channels (no mask)", channels);
	return text;
}

}  // namespace arietta
