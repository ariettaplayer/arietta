// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// SHA-256 (FIPS 180-4) and HMAC-SHA-256 (RFC 2104), for proving the knowledge of a key without
// sending it (endpoint_protocol.h). Our own, so that the endpoint needs no library for it.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace arietta {

using Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
	Sha256();
	void add(const void* data, size_t bytes);
	void add(const std::string& s) { add(s.data(), s.size()); }
	Digest done();                     // the digest; the object is used up

private:
	void block(const uint8_t* b);
	uint32_t h_[8];
	uint8_t pending_[64];
	size_t pending_size_ = 0;
	uint64_t total_ = 0;
};

Digest sha256(const void* data, size_t bytes);
Digest hmac_sha256(const void* key, size_t key_bytes, const void* data, size_t bytes);
// Whether two digests are the same, in a time that does not depend on where they differ.
bool same_digest(const Digest& a, const Digest& b);
std::string hex(const uint8_t* data, size_t bytes);

}  // namespace arietta
