// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// DSD byte helpers.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace arietta {

constexpr std::array<uint8_t, 256> make_bit_reverse_table() {
	std::array<uint8_t, 256> t{};
	for (unsigned i = 0; i < 256; ++i) {
		unsigned r = 0;
		for (unsigned b = 0; b < 8; ++b)
			if (i & (1u << b)) r |= 0x80u >> b;
		t[i] = static_cast<uint8_t>(r);
	}
	return t;
}
inline constexpr auto kBitReverse = make_bit_reverse_table();

// Whether two of a device's ways of taking DSD (bytes of a channel side by side, 0 read as 1; the
// first sample in the lowest bit or the highest) pack it differently. A stream packed for the one
// is noise in the other.
inline bool dsd_layout_differs(int32_t interleave_a, bool lsb_a, int32_t interleave_b, bool lsb_b) {
	return (interleave_a ? interleave_a : 1) != (interleave_b ? interleave_b : 1) || lsb_a != lsb_b;
}

// Packs canonical DSD (byte-interleaved per channel, MSB first) into the layout a device negotiated:
// `interleave` bytes of one channel in a row (negative = byte order reversed inside the group, i.e.
// little-endian words), and LSB-first bit order if `lsb_first`. Example: DSD_U32_BE = interleave 4, MSB.
class DsdPacker {
public:
	void configure(unsigned channels, int interleave, bool lsb_first) {
		channels_ = channels;
		interleave_ = interleave == 0 ? 1 : interleave;
		lsb_ = lsb_first;
	}
	unsigned channels() const { return channels_; }
	unsigned group_size() const { return static_cast<unsigned>(std::abs(interleave_)); }
	// Bytes of input (== output) that form one complete output frame.
	size_t stride() const { return static_cast<size_t>(channels_) * group_size(); }

	// in_bytes must be a multiple of stride(). out may not alias in.
	void pack(const uint8_t* in, uint8_t* out, size_t in_bytes) const {
		const unsigned k = group_size();
		const size_t frames = in_bytes / stride();
		for (size_t f = 0; f < frames; ++f) {
			const uint8_t* src = in + f * stride();      // k canonical steps of `channels_` bytes
			uint8_t* dst = out + f * stride();
			for (unsigned c = 0; c < channels_; ++c) {
				for (unsigned j = 0; j < k; ++j) {
					uint8_t b = src[j * channels_ + c];
					if (lsb_) b = kBitReverse[b];
					dst[c * k + (interleave_ > 0 ? j : k - 1 - j)] = b;
				}
			}
		}
	}

private:
	unsigned channels_ = 2;
	int interleave_ = 1;
	bool lsb_ = false;
};

// DSD over PCM (DoP), for DACs that play DSD but only accept it disguised as PCM. Sixteen DSD bits of
// a channel ride in the low 16 bits of a 24-bit sample, under a marker byte that alternates between
// 0x05 and 0xFA from one sample to the next. The PCM rate is the DSD rate / 16 (176.4 kHz for DSD64).
// A DAC that knows DoP sees the markers and plays the bits as DSD.
//
// Everything between the player and the DAC has to pass the samples untouched. If anything changes
// them (volume, resampling, mixing), the DAC no longer sees the markers and plays the DSD bits as
// if they were PCM: loud noise. So DoP may only be sent over a path that is verified bit-perfect.
// The player does not use this yet for that reason.
class DopPacker {
public:
	explicit DopPacker(unsigned channels = 2) : channels_(channels) {}
	unsigned channels() const { return channels_; }
	void reset() { marker_ = 0x05; }

	// in: canonical DSD (byte-interleaved channels, MSB first); in_bytes a multiple of 2 * channels.
	// out: one 32-bit little-endian sample per channel for every two DSD bytes of it, the 24-bit DoP
	// word in the upper three bytes. out must hold in_bytes * 2 bytes.
	void pack(const uint8_t* in, uint8_t* out, size_t in_bytes) {
		const size_t frames = in_bytes / (2 * static_cast<size_t>(channels_));
		for (size_t f = 0; f < frames; ++f) {
			const uint8_t* older = in + (2 * f) * channels_;
			const uint8_t* newer = older + channels_;
			for (unsigned c = 0; c < channels_; ++c) {
				uint8_t* sample = out + (f * channels_ + c) * 4;
				sample[0] = 0;
				sample[1] = newer[c];
				sample[2] = older[c];
				sample[3] = marker_;
			}
			marker_ = marker_ == 0x05 ? 0xFA : 0x05;
		}
	}

private:
	unsigned channels_;
	uint8_t marker_ = 0x05;
};

}  // namespace arietta
