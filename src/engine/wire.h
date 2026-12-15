// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Numbers, text and bytes laid one after the other in a message, and read back from one that
// anybody may have sent: little-endian whatever the computer, every length checked against what
// is there, a reader that has gone wrong once (`bad()`) giving nothing but zeros from then on.
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace arietta::wire {

// Text from the other side as plain text: what is no well-formed UTF-8 becomes U+FFFD, a
// control character a space, so that no line of a file (the keys files keep names a line each)
// and no order to a terminal comes of a name or of words the other side sends.
inline std::string plain_text(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	size_t i = 0;
	while (i < s.size()) {
		const unsigned char c = (unsigned char)s[i];
		size_t n = 0;
		uint32_t cp = 0;
		if (c < 0x80) n = 1, cp = c;
		else if ((c & 0xE0) == 0xC0) n = 2, cp = c & 0x1Fu;
		else if ((c & 0xF0) == 0xE0) n = 3, cp = c & 0x0Fu;
		else if ((c & 0xF8) == 0xF0) n = 4, cp = c & 0x07u;
		bool ok = n > 0 && i + n <= s.size();
		for (size_t k = 1; ok && k < n; ++k) {
			const unsigned char d = (unsigned char)s[i + k];
			ok = (d & 0xC0) == 0x80;
			cp = (cp << 6) | (d & 0x3Fu);
		}
		ok = ok && (n == 1 || cp >= (n == 2 ? 0x80u : n == 3 ? 0x800u : 0x10000u)) && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
		if (!ok) {
			out += "\xEF\xBF\xBD";
			++i;
			continue;
		}
		if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) out += ' ';
		else out.append(s.data() + i, n);
		i += n;
	}
	return out;
}

class Writer {
public:
	void u8(uint8_t v) { out_.push_back(v); }
	void u16(uint16_t v) { put(v, 2); }
	void u32(uint32_t v) { put(v, 4); }
	void u64(uint64_t v) { put(v, 8); }
	void f64(double v) {
		uint64_t bits;
		std::memcpy(&bits, &v, 8);
		put(bits, 8);
	}
	void bytes(const void* data, size_t n) {
		const auto* p = static_cast<const uint8_t*>(data);
		out_.insert(out_.end(), p, p + n);
	}
	void text(const std::string& s) {
		u32((uint32_t)s.size());
		bytes(s.data(), s.size());
	}
	const std::vector<uint8_t>& data() const { return out_; }
	std::vector<uint8_t>& data() { return out_; }

private:
	void put(uint64_t v, int n) {
		for (int i = 0; i < n; ++i) out_.push_back((uint8_t)(v >> (8 * i)));
	}
	std::vector<uint8_t> out_;
};

class Reader {
public:
	Reader(const uint8_t* data, size_t size) : p_(data), left_(size) {}
	explicit Reader(const std::vector<uint8_t>& v) : Reader(v.data(), v.size()) {}

	uint8_t u8() { return (uint8_t)get(1); }
	uint16_t u16() { return (uint16_t)get(2); }
	uint32_t u32() { return (uint32_t)get(4); }
	uint64_t u64() { return get(8); }
	double f64() {
		const uint64_t bits = get(8);
		double v;
		std::memcpy(&v, &bits, 8);
		return v;
	}
	bool bytes(void* to, size_t n) {
		if (bad_ || n > left_) {
			bad_ = true;
			std::memset(to, 0, n);
			return false;
		}
		std::memcpy(to, p_, n);
		p_ += n;
		left_ -= n;
		return true;
	}
	// Text of at most `most` bytes (more is a fault).
	std::string text(size_t most = 1 << 16) {
		const uint32_t n = u32();
		if (bad_ || n > most || n > left_) {
			bad_ = true;
			return {};
		}
		std::string s = plain_text(std::string_view(reinterpret_cast<const char*>(p_), n));
		p_ += n;
		left_ -= n;
		// Made plain, a text may be longer than it came (each byte of no letter is three of
		// U+FFFD): cut to what is let in, at a letter's beginning, so that read again it is the same.
		if (s.size() > most) {
			size_t cut = most;
			while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) --cut;
			s.resize(cut);
		}
		return s;
	}
	// What is left, as it is (the samples of a message).
	const uint8_t* rest(size_t& n) const {
		n = bad_ ? 0 : left_;
		return p_;
	}
	size_t left() const { return bad_ ? 0 : left_; }
	bool bad() const { return bad_; }
	void spoil() { bad_ = true; }

private:
	uint64_t get(int n) {
		if (bad_ || (size_t)n > left_) {
			bad_ = true;
			return 0;
		}
		uint64_t v = 0;
		for (int i = 0; i < n; ++i) v |= (uint64_t)p_[i] << (8 * i);
		p_ += n;
		left_ -= (size_t)n;
		return v;
	}
	const uint8_t* p_;
	size_t left_;
	bool bad_ = false;
};

}  // namespace arietta::wire
