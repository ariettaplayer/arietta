// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Loudspeaker names: ours and PipeWire's.
#include <spa/param/audio/raw.h>

#include "engine/audio_format.h"

namespace arietta {

inline uint32_t to_spa_channel(Channel c) {
	switch (c) {
	case Channel::Mono: return SPA_AUDIO_CHANNEL_MONO;
	case Channel::FL: return SPA_AUDIO_CHANNEL_FL;
	case Channel::FR: return SPA_AUDIO_CHANNEL_FR;
	case Channel::FC: return SPA_AUDIO_CHANNEL_FC;
	case Channel::LFE: return SPA_AUDIO_CHANNEL_LFE;
	case Channel::BL: return SPA_AUDIO_CHANNEL_RL;
	case Channel::BR: return SPA_AUDIO_CHANNEL_RR;
	case Channel::SL: return SPA_AUDIO_CHANNEL_SL;
	case Channel::SR: return SPA_AUDIO_CHANNEL_SR;
	case Channel::BC: return SPA_AUDIO_CHANNEL_RC;
	case Channel::FLC: return SPA_AUDIO_CHANNEL_FLC;
	case Channel::FRC: return SPA_AUDIO_CHANNEL_FRC;
	case Channel::TC: return SPA_AUDIO_CHANNEL_TC;
	case Channel::TFL: return SPA_AUDIO_CHANNEL_TFL;
	case Channel::TFC: return SPA_AUDIO_CHANNEL_TFC;
	case Channel::TFR: return SPA_AUDIO_CHANNEL_TFR;
	case Channel::TBL: return SPA_AUDIO_CHANNEL_TRL;
	case Channel::TBC: return SPA_AUDIO_CHANNEL_TRC;
	case Channel::TBR: return SPA_AUDIO_CHANNEL_TRR;
	case Channel::Unknown: break;
	}
	return SPA_AUDIO_CHANNEL_UNKNOWN;
}

inline Channel from_spa_channel(uint32_t id) {
	switch (id) {
	case SPA_AUDIO_CHANNEL_MONO: return Channel::Mono;
	case SPA_AUDIO_CHANNEL_FL: return Channel::FL;
	case SPA_AUDIO_CHANNEL_FR: return Channel::FR;
	case SPA_AUDIO_CHANNEL_FC: return Channel::FC;
	case SPA_AUDIO_CHANNEL_LFE: return Channel::LFE;
	case SPA_AUDIO_CHANNEL_RL: return Channel::BL;
	case SPA_AUDIO_CHANNEL_RR: return Channel::BR;
	case SPA_AUDIO_CHANNEL_SL: return Channel::SL;
	case SPA_AUDIO_CHANNEL_SR: return Channel::SR;
	case SPA_AUDIO_CHANNEL_RC: return Channel::BC;
	case SPA_AUDIO_CHANNEL_FLC: return Channel::FLC;
	case SPA_AUDIO_CHANNEL_FRC: return Channel::FRC;
	case SPA_AUDIO_CHANNEL_TC: return Channel::TC;
	case SPA_AUDIO_CHANNEL_TFL: return Channel::TFL;
	case SPA_AUDIO_CHANNEL_TFC: return Channel::TFC;
	case SPA_AUDIO_CHANNEL_TFR: return Channel::TFR;
	case SPA_AUDIO_CHANNEL_TRL: return Channel::TBL;
	case SPA_AUDIO_CHANNEL_TRC: return Channel::TBC;
	case SPA_AUDIO_CHANNEL_TRR: return Channel::TBR;
	default: return Channel::Unknown;
	}
}

// PipeWire's ids for a layout of ours, and ours for PipeWire's.
inline void to_spa_positions(const ChannelLayout& layout, uint32_t channels, uint32_t* pos) {
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) pos[i] = to_spa_channel(layout[i]);
}
inline ChannelLayout from_spa_positions(const uint32_t* pos, uint32_t channels) {
	ChannelLayout out{};
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) out[i] = from_spa_channel(pos[i]);
	return out;
}

}  // namespace arietta
