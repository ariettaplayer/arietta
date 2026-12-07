// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/downmix.h"

#include <algorithm>
#include <cmath>

namespace arietta {

namespace {

constexpr double kHalfPower = 0.70710678118654752;   // -3 dB: one channel shared between two loudspeakers

struct Share {
	Channel to;
	double gain;
};

bool has(const ChannelLayout& layout, uint32_t channels, Channel c) {
	for (uint32_t i = 0; i < channels && i < kMaxChannels; ++i)
		if (layout[i] == c) return true;
	return false;
}

// Levels as Dolby's mixing levels and other decoders count them: every 3 dB halves the power, so
// that -3 dB is exactly half the power (0.7071) and -6 dB half the amplitude (0.5).
double gain_of(double db) { return db <= -90 ? 0.0 : std::pow(2.0, db / 6.0); }

// Where a channel goes when its own loudspeaker is missing: the next best places, tried in turn by
// the caller until all of them exist. Empty: it is left out.
std::vector<Share> elsewhere(Channel c, const ChannelLayout& to, uint32_t n, const MixLevels& levels) {
	using C = Channel;
	const auto both = [&](C a, C b) { return has(to, n, a) && has(to, n, b); };
	const double centre = gain_of(levels.centre_db), surround = gain_of(levels.surround_db);
	switch (c) {
	case C::Mono: return has(to, n, C::FC) ? std::vector<Share>{{C::FC, 1.0}} : std::vector<Share>{{C::FL, kHalfPower}, {C::FR, kHalfPower}};
	case C::FL: return {{has(to, n, C::Mono) ? C::Mono : C::FC, kHalfPower}};
	case C::FR: return {{has(to, n, C::Mono) ? C::Mono : C::FC, kHalfPower}};
	case C::FC: return has(to, n, C::Mono) ? std::vector<Share>{{C::Mono, 1.0}} : std::vector<Share>{{C::FL, centre}, {C::FR, centre}};
	case C::LFE:
		if (!levels.lfe) return {};
		return has(to, n, C::Mono) ? std::vector<Share>{{C::Mono, 1.0}} : std::vector<Share>{{C::FL, kHalfPower}, {C::FR, kHalfPower}};
	case C::SL: return {{has(to, n, C::BL) ? C::BL : C::FL, has(to, n, C::BL) ? 1.0 : surround}};
	case C::SR: return {{has(to, n, C::BR) ? C::BR : C::FR, has(to, n, C::BR) ? 1.0 : surround}};
	case C::BL: return {{has(to, n, C::SL) ? C::SL : C::FL, has(to, n, C::SL) ? 1.0 : surround}};
	case C::BR: return {{has(to, n, C::SR) ? C::SR : C::FR, has(to, n, C::SR) ? 1.0 : surround}};
	case C::BC:
		if (both(C::BL, C::BR)) return {{C::BL, kHalfPower}, {C::BR, kHalfPower}};
		if (both(C::SL, C::SR)) return {{C::SL, kHalfPower}, {C::SR, kHalfPower}};
		return {{C::FL, kHalfPower * surround}, {C::FR, kHalfPower * surround}};
	case C::FLC: return {{C::FL, kHalfPower}, {C::FC, kHalfPower}};
	case C::FRC: return {{C::FR, kHalfPower}, {C::FC, kHalfPower}};
	case C::TFL: return {{C::FL, kHalfPower}};
	case C::TFR: return {{C::FR, kHalfPower}};
	case C::TFC: return {{C::FC, kHalfPower}};
	case C::TBL: return {{C::BL, kHalfPower}};
	case C::TBR: return {{C::BR, kHalfPower}};
	case C::TBC: return {{C::BC, kHalfPower}};
	case C::TC: return {{C::FL, 0.5}, {C::FR, 0.5}};
	case C::Unknown: break;
	}
	return {};
}

// Follows a channel to loudspeakers the device has, however many steps that takes.
void settle(Channel c, double gain, const ChannelLayout& to, uint32_t n, const MixLevels& levels, std::vector<Share>& out, int depth = 0) {
	if (has(to, n, c)) {
		out.push_back({c, gain});
		return;
	}
	if (depth > 4) return;
	for (const Share& s : elsewhere(c, to, n, levels)) settle(s.to, gain * s.gain, to, n, levels, out, depth + 1);
}

}  // namespace

MixMatrix mix_matrix(const ChannelLayout& from, uint32_t from_channels, const ChannelLayout& to, uint32_t to_channels, const MixLevels& levels) {
	MixMatrix m;
	if (from_channels == 0 || to_channels == 0 || from_channels > kMaxChannels || to_channels > kMaxChannels) return m;
	for (uint32_t i = 0; i < from_channels; ++i)
		if (from[i] == Channel::Unknown) return m;
	for (uint32_t o = 0; o < to_channels; ++o)
		if (to[o] == Channel::Unknown) return m;
	m.in_channels = from_channels;
	m.out_channels = to_channels;
	m.gain.assign((size_t)from_channels * to_channels, 0.0);
	for (uint32_t i = 0; i < from_channels; ++i) {
		std::vector<Share> shares;
		settle(from[i], 1.0, to, to_channels, levels, shares);
		if (from[i] == Channel::LFE && !has(to, to_channels, Channel::LFE)) (shares.empty() ? m.lfe_dropped : m.lfe_mixed) = true;
		for (const Share& s : shares)
			for (uint32_t o = 0; o < to_channels; ++o)
				if (to[o] == s.to) m.gain[(size_t)o * from_channels + i] += s.gain;
	}
	// Lowered so far that the loudest loudspeaker cannot go over full scale, whatever the channels hold.
	double most = 0;
	for (uint32_t o = 0; o < to_channels; ++o) {
		double sum = 0;
		for (uint32_t i = 0; i < from_channels; ++i) sum += std::fabs(m.gain[(size_t)o * from_channels + i]);
		most = std::max(most, sum);
	}
	if (most > 1.0) {
		for (double& g : m.gain) g /= most;
		m.lowered_db = 20.0 * std::log10(most);
	}
	return m;
}

}  // namespace arietta
