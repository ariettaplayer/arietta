// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/sha256.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace arietta {

namespace {

constexpr uint32_t kRound[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

}  // namespace

Sha256::Sha256() : h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::block(const uint8_t* b) {
	uint32_t w[64];
	for (int i = 0; i < 16; ++i) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
	for (int i = 16; i < 64; ++i) {
		const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
		const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = h_[0], b2 = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
	for (int i = 0; i < 64; ++i) {
		const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kRound[i] + w[i];
		const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b2) ^ (a & c) ^ (b2 & c));
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b2;
		b2 = a;
		a = t1 + t2;
	}
	h_[0] += a;
	h_[1] += b2;
	h_[2] += c;
	h_[3] += d;
	h_[4] += e;
	h_[5] += f;
	h_[6] += g;
	h_[7] += h;
}

void Sha256::add(const void* data, size_t bytes) {
	const auto* p = static_cast<const uint8_t*>(data);
	total_ += bytes;
	while (bytes > 0) {
		const size_t n = std::min(bytes, 64 - pending_size_);
		std::memcpy(pending_ + pending_size_, p, n);
		pending_size_ += n;
		p += n;
		bytes -= n;
		if (pending_size_ == 64) {
			block(pending_);
			pending_size_ = 0;
		}
	}
}

Digest Sha256::done() {
	const uint64_t bits = total_ * 8;
	const uint8_t one = 0x80, zero = 0;
	add(&one, 1);
	while (pending_size_ != 56) add(&zero, 1);
	uint8_t length[8];
	for (int i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
	add(length, 8);
	Digest out;
	for (int i = 0; i < 8; ++i)
		for (int j = 0; j < 4; ++j) out[(size_t)(4 * i + j)] = (uint8_t)(h_[i] >> (24 - 8 * j));
	return out;
}

Digest sha256(const void* data, size_t bytes) {
	Sha256 s;
	s.add(data, bytes);
	return s.done();
}

Digest hmac_sha256(const void* key, size_t key_bytes, const void* data, size_t bytes) {
	uint8_t k[64] = {};
	if (key_bytes > 64) {
		const Digest d = sha256(key, key_bytes);
		std::memcpy(k, d.data(), d.size());
	} else if (key_bytes > 0) {
		std::memcpy(k, key, key_bytes);
	}
	uint8_t inner_pad[64], outer_pad[64];
	for (int i = 0; i < 64; ++i) {
		inner_pad[i] = (uint8_t)(k[i] ^ 0x36);
		outer_pad[i] = (uint8_t)(k[i] ^ 0x5c);
	}
	Sha256 inner;
	inner.add(inner_pad, 64);
	inner.add(data, bytes);
	const Digest middle = inner.done();
	Sha256 outer;
	outer.add(outer_pad, 64);
	outer.add(middle.data(), middle.size());
	return outer.done();
}

bool same_digest(const Digest& a, const Digest& b) {
	uint8_t differ = 0;
	for (size_t i = 0; i < a.size(); ++i) differ |= (uint8_t)(a[i] ^ b[i]);
	return differ == 0;
}

std::string hex(const uint8_t* data, size_t bytes) {
	static const char kFigures[] = "0123456789abcdef";
	std::string s;
	s.reserve(bytes * 2);
	for (size_t i = 0; i < bytes; ++i) {
		s += kFigures[data[i] >> 4];
		s += kFigures[data[i] & 15];
	}
	return s;
}

}  // namespace arietta
