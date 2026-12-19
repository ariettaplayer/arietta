// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A float sample as a decoder gave it, made safe for what follows.
//
// A float file may hold what is no number (NaN, infinity), by a fault of the program that wrote
// it or on purpose. No integer holds such a sample (made into one it is a click at full scale),
// and a filter that feeds back on itself gives nothing else once it has taken one in: the
// equaliser, de-emphasis, the modulators of "everything as DSD" (whose bits then stand still, a
// steady level at full scale). So it is silence here, at the one place such samples come in. A
// number beyond anything a recording holds (180 dB over full scale) is held there, so that sums
// and gains of it stay numbers in a float too. Every other sample is left as it is, bit for bit.
#include <cmath>
#include <cstdint>
#include <cstring>

#include "engine/audio_format.h"

namespace arietta {

// The interleaved stream need not be aligned for either type.
inline double read_float_sample(const uint8_t* in, size_t i, PcmFormat format) {
	if (format == PcmFormat::F64) {
		double v;
		std::memcpy(&v, in + i * sizeof(v), sizeof(v));
		return v;
	}
	float v;
	std::memcpy(&v, in + i * sizeof(v), sizeof(v));
	return v;
}

inline constexpr float kMostFloatSample = 1.0e9f;

inline float safe_sample(float v) {
	if (!std::isfinite(v)) return 0.0f;
	if (v > kMostFloatSample) return kMostFloatSample;
	if (v < -kMostFloatSample) return -kMostFloatSample;
	return v;
}
// (A double is held before it is made a float, which would make infinity of one too large.)
inline float safe_sample(double v) {
	if (!std::isfinite(v)) return 0.0f;
	if (v > kMostFloatSample) return kMostFloatSample;
	if (v < -kMostFloatSample) return -kMostFloatSample;
	return (float)v;
}

}  // namespace arietta
