// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/asio_samples.h"

#include "asiosys.h"
#include "asio.h"

#include <cstring>

namespace arietta {

namespace {

struct Known {
	AsioSample sample;
	int32_t type;
	const char* name;
	unsigned bytes, bits;
};

constexpr Known kKnown[] = {
	{AsioSample::Int16LSB, ASIOSTInt16LSB, "S16_LE", 2, 16},
	{AsioSample::Int24LSB, ASIOSTInt24LSB, "S24_3LE", 3, 24},
	{AsioSample::Int32LSB, ASIOSTInt32LSB, "S32_LE", 4, 32},
	{AsioSample::Float32LSB, ASIOSTFloat32LSB, "F32_LE", 4, 0},
	{AsioSample::Float64LSB, ASIOSTFloat64LSB, "F64_LE", 8, 0},
	{AsioSample::Int32LSB16, ASIOSTInt32LSB16, "S16 in 32 bits, LE", 4, 16},
	{AsioSample::Int32LSB18, ASIOSTInt32LSB18, "S18 in 32 bits, LE", 4, 18},
	{AsioSample::Int32LSB20, ASIOSTInt32LSB20, "S20 in 32 bits, LE", 4, 20},
	{AsioSample::Int32LSB24, ASIOSTInt32LSB24, "S24 in 32 bits, LE", 4, 24},
	{AsioSample::Int16MSB, ASIOSTInt16MSB, "S16_BE", 2, 16},
	{AsioSample::Int24MSB, ASIOSTInt24MSB, "S24_3BE", 3, 24},
	{AsioSample::Int32MSB, ASIOSTInt32MSB, "S32_BE", 4, 32},
	{AsioSample::Float32MSB, ASIOSTFloat32MSB, "F32_BE", 4, 0},
	{AsioSample::Float64MSB, ASIOSTFloat64MSB, "F64_BE", 8, 0},
	{AsioSample::Int32MSB16, ASIOSTInt32MSB16, "S16 in 32 bits, BE", 4, 16},
	{AsioSample::Int32MSB18, ASIOSTInt32MSB18, "S18 in 32 bits, BE", 4, 18},
	{AsioSample::Int32MSB20, ASIOSTInt32MSB20, "S20 in 32 bits, BE", 4, 20},
	{AsioSample::Int32MSB24, ASIOSTInt32MSB24, "S24 in 32 bits, BE", 4, 24},
	{AsioSample::DsdMSB1, ASIOSTDSDInt8MSB1, "DSD, first bit at the top", 1, 0},
	{AsioSample::DsdLSB1, ASIOSTDSDInt8LSB1, "DSD, first bit at the bottom", 1, 0},
};

const Known* known(AsioSample s) {
	for (const Known& k : kKnown)
		if (k.sample == s) return &k;
	return nullptr;
}

bool big_endian(AsioSample s) {
	switch (s) {
	case AsioSample::Int16MSB: case AsioSample::Int24MSB: case AsioSample::Int32MSB: case AsioSample::Float32MSB: case AsioSample::Float64MSB:
	case AsioSample::Int32MSB16: case AsioSample::Int32MSB18: case AsioSample::Int32MSB20: case AsioSample::Int32MSB24:
		return true;
	default:
		return false;
	}
}

// The bits a type keeps at the bottom of 32 (ASIO's "32 bit data with N bit alignment"); 0 for others.
unsigned low_aligned(AsioSample s) {
	switch (s) {
	case AsioSample::Int32LSB16: case AsioSample::Int32MSB16: return 16;
	case AsioSample::Int32LSB18: case AsioSample::Int32MSB18: return 18;
	case AsioSample::Int32LSB20: case AsioSample::Int32MSB20: return 20;
	case AsioSample::Int32LSB24: case AsioSample::Int32MSB24: return 24;
	default: return 0;
	}
}

uint8_t reversed(uint8_t b) {
	b = (uint8_t)((b & 0xF0) >> 4 | (b & 0x0F) << 4);
	b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
	return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}

// `bytes` bytes of `v`, the lowest first, or the highest first.
void put_bytes(uint8_t* out, uint64_t v, unsigned bytes, bool big) {
	for (unsigned i = 0; i < bytes; ++i) out[big ? bytes - 1 - i : i] = (uint8_t)(v >> (8 * i));
}

}  // namespace

AsioSample asio_sample_of(int32_t type) {
	for (const Known& k : kKnown)
		if (k.type == type) return k.sample;
	return AsioSample::Unknown;
}

int32_t asio_type_of(AsioSample s) {
	const Known* k = known(s);
	return k ? k->type : -1;
}

const char* asio_sample_name(AsioSample s) {
	const Known* k = known(s);
	return k ? k->name : "a sample type Arietta does not write";
}

unsigned asio_sample_bytes(AsioSample s) {
	const Known* k = known(s);
	return k ? k->bytes : 0;
}

unsigned asio_sample_bits(AsioSample s) {
	const Known* k = known(s);
	return k ? k->bits : 0;
}

bool asio_sample_float(AsioSample s) {
	return s == AsioSample::Float32LSB || s == AsioSample::Float64LSB || s == AsioSample::Float32MSB || s == AsioSample::Float64MSB;
}

bool asio_sample_dsd(AsioSample s) { return s == AsioSample::DsdMSB1 || s == AsioSample::DsdLSB1; }

void asio_put_channel(AsioSample s, const uint8_t* in, size_t stride, bool ring_float, size_t frames, uint8_t* out) {
	if (s == AsioSample::DsdMSB1) {
		for (size_t f = 0; f < frames; ++f) out[f] = in[f * stride];
		return;
	}
	if (s == AsioSample::DsdLSB1) {
		for (size_t f = 0; f < frames; ++f) out[f] = reversed(in[f * stride]);
		return;
	}
	const unsigned bytes = asio_sample_bytes(s);
	if (bytes == 0) return;
	const bool big = big_endian(s);
	const unsigned low = low_aligned(s);
	for (size_t f = 0; f < frames; ++f) {
		const uint8_t* at = in + f * stride;
		uint32_t u = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
		uint8_t* to = out + f * bytes;
		if (s == AsioSample::Float32LSB || s == AsioSample::Float32MSB) {
			if (!ring_float) {
				const float v = (float)((double)(int32_t)u / 2147483648.0);
				std::memcpy(&u, &v, 4);
			}
			put_bytes(to, u, 4, big);
		} else if (s == AsioSample::Float64LSB || s == AsioSample::Float64MSB) {
			double v;
			if (ring_float) {
				float x;
				std::memcpy(&x, &u, 4);
				v = x;
			} else {
				v = (double)(int32_t)u / 2147483648.0;
			}
			uint64_t w;
			std::memcpy(&w, &v, 8);
			put_bytes(to, w, 8, big);
		} else {
			int32_t v = (int32_t)u;
			if (ring_float) {
				// Not given (the ring is float only for a driver of floats); rounded, for completeness.
				float x;
				std::memcpy(&x, &u, 4);
				const double scaled = (double)x * 2147483648.0;
				v = scaled >= 2147483647.0 ? INT32_MAX : scaled <= -2147483648.0 ? INT32_MIN : (int32_t)(scaled < 0 ? scaled - 0.5 : scaled + 0.5);
			}
			if (low) {
				put_bytes(to, (uint32_t)(v >> (32 - low)), 4, big);   // arithmetic: the sign fills the top
			} else {
				put_bytes(to, (uint32_t)v >> (32 - 8 * bytes), bytes, big);
			}
		}
	}
}

}  // namespace arietta
