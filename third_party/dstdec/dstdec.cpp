// SPDX-License-Identifier: LGPL-2.1-or-later
/*
 * Direct Stream Transfer (DST) decoder
 * Copyright (c) 2014 Peter Ross <pross@xvid.org>
 * Copyright (c) 2026 Arietta contributors (the changes listed in dstdec.cpp)
 *
 * This file is derived from FFmpeg (libavcodec/dstdec.c, release n9.1).
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/*
 * Direct Stream Transfer (DST) decoder
 * ISO/IEC 14496-3 Part 3 Subpart 10: Technical description of lossless coding of oversampled audio
 *
 * Changes made for Arietta (November 2026):
 *  - Stand-alone C++: no libavcodec context, packets or frames. The bit reader and the Rice code reader
 *    are written here instead of using FFmpeg's get_bits.h and golomb.h.
 *  - The output is always DSD (byte-interleaved channels, most significant bit first). The conversion
 *    to PCM is gone.
 *  - The frame size is given in bytes per channel instead of being derived from a sample rate.
 *  - Every failure fills the output with DSD silence (0x69) and reports Invalid or Unsupported.
 *  - Stricter input checks: reads past the end of the frame yield zero bits and never touch memory
 *    outside the input; a Rice code that runs into the end of the frame is an error; predictor
 *    coefficients must fit their 9-bit range; a frame stored without compression must be complete
 *    (FFmpeg pads a short one with silence); a Rice-coded table must be longer than its plainly
 *    stored start.
 *  - A probability table of length one has no entry in the stream; its value is 128. FFmpeg n9.1
 *    reads a flag and an entry there, which misreads such frames (checked with frames made by our
 *    test encoder against the ISO/IEC reference-derived decoder this file replaces).
 *  - The prediction history of each channel is kept in two 64-bit words instead of a byte array.
 */

#include "dstdec.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace dstdec {

namespace {

constexpr int8_t kFsetsCodePredCoeff[3][3] = {
	{-8},
	{-16, 8},
	{-9, -5, 6},
};

constexpr int8_t kProbsCodePredCoeff[3][3] = {
	{-8},
	{-16, 8},
	{-24, 24, -8},
};

// Reads bits most significant first. Past the end of the input every bit reads as zero.
class BitReader {
public:
	BitReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

	// n: 0..25
	unsigned get(unsigned n) {
		if (n == 0) return 0;
		if (have_ < n) refill();
		const unsigned v = static_cast<unsigned>(cache_ >> (64 - n));
		cache_ <<= n;
		have_ -= n;
		used_ += n;
		return v;
	}
	// Two's complement value of n bits (n: 1..25).
	int get_signed(unsigned n) {
		const int v = static_cast<int>(get(n));
		const int m = 1 << (n - 1);
		return (v ^ m) - m;
	}
	// Bits of real input not yet read; negative after reading past the end.
	long long left() const { return static_cast<long long>(size_) * 8 - static_cast<long long>(used_); }

private:
	void refill() {
		while (have_ <= 56) {
			const uint64_t b = byte_ < size_ ? data_[byte_] : 0;
			++byte_;
			cache_ |= b << (56 - have_);
			have_ += 8;
		}
	}

	const uint8_t* data_;
	size_t size_;
	size_t byte_ = 0;
	uint64_t cache_ = 0;
	unsigned have_ = 0;
	unsigned long long used_ = 0;
};

int log2u(unsigned v) { return 31 - std::countl_zero(v | 1u); }

// Rice code: a run of zero bits closed by a one bit, then k low bits, then a sign bit unless the value
// is zero. Returns false when the run reaches the end of the frame.
bool read_signed_rice(BitReader& gb, unsigned k, int& value) {
	const long long limit = gb.left();
	long long run = 0;
	for (;;) {
		if (run >= limit - 1) return false;
		if (gb.get(1)) break;
		++run;
	}
	int v = static_cast<int>((run << k) + gb.get(k));
	if (v && gb.get(1)) v = -v;
	value = v;
	return true;
}

struct ArithCoder {
	unsigned a = 4095;
	unsigned c = 0;
};

inline unsigned ac_get(ArithCoder& ac, BitReader& gb, unsigned p) {
	const unsigned k = (ac.a >> 8) | ((ac.a >> 7) & 1);
	const unsigned q = k * p;
	const unsigned a_q = ac.a - q;

	const unsigned e = ac.c < a_q;
	if (e) {
		ac.a = a_q;
	} else {
		ac.a = q;
		ac.c -= a_q;
	}

	if (ac.a < 2048) {
		const int n = 11 - log2u(ac.a);
		ac.a <<= n;
		ac.c = (ac.c << n) | gb.get(static_cast<unsigned>(n));
	}
	return e;
}

uint8_t reverse7(unsigned c) {
	unsigned r = 0;
	for (unsigned b = 0; b < 7; ++b)
		if (c & (1u << b)) r |= 0x40u >> b;
	return static_cast<uint8_t>(r);
}

uint8_t prob_dst_x_bit(int c) { return static_cast<uint8_t>(reverse7(static_cast<unsigned>(c) & 127) + 1); }

}  // namespace

bool FrameDecoder::configure(unsigned channels, unsigned bytes_per_channel) {
	// The standard allows DSD64, DSD128 and DSD256; bound the frame size at DSD512.
	if (channels == 0 || channels > kMaxChannels || bytes_per_channel == 0 || bytes_per_channel > 4704u * 8) {
		channels_ = bytes_per_channel_ = 0;
		return false;
	}
	channels_ = channels;
	bytes_per_channel_ = bytes_per_channel;
	return true;
}

Result FrameDecoder::decode(const uint8_t* in, size_t in_bytes, uint8_t* out) {
	const size_t total = frame_bytes();
	const auto fail = [&](Result r) {
		std::memset(out, kDsdSilence, total);
		return r;
	};
	if (channels_ == 0) return Result::Invalid;
	if (in == nullptr || in_bytes <= 1) return fail(Result::Invalid);

	const unsigned channels = channels_;
	BitReader gb(in, in_bytes);

	if (!gb.get(1)) {
		// The frame is stored without compression: one header byte, then the DSD data itself.
		gb.get(1);
		if (gb.get(6)) return fail(Result::Invalid);
		// A stored frame holds the whole frame. A shorter one is damaged (for example a compressed
		// frame whose first byte got cleared), and playing its bytes as DSD would be noise.
		if (in_bytes - 1 < total) return fail(Result::Invalid);
		std::memcpy(out, in + 1, total);
		return Result::Ok;
	}

	/* Segmentation (10.4, 10.5, 10.6) */

	if (!gb.get(1)) return fail(Result::Unsupported);   // not the same segmentation for filters and probability tables
	if (!gb.get(1)) return fail(Result::Unsupported);   // not the same segmentation for all channels
	if (!gb.get(1)) return fail(Result::Unsupported);   // more than one segment

	/* Mapping (10.7, 10.8, 10.9) */

	unsigned map_ch_to_felem[kMaxChannels] = {};
	unsigned map_ch_to_pelem[kMaxChannels] = {};

	const auto read_map = [&](Table& t, unsigned map[kMaxChannels]) {
		t.elements = 1;
		map[0] = 0;
		if (!gb.get(1)) {
			for (unsigned ch = 1; ch < channels; ++ch) {
				const unsigned bits = static_cast<unsigned>(log2u(t.elements)) + 1;
				map[ch] = gb.get(bits);
				if (map[ch] == t.elements) {
					t.elements++;
					if (t.elements >= kMaxElements) return false;
				} else if (map[ch] > t.elements) {
					return false;
				}
			}
		} else {
			std::fill(map, map + kMaxChannels, 0u);
		}
		return true;
	};

	const unsigned same_map = gb.get(1);

	if (!read_map(fsets_, map_ch_to_felem)) return fail(Result::Invalid);

	if (same_map) {
		probs_.elements = fsets_.elements;
		std::copy(map_ch_to_felem, map_ch_to_felem + kMaxChannels, map_ch_to_pelem);
	} else {
		if (!read_map(probs_, map_ch_to_pelem)) return fail(Result::Invalid);
	}

	/* Half Probability (10.10) */

	unsigned half_prob[kMaxChannels] = {};
	for (unsigned ch = 0; ch < channels; ++ch) half_prob[ch] = gb.get(1);

	// single_is_implied: a table of length one has no data in the stream; its only entry is `implied`.
	const auto read_table = [&](Table& t, const int8_t code_pred_coeff[3][3], unsigned length_bits, unsigned coeff_bits,
	                            bool is_signed, int offset, bool single_is_implied, int implied) {
		const auto read_uncoded_coeff = [&](int* dst, unsigned elements) {
			for (unsigned i = 0; i < elements; ++i)
				dst[i] = (is_signed ? gb.get_signed(coeff_bits) : static_cast<int>(gb.get(coeff_bits))) + offset;
		};
		const int lowest = is_signed ? -(1 << (coeff_bits - 1)) : offset;
		const int highest = is_signed ? (1 << (coeff_bits - 1)) - 1 : offset + (1 << coeff_bits) - 1;

		for (unsigned i = 0; i < t.elements; ++i) {
			t.length[i] = gb.get(length_bits) + 1;
			if (single_is_implied && t.length[i] == 1) {
				t.coeff[i][0] = implied;
				continue;
			}
			if (!gb.get(1)) {
				read_uncoded_coeff(t.coeff[i], t.length[i]);
			} else {
				const unsigned method = gb.get(2);
				if (method == 3) return false;
				// The first method + 1 entries are stored plainly and the rest predicted from them,
				// so the table must be longer than that.
				if (method + 1 >= t.length[i]) return false;

				read_uncoded_coeff(t.coeff[i], method + 1);

				const unsigned lsb_size = gb.get(3);
				for (unsigned j = method + 1; j < t.length[i]; ++j) {
					unsigned ux = 0;
					for (unsigned k = 0; k < method + 1; ++k)
						ux += static_cast<unsigned>(code_pred_coeff[method][k]) * static_cast<unsigned>(t.coeff[i][j - k - 1]);
					const int x = static_cast<int>(ux);
					int c;
					if (!read_signed_rice(gb, lsb_size, c)) return false;
					if (x >= 0)
						c -= (x + 4) / 8;
					else
						c += (-x + 3) / 8;
					if (c < lowest || c > highest) return false;
					t.coeff[i][j] = c;
				}
			}
		}
		return true;
	};

	/* Filter Coef Sets (10.12) */

	if (!read_table(fsets_, kFsetsCodePredCoeff, 7, 9, true, 0, false, 0)) return fail(Result::Invalid);

	/* Probability Tables (10.13) */

	if (!read_table(probs_, kProbsCodePredCoeff, 6, 7, false, 1, true, 128)) return fail(Result::Invalid);

	/* Arithmetic Coded Data (10.11) */

	if (gb.get(1)) return fail(Result::Invalid);
	ArithCoder ac;
	ac.c = gb.get(12);

	// Prediction filters as lookup tables: 16 tables of 256 entries, one per byte of prediction history.
	for (unsigned i = 0; i < fsets_.elements; ++i) {
		const int length = static_cast<int>(fsets_.length[i]);

		for (int j = 0; j < 16; ++j) {
			const int count = std::clamp(length - j * 8, 0, 8);

			for (int k = 0; k < 256; ++k) {
				int64_t v = 0;

				for (int l = 0; l < count; ++l) v += (((k >> l) & 1) * 2 - 1) * fsets_.coeff[i][j * 8 + l];
				if (static_cast<int16_t>(v) != v) return fail(Result::Invalid);
				filter_[i][j][k] = static_cast<int16_t>(v);
			}
		}
	}

	uint64_t status_lo[kMaxChannels], status_hi[kMaxChannels];
	std::fill(status_lo, status_lo + kMaxChannels, 0xAAAAAAAAAAAAAAAAull);
	std::fill(status_hi, status_hi + kMaxChannels, 0xAAAAAAAAAAAAAAAAull);
	std::memset(out, 0, total);

	ac_get(ac, gb, prob_dst_x_bit(fsets_.coeff[0][0]));   // DST_X_Bit, not used

	const unsigned samples_per_frame = bytes_per_channel_ * 8;
	for (unsigned i = 0; i < samples_per_frame; ++i) {
		uint8_t* const dsd = out + static_cast<size_t>(i >> 3) * channels;
		const unsigned shift = 7 - (i & 7);

		for (unsigned ch = 0; ch < channels; ++ch) {
			const unsigned felem = map_ch_to_felem[ch];
			const int16_t (*filter)[256] = filter_[felem];
			const uint64_t lo = status_lo[ch], hi = status_hi[ch];

#define F(x, w) filter[(x)][((w) >> (8 * ((x) & 7))) & 0xff]
			const int16_t predict = static_cast<int16_t>(
				F(0, lo) + F(1, lo) + F(2, lo) + F(3, lo) + F(4, lo) + F(5, lo) + F(6, lo) + F(7, lo) +
				F(8, hi) + F(9, hi) + F(10, hi) + F(11, hi) + F(12, hi) + F(13, hi) + F(14, hi) + F(15, hi));
#undef F

			unsigned prob;
			if (!half_prob[ch] || i >= fsets_.length[felem]) {
				const unsigned pelem = map_ch_to_pelem[ch];
				const unsigned index = static_cast<unsigned>(std::abs(static_cast<int>(predict))) >> 3;
				prob = static_cast<unsigned>(probs_.coeff[pelem][std::min(index, probs_.length[pelem] - 1)]);
			} else {
				prob = 128;
			}

			const unsigned residual = ac_get(ac, gb, prob);
			const unsigned v = ((predict < 0 ? 1u : 0u) ^ residual) & 1;
			dsd[ch] |= static_cast<uint8_t>(v << shift);

			status_hi[ch] = (hi << 1) | (lo >> 63);
			status_lo[ch] = (lo << 1) | v;
		}
	}

	return Result::Ok;
}

}  // namespace dstdec
