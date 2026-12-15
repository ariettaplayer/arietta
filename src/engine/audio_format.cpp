// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/audio_format.h"

#include <algorithm>
#include <cstdio>

namespace arietta {

const char* channel_name(Channel c) {
	static const char* const names[] = {"?", "mono", "FL", "FR", "FC", "LFE", "BL", "BR", "SL", "SR", "BC", "FLC", "FRC", "TC", "TFL", "TFC", "TFR", "TBL", "TBC", "TBR"};
	return (size_t)c < sizeof names / sizeof names[0] ? names[(size_t)c] : "?";
}

ChannelLayout default_layout(uint32_t channels) {
	using C = Channel;
	static const ChannelLayout layouts[kMaxChannels + 1] = {
		{},
		{C::Mono},
		{C::FL, C::FR},
		{C::FL, C::FR, C::FC},
		{C::FL, C::FR, C::BL, C::BR},
		{C::FL, C::FR, C::FC, C::BL, C::BR},
		{C::FL, C::FR, C::FC, C::LFE, C::BL, C::BR},
		{C::FL, C::FR, C::FC, C::LFE, C::BC, C::SL, C::SR},
		{C::FL, C::FR, C::FC, C::LFE, C::BL, C::BR, C::SL, C::SR},
	};
	return channels <= kMaxChannels ? layouts[channels] : ChannelLayout{};
}

namespace {

// One bit per loudspeaker; 0 if a place is unknown or a loudspeaker is named twice.
uint32_t speaker_set(const ChannelLayout& layout, uint32_t channels) {
	uint32_t set = 0;
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) {
		const uint32_t bit = 1u << (unsigned)layout[i];
		if (layout[i] == Channel::Unknown || (set & bit)) return 0;
		set |= bit;
	}
	return set;
}

constexpr uint32_t bit(Channel c) { return 1u << (unsigned)c; }

}  // namespace

bool same_speakers(const ChannelLayout& a, const ChannelLayout& b, uint32_t channels) {
	const uint32_t sa = speaker_set(a, channels);
	return sa != 0 && sa == speaker_set(b, channels);
}

std::string layout_name(const ChannelLayout& layout, uint32_t channels) {
	using C = Channel;
	const uint32_t set = speaker_set(layout, channels);
	const uint32_t front = bit(C::FL) | bit(C::FR), centre = bit(C::FC), sub = bit(C::LFE);
	const uint32_t back = bit(C::BL) | bit(C::BR), side = bit(C::SL) | bit(C::SR);
	struct Named {
		uint32_t set;
		const char* name;
	};
	const Named named[] = {
		{bit(C::Mono), "mono"}, {bit(C::FC), "mono"}, {front, "stereo"}, {front | sub, "2.1"}, {front | centre, "3.0"}, {front | centre | sub, "3.1"},
		{front | back, "quad"}, {front | side, "quad"}, {front | centre | bit(C::BC), "4.0"}, {front | back | sub, "4.1"}, {front | side | sub, "4.1"},
		{front | centre | back, "5.0"}, {front | centre | side, "5.0"}, {front | centre | sub | back, "5.1"}, {front | centre | sub | side, "5.1"},
		{front | centre | back | bit(C::BC), "6.0"}, {front | centre | side | bit(C::BC), "6.0"},
		{front | centre | sub | side | bit(C::BC), "6.1"}, {front | centre | sub | back | bit(C::BC), "6.1"},
		{front | centre | back | side, "7.0"}, {front | centre | sub | back | side, "7.1"},
	};
	for (const Named& n : named)
		if (set == n.set) return n.name;
	std::string text;
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) {
		if (i) text += ' ';
		text += channel_name(layout[i]);
	}
	return text;
}

ChannelLayout with_other_surrounds(const ChannelLayout& layout, uint32_t channels, bool* ok) {
	using C = Channel;
	const uint32_t set = speaker_set(layout, channels);
	const uint32_t back = bit(C::BL) | bit(C::BR), side = bit(C::SL) | bit(C::SR);
	const bool has_back = (set & back) == back, has_side = (set & side) == side;
	ChannelLayout out = layout;
	const bool can = set != 0 && has_back != has_side && (set & (back | side)) == (has_back ? back : side);
	if (ok) *ok = can;
	if (!can) return out;
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i) {
		if (out[i] == C::BL) out[i] = C::SL;
		else if (out[i] == C::BR) out[i] = C::SR;
		else if (out[i] == C::SL) out[i] = C::BL;
		else if (out[i] == C::SR) out[i] = C::BR;
	}
	return out;
}

const char* coding_name(Coding c) {
	switch (c) {
	case Coding::Ac3: return "Dolby Digital";
	case Coding::Eac3: return "Dolby Digital Plus";
	case Coding::TrueHd: return "Dolby TrueHD";
	case Coding::Dts: return "DTS";
	case Coding::DtsHd: return "DTS-HD";
	case Coding::None: break;
	}
	return "";
}

const char* objects_name(Coding c) {
	return c == Coding::Dts || c == Coding::DtsHd ? "DTS:X" : "Atmos";
}

size_t AudioFormat::frame_bytes() const {
	if (kind == SampleKind::DSD) return channels;
	if (kind == SampleKind::Coded) return 2u * channels;
	switch (pcm) {
	case PcmFormat::S16: return 2u * channels;
	case PcmFormat::S32: return 4u * channels;
	case PcmFormat::F32: return 4u * channels;
	case PcmFormat::F64: return 8u * channels;
	}
	return 0;
}

unsigned dsd_multiple(uint32_t dsd_rate) {
	if (dsd_rate % 44100 == 0) return dsd_rate / 44100;  // 2822400 / 44100 = 64
	if (dsd_rate % 48000 == 0) return dsd_rate / 48000;  // 48k family (3.072 MHz = "DSD64" too)
	return 0;
}

std::string AudioFormat::describe() const {
	char buf[96];
	if (kind == SampleKind::Coded) {
		// The stream itself: what a listener knows it as. (The carrier it travels in is the output's matter.)
		if (coded_rate % 1000 == 0) std::snprintf(buf, sizeof buf, "%s · %u kHz · %u ch", coding_name(coding), coded_rate / 1000, coded_channels);
		else std::snprintf(buf, sizeof buf, "%s · %.1f kHz · %u ch", coding_name(coding), coded_rate / 1000.0, coded_channels);
		return std::string(buf) + (objects ? std::string(", with ") + objects_name(coding) : "");
	}
	if (kind == SampleKind::DSD) {
		std::snprintf(buf, sizeof buf, "DSD%u · %.4f MHz · %u ch", dsd_multiple(rate), rate / 1e6, channels);
	} else {
		const char* f = pcm == PcmFormat::F32 || pcm == PcmFormat::F64 ? " float" : "";
		if (rate % 1000 == 0)
			std::snprintf(buf, sizeof buf, "%u-bit%s / %u kHz · %u ch", bits, f, rate / 1000, channels);
		else
			std::snprintf(buf, sizeof buf, "%u-bit%s / %.1f kHz · %u ch", bits, f, rate / 1000.0, channels);
	}
	std::string text = buf;
	// More than two channels: say which loudspeakers, and whether the file said so itself.
	if (channels > 2) text += std::string(layout_known() ? " (" : " (taken as ") + layout_name(speakers(), channels) + ")";
	return text;
}

}  // namespace arietta
