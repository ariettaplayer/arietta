// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A small DST *encoder* for tests only. It makes valid DST frames out of any DSD data, so the decoder
// can be tested with material we generate ourselves instead of copyrighted recordings.
//
// It is the decoder's model run forwards: one prediction filter and one probability table per frame
// (shared by all channels, or one pair per channel), coefficients written plainly or Rice-coded, and
// the arithmetic coder of ISO/IEC 14496-3 Subpart 10. It makes no attempt to compress well.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace dst_test {

struct BitWriter {
	std::vector<uint8_t> bytes;
	unsigned used = 0;   // bits used in the last byte
	void put(unsigned value, unsigned n) {
		for (unsigned i = n; i-- > 0;) {
			if (used == 0) bytes.push_back(0);
			if ((value >> i) & 1) bytes.back() |= (uint8_t)(0x80u >> used);
			used = (used + 1) & 7;
		}
	}
};

// The arithmetic coder, encoding side. `low` is kept as a string of bits (one per element), because
// it grows by a few bits with almost every symbol and carries can run back through it.
class ArithEncoder {
public:
	ArithEncoder() : low_(12, 0) {}
	// p as in the decoder (1..128). bit = the value the decoder shall get back.
	void put(unsigned p, unsigned bit) {
		const unsigned k = (a_ >> 8) | ((a_ >> 7) & 1);
		const unsigned q = k * p;
		const unsigned a_q = a_ - q;
		if (bit) {
			a_ = a_q;
		} else {
			add(a_q);
			a_ = q;
		}
		while (a_ < 2048) {
			a_ <<= 1;
			low_.push_back(0);
		}
	}
	const std::vector<uint8_t>& bits() const { return low_; }

private:
	void add(unsigned v) {
		unsigned carry = 0;
		size_t i = low_.size();
		for (unsigned b = 0; b < 12 || carry; ++b) {
			if (i == 0) std::abort();   // cannot happen: the interval never leaves [0, 1)
			--i;
			const unsigned sum = low_[i] + (b < 12 ? (v >> b) & 1 : 0u) + carry;   // a carry can run far up
			low_[i] = (uint8_t)(sum & 1);
			carry = sum >> 1;
			if (b >= 12 && !carry) break;
		}
	}
	unsigned a_ = 4095;
	std::vector<uint8_t> low_;
};

struct FrameParams {
	unsigned channels = 2;
	unsigned bytes_per_channel = 4704;
	bool one_table_set_per_channel = false;      // otherwise all channels share filter 0 and table 0
	bool half_probability = false;               // first bits of each channel coded with p = 128
	int rice_method = -1;                        // -1: coefficients written plainly; 0..2: Rice-coded
	unsigned rice_lsb_bits = 2;
	std::vector<std::vector<int>> filters;       // per element: 1..128 coefficients in -256..255
	std::vector<std::vector<int>> probabilities; // per element: 1..64 values in 1..128 (a single value counts as 128)
};

inline int reverse7_plus1(int c) {
	unsigned r = 0;
	for (unsigned b = 0; b < 7; ++b)
		if ((unsigned)c & (1u << b)) r |= 0x40u >> b;
	return (int)r + 1;
}

// dsd: byte-interleaved channels, most significant bit first; channels * bytes_per_channel bytes.
inline std::vector<uint8_t> encode_frame(const FrameParams& fp, const uint8_t* dsd) {
	static const int fsets_pred[3][3] = {{-8}, {-16, 8}, {-9, -5, 6}};
	static const int probs_pred[3][3] = {{-8}, {-16, 8}, {-24, 24, -8}};
	const unsigned nch = fp.channels;
	const unsigned elements = fp.one_table_set_per_channel ? nch : 1;
	BitWriter w;
	w.put(1, 1);   // DST coded
	w.put(1, 1);   // same segmentation for filters and probability tables
	w.put(1, 1);   // same segmentation for all channels
	w.put(1, 1);   // end of channel segmentation: one segment
	w.put(1, 1);   // same mapping for filters and probability tables
	if (elements == 1) {
		w.put(1, 1);   // all channels use element 0
	} else {
		w.put(0, 1);
		unsigned known = 1;
		for (unsigned ch = 1; ch < nch; ++ch) {
			unsigned bits = 0;
			while ((1u << bits) <= known) ++bits;   // log2(known) + 1
			w.put(ch, bits);                        // each channel introduces the next new element
			++known;
		}
	}
	for (unsigned ch = 0; ch < nch; ++ch) w.put(fp.half_probability ? 1 : 0, 1);

	const auto put_table = [&](const std::vector<std::vector<int>>& t, const int pred[3][3], unsigned length_bits,
	                           unsigned coeff_bits, int offset, bool single_is_implied) {
		for (unsigned e = 0; e < elements; ++e) {
			const std::vector<int>& c = t[e % t.size()];
			w.put((unsigned)c.size() - 1, length_bits);
			if (single_is_implied && c.size() == 1) continue;   // nothing more is stored for such a table
			const unsigned mask = (1u << coeff_bits) - 1;
			if (fp.rice_method < 0 || c.size() <= (size_t)fp.rice_method + 1) {
				w.put(0, 1);
				for (int v : c) w.put((unsigned)(v - offset) & mask, coeff_bits);
				continue;
			}
			const unsigned method = (unsigned)fp.rice_method;
			w.put(1, 1);
			w.put(method, 2);
			for (unsigned j = 0; j <= method; ++j) w.put((unsigned)(c[j] - offset) & mask, coeff_bits);
			w.put(fp.rice_lsb_bits, 3);
			for (size_t j = method + 1; j < c.size(); ++j) {
				int x = 0;
				for (unsigned k = 0; k <= method; ++k) x += pred[method][k] * c[j - k - 1];
				const int v = x >= 0 ? c[j] + (x + 4) / 8 : c[j] - (-x + 3) / 8;
				const unsigned mag = (unsigned)std::abs(v);
				for (unsigned z = mag >> fp.rice_lsb_bits; z > 0; --z) w.put(0, 1);
				w.put(1, 1);
				w.put(mag & ((1u << fp.rice_lsb_bits) - 1), fp.rice_lsb_bits);
				if (mag) w.put(v < 0 ? 1 : 0, 1);
			}
		}
	};
	put_table(fp.filters, fsets_pred, 7, 9, 0, false);
	put_table(fp.probabilities, probs_pred, 6, 7, 1, true);
	w.put(0, 1);   // the arithmetic code starts with a zero bit

	ArithEncoder ac;
	ac.put((unsigned)reverse7_plus1(fp.filters[0][0]), 0);   // DST_X_Bit; its value is ignored by decoders

	// Prediction history per channel: bit 0 of [0] is the newest sample. Starts as 0xAA bytes.
	std::vector<uint64_t> lo(nch, 0xAAAAAAAAAAAAAAAAull), hi(nch, 0xAAAAAAAAAAAAAAAAull);
	const unsigned samples = fp.bytes_per_channel * 8;
	for (unsigned i = 0; i < samples; ++i) {
		for (unsigned ch = 0; ch < nch; ++ch) {
			const unsigned e = elements == 1 ? 0 : ch;
			const std::vector<int>& f = fp.filters[e % fp.filters.size()];
			const std::vector<int>& pt = fp.probabilities[e % fp.probabilities.size()];
			int sum = 0;
			for (size_t j = 0; j < f.size(); ++j) {
				const unsigned bit = j < 64 ? (unsigned)((lo[ch] >> j) & 1) : (unsigned)((hi[ch] >> (j - 64)) & 1);
				sum += bit ? f[j] : -f[j];
			}
			const int16_t predict = (int16_t)sum;
			unsigned p;
			if (!fp.half_probability || i >= f.size()) {
				const unsigned index = (unsigned)std::abs((int)predict) >> 3;
				// a probability table of length one always means 128, whatever the caller put in it
				p = pt.size() == 1 ? 128u : (unsigned)pt[index < pt.size() ? index : pt.size() - 1];
			} else {
				p = 128;
			}
			const unsigned v = (dsd[(size_t)(i >> 3) * nch + ch] >> (7 - (i & 7))) & 1;
			ac.put(p, v ^ (predict < 0 ? 1u : 0u));
			hi[ch] = (hi[ch] << 1) | (lo[ch] >> 63);
			lo[ch] = (lo[ch] << 1) | v;
		}
	}
	for (uint8_t b : ac.bits()) w.put(b, 1);
	return w.bytes;
}

// A frame stored without compression: one zero header byte, then the DSD data.
inline std::vector<uint8_t> stored_frame(const uint8_t* dsd, size_t bytes) {
	// Made at its size and then filled: an insert behind the one byte made GCC 16 at -O2 warn
	// of an overflow that is not there.
	std::vector<uint8_t> f(bytes + 1, 0);
	std::copy(dsd, dsd + bytes, f.begin() + 1);
	return f;
}

}  // namespace dst_test
