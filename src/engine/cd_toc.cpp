// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/cd_toc.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace arietta {

namespace {

// SHA-1 (FIPS 180-4), for the catalogue's disc names: nothing here depends on it being secret.
class Sha1 {
public:
	void add(const void* data, size_t n) {
		const auto* p = (const uint8_t*)data;
		for (size_t i = 0; i < n; ++i) {
			block_[used_++] = p[i];
			if (used_ == 64) {
				run();
				used_ = 0;
			}
		}
		length_ += n;
	}
	std::array<uint8_t, 20> finish() {
		const uint64_t bits = length_ * 8;
		const uint8_t one = 0x80, zero = 0;
		add(&one, 1);
		while (used_ != 56) add(&zero, 1);
		for (int i = 7; i >= 0; --i) {
			const uint8_t b = (uint8_t)(bits >> (8 * i));
			add(&b, 1);
		}
		std::array<uint8_t, 20> out{};
		for (int i = 0; i < 5; ++i)
			for (int k = 0; k < 4; ++k) out[(size_t)(4 * i + k)] = (uint8_t)(h_[i] >> (24 - 8 * k));
		return out;
	}

private:
	static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
	void run() {
		uint32_t w[80];
		for (int i = 0; i < 16; ++i) w[i] = (uint32_t)block_[4 * i] << 24 | (uint32_t)block_[4 * i + 1] << 16 | (uint32_t)block_[4 * i + 2] << 8 | block_[4 * i + 3];
		for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
		for (int i = 0; i < 80; ++i) {
			uint32_t f, k;
			if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
			else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
			else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
			else f = b ^ c ^ d, k = 0xCA62C1D6;
			const uint32_t t = rol(a, 5) + f + e + k + w[i];
			e = d, d = c, c = rol(b, 30), b = a, a = t;
		}
		h_[0] += a, h_[1] += b, h_[2] += c, h_[3] += d, h_[4] += e;
	}
	uint32_t h_[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
	uint8_t block_[64] = {};
	size_t used_ = 0;
	uint64_t length_ = 0;
};

// What the catalogue counts: the tracks up to the end of the audio, and where that ends.
struct Counted {
	int first = 0, last = 0;
	int32_t leadout = 0;
	std::vector<int32_t> starts;
};

Counted counted(const CdToc& toc) {
	Counted c;
	size_t n = toc.tracks.size();
	int32_t leadout = toc.leadout;
	// A data track after the audio is a session of its own: the audio's ends 11400 sectors before it.
	if (n >= 2 && !toc.tracks[n - 1].audio && toc.tracks[n - 2].audio) {
		leadout = toc.tracks[n - 1].start - kCdSessionGap;
		--n;
	}
	if (n == 0) return c;
	c.first = toc.tracks[0].number;
	c.last = toc.tracks[n - 1].number;
	c.leadout = leadout;
	for (size_t i = 0; i < n; ++i) c.starts.push_back(toc.tracks[i].start);
	return c;
}

}  // namespace

std::vector<CdAudioTrack> cd_audio_tracks(const CdToc& toc) {
	std::vector<CdAudioTrack> out;
	for (size_t i = 0; i < toc.tracks.size(); ++i) {
		const CdTocTrack& t = toc.tracks[i];
		if (!t.audio) continue;
		int32_t end = i + 1 < toc.tracks.size() ? toc.tracks[i + 1].start : toc.leadout;
		// Followed by data: in a session of its own (an enhanced CD), or else behind the
		// data's own pause of two seconds and a little.
		if (i + 1 < toc.tracks.size() && !toc.tracks[i + 1].audio) end = end - kCdSessionGap > t.start ? end - kCdSessionGap : end - 152;
		if (end > t.start) out.push_back({t.number, t.start, end, t.preemphasis});
	}
	return out;
}

std::string musicbrainz_disc_id(const CdToc& toc) {
	const Counted c = counted(toc);
	if (c.starts.empty()) return {};
	Sha1 sha;
	char hex[16];
	std::snprintf(hex, sizeof hex, "%02X", c.first);
	sha.add(hex, 2);
	std::snprintf(hex, sizeof hex, "%02X", c.last);
	sha.add(hex, 2);
	// A hundred places: the lead-out's first, then each track's by its number, zeros for the rest.
	std::array<int32_t, 100> places{};
	places[0] = c.leadout + kCdLeadIn;
	for (size_t i = 0; i < c.starts.size(); ++i) {
		const int number = c.first + (int)i;
		if (number >= 1 && number < 100) places[(size_t)number] = c.starts[i] + kCdLeadIn;
	}
	for (const int32_t p : places) {
		std::snprintf(hex, sizeof hex, "%08X", (unsigned)p);
		sha.add(hex, 8);
	}
	const std::array<uint8_t, 20> digest = sha.finish();
	// Base64 with the three signs that mean something in an address changed: + / = to . _ -
	static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._";
	std::string out;
	for (size_t i = 0; i < digest.size(); i += 3) {
		const uint32_t v = (uint32_t)digest[i] << 16 | (i + 1 < digest.size() ? (uint32_t)digest[i + 1] << 8 : 0) | (i + 2 < digest.size() ? digest[i + 2] : 0);
		out += letters[(v >> 18) & 63];
		out += letters[(v >> 12) & 63];
		out += i + 1 < digest.size() ? letters[(v >> 6) & 63] : '-';
		out += i + 2 < digest.size() ? letters[v & 63] : '-';
	}
	return out;
}

std::string musicbrainz_toc(const CdToc& toc) {
	const Counted c = counted(toc);
	if (c.starts.empty()) return {};
	std::string out = std::to_string(c.first) + " " + std::to_string(c.last) + " " + std::to_string(c.leadout + kCdLeadIn);
	for (const int32_t s : c.starts) out += " " + std::to_string(s + kCdLeadIn);
	return out;
}

namespace {
constexpr const char* kCdScheme = "cdda://";
}

std::string cd_path(const std::string& device, const std::string& disc_id) { return std::string(kCdScheme) + disc_id + "/" + device; }

bool is_cd_path(const std::string& path) { return path.rfind(kCdScheme, 0) == 0; }

bool parse_cd_path(const std::string& path, std::string& device, std::string& disc_id) {
	if (!is_cd_path(path)) return false;
	const std::string rest = path.substr(std::strlen(kCdScheme));
	const size_t slash = rest.find('/');
	if (slash == std::string::npos || slash + 1 >= rest.size()) return false;
	disc_id = rest.substr(0, slash);
	device = rest.substr(slash + 1);
	return true;
}

}  // namespace arietta
