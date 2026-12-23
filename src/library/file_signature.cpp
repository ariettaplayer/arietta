// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/file_signature.h"

#include "engine/file_seek.h"
#include "engine/sha256.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace arietta {

namespace {

constexpr int64_t kEnds = 64 * 1024;    // left out at either end, where tags are kept
constexpr int64_t kPiece = 4096;
constexpr int64_t kNoPicture = 64 * 1024 * 1024;   // no picture is most of a file of this size (disc images, DSDIFF)
constexpr int kPieces = 16;
constexpr int64_t kPlace = 16 * 1024;   // of a compressed file, at each of three places
constexpr int64_t kMiddle = 64 * 1024;  // of the second and third kind

int64_t size_of(std::FILE* f) {
#ifdef _WIN32
	if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
	return _ftelli64(f);
#else
	if (fseeko(f, 0, SEEK_END) != 0) return -1;
	return ftello(f);
#endif
}

// More than silence, which is the same byte all through (16-bit silence, DSD's) or a few different ones.
bool says_something(const uint8_t* data, size_t size) {
	bool seen[256] = {};
	int different = 0;
	for (size_t i = 0; i < size; ++i)
		if (!seen[data[i]]) {
			seen[data[i]] = true;
			if (++different > 16) return true;
		}
	return false;
}

class Reading {
public:
	Reading(std::FILE* f, int64_t size, int kind) : f_(f), size_(size) { digest_.add("Arietta file signature " + std::to_string(kind) + "\n" + std::to_string(size) + "\n"); }

	bool read(int64_t at, int64_t bytes) {
		buffer_.resize((size_t)bytes);
		return bytes > 0 && seek_to(f_, (uint64_t)at) && std::fread(buffer_.data(), 1, buffer_.size(), f_) == buffer_.size();
	}
	// Into the digest, and counted by pieces for what they say.
	bool take(int64_t at, int64_t bytes, int64_t piece = kPiece) {
		if (!read(at, bytes)) return false;
		digest_.add((const char*)buffer_.data(), buffer_.size());
		for (size_t i = 0; i < buffer_.size(); i += (size_t)piece) {
			++pieces_;
			telling_ += says_something(buffer_.data() + i, std::min((size_t)piece, buffer_.size() - i));
		}
		return true;
	}
	// Sixteen pieces of a stretch, or all of it.
	bool take_pieces(int64_t from, int64_t to) {
		if (to - from <= 4 * kPieces * kPiece) return take(from, to - from);
		for (int i = 0; i < kPieces; ++i)
			if (!take(from + (to - from - kPiece) * i / (kPieces - 1), kPiece)) return false;
		return true;
	}
	// All of the file, or sixteen pieces of it: the first kind.
	bool take_spread() {
		if (size_ < 3 * kEnds) {
			whole_ = true;
			return size_ == 0 || take(0, size_);
		}
		return take_pieces(kEnds, size_ - kEnds);
	}
	void add(const uint8_t* data, size_t size) { digest_.add((const char*)data, size); }
	const std::vector<uint8_t>& buffer() const { return buffer_; }
	bool strong() const { return (whole_ && size_ > 0) || (telling_ >= 2 && telling_ * 4 >= pieces_); }
	std::string done() {
		const Digest d = digest_.done();
		return hex(d.data(), 16);
	}

private:
	std::FILE* f_;
	int64_t size_;
	Sha256 digest_;
	std::vector<uint8_t> buffer_;
	int pieces_ = 0, telling_ = 0;
	bool whole_ = false;
};

bool begins(const uint8_t* head, const char* mark) { return std::memcmp(head, mark, std::strlen(mark)) == 0; }

// Where a file's music lies, from its own account of itself. A picture can be most of a file, and two recordings with the
// same picture are not one: only what lies in here is looked at, and where it is not known the signature is no proof.
struct Payload {
	int64_t from = 0, to = 0;
	bool known = false, compressed = false;
};

int64_t number(const uint8_t* at, int bytes, bool big) {
	uint64_t n = 0;
	for (int i = 0; i < bytes; ++i) n = n << 8 | at[big ? i : bytes - 1 - i];
	return n > (uint64_t)INT64_MAX / 4 ? -1 : (int64_t)n;
}

// The chunk or atom of that name (its data) in a row of them; `head` bytes each before the data.
bool find_chunk(Reading& r, int64_t at, int64_t end, const char* name, bool big, Payload& out) {
	for (int looked = 0; looked < 200 && at + 8 <= end; ++looked) {
		if (!r.read(at, 8)) return false;
		const bool atom = std::strcmp(name, "mdat") == 0;
		int64_t size = number(r.buffer().data() + (atom ? 0 : 4), 4, big), head = 8;
		const bool here = std::memcmp(r.buffer().data() + (atom ? 4 : 0), name, 4) == 0;
		if (atom) {
			if (size == 1) {
				if (at + 16 > end || !r.read(at + 8, 8)) return false;
				size = number(r.buffer().data(), 8, true);
				head = 16;
			} else if (size == 0) size = end - at;
			size -= head;
		}
		if (size < 0) return false;
		// (Several mdat: the largest.)
		if (here && std::min(size, end - at - head) > out.to - out.from) {
			out.from = at + head;
			out.to = std::min(end, out.from + size);
			out.known = true;
		}
		if (here && !atom) return true;
		if (size > end - at - head) break;
		at += head + size + (atom ? 0 : size & 1);
	}
	return out.known;
}

// Without the tags at its end (ID3v1, APEv2: pictures are kept there).
int64_t without_tail(Reading& r, int64_t size) {
	int64_t to = size;
	if (to >= 128 && r.read(to - 128, 128) && begins(r.buffer().data(), "TAG")) to -= 128;
	if (to >= 32 && r.read(to - 32, 32) && begins(r.buffer().data(), "APETAGEX")) {
		const int64_t tag = number(r.buffer().data() + 12, 4, false) + ((r.buffer()[23] & 0x80) ? 32 : 0);
		if (tag > 0 && tag < to) to -= tag;
	}
	return to;
}

// `at`: behind an ID3 tag; `head`: 64 bytes from there.
Payload payload(Reading& r, int64_t size, int64_t at, const std::vector<uint8_t>& head) {
	const uint8_t* const h = head.data();
	Payload p{at, size, false, true};
	if (begins(h, "fLaC")) {
		int64_t block = at + 4;
		for (int looked = 0; looked < 200; ++looked) {
			if (block + 4 > size || !r.read(block, 4)) return p;
			const bool last = r.buffer()[0] & 0x80;
			block += 4 + number(r.buffer().data() + 1, 3, true);
			if (!last) continue;
			p.from = block;
			p.to = size;
			p.known = block < size;
			return p;
		}
	} else if (begins(h + 4, "ftyp")) {
		Payload m{0, 0, false, true};
		if (find_chunk(r, at, size, "mdat", true, m)) return m;
	} else if ((h[0] == 0xff && (h[1] & 0xe0) == 0xe0) || begins(h, "wvpk") || begins(h, "MAC ") || begins(h, "TTA") || begins(h, "tBaK")) {
		p.to = without_tail(r, size);
		p.known = p.to > p.from;
	} else if ((begins(h, "RIFF") && begins(h + 8, "WAVE")) || (begins(h, "FORM") && begins(h + 8, "AIF"))) {
		Payload m;
		if (find_chunk(r, at + 12, size, begins(h, "RIFF") ? "data" : "SSND", begins(h, "FORM"), m)) return m;
		p.compressed = false;
	} else if (begins(h, "DSD ")) {
		// Its tag lies behind the music, at the place its head names.
		const int64_t tag = number(h + 20, 8, false);
		p = {92, tag > 92 && tag <= size ? tag : size, true, false};
	} else p.compressed = begins(h, "OggS") || begins(h, "\x30\x26\xb2\x75") || begins(h, "\x1a\x45\xdf\xa3") || at > 0;
	return p;
}

// The file's first 64 bytes, or those behind an ID3 tag (some put one before a FLAC file as well), which is `at` bytes.
bool head_of(Reading& r, int64_t size, int64_t& at, std::vector<uint8_t>& head) {
	constexpr int64_t kHead = 64;
	at = 0;
	if (!r.read(0, kHead)) return false;
	head = r.buffer();
	if (!begins(head.data(), "ID3")) return true;
	const int64_t tag = 10 + ((int64_t)(head[6] & 0x7f) << 21 | (head[7] & 0x7f) << 14 | (head[8] & 0x7f) << 7 | (head[9] & 0x7f)) + ((head[5] & 0x10) ? 10 : 0);
	if (tag + kHead > size) return true;               // (no such tag fits in this file)
	if (!r.read(tag, kHead)) return false;
	at = tag;
	head = r.buffer();
	return true;
}

// The first kind looked at places all over the file, whatever it is: they are the music's where that is most of it.
bool mostly_music(Reading& r, int64_t size) {
	int64_t at = 0;
	std::vector<uint8_t> head;
	if (size < 3 * kEnds || size >= kNoPicture) return true;
	if (!head_of(r, size, at, head)) return false;
	const Payload p = payload(r, size, at, head);
	return p.known && (p.to - p.from) * 2 >= size;
}

// The fourth kind. False where the file cannot be read. `sure`: its own checksum is in it; `known`: what was looked at is music.
bool fourth(Reading& r, int64_t size, bool& sure, bool& known) {
	known = true;
	if (size < 3 * kEnds) return r.take_spread();
	int64_t at = 0;
	std::vector<uint8_t> head;
	if (!head_of(r, size, at, head)) return false;
	if (begins(head.data(), "fLaC") && (head[4] & 0x7f) == 0) {
		// STREAMINFO: block sizes (4), least and largest frame (3 and 3), rate, channels, bits and samples (8), MD5 (16).
		const uint8_t* info = head.data() + 8;
		const int largest = info[7] << 16 | info[8] << 8 | info[9];
		if (largest > 0 && std::any_of(info + 18, info + 34, [](uint8_t b) { return b != 0; })) {
			r.add(info + 10, 24);
			sure = largest > 64;                            // (digital silence is a dozen bytes a frame)
			return true;
		}
	}
	const Payload p = payload(r, size, at, head);
	known = p.known || size >= kNoPicture;
	// (Not known where: away from the ends, where tags are kept.)
	const int64_t from = p.known ? p.from : std::max(p.from, kEnds), to = p.known ? p.to : size - kEnds;
	if (to <= from) {
		known = false;
		return r.take_spread();
	}
	if (!p.compressed) return r.take_pieces(from, to);
	if (to - from <= 8 * kPlace) return r.take(from, to - from);
	for (int i = 1; i <= 3; ++i)
		if (!r.take(from + (to - from) * i / 4 - kPlace / 2, kPlace, kPlace)) return false;
	return true;
}

// The third kind, and the second (its middle alone). They say nothing for certain, so `strong` never comes of them.
bool third(Reading& r, int64_t size, int kind, bool& done) {
	done = false;
	if (kind == 3 && size < 3 * kEnds) return true;
	const int64_t bytes = std::min(size, kMiddle);
	if (!r.read((size - bytes) / 2, bytes)) return false;
	if (!says_something(r.buffer().data(), r.buffer().size())) return true;   // silence: as the first kind
	r.add(r.buffer().data(), r.buffer().size());
	if (kind == 3) {
		if (!r.read(kEnds, bytes)) return false;
		r.add(r.buffer().data(), r.buffer().size());
	}
	done = true;
	return true;
}

}  // namespace

FileSignature sign_file(const std::string& path, int kind) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return {};
	struct Closer {
		std::FILE* f;
		~Closer() { std::fclose(f); }
	} closer{f};
	// No more than is asked for: a disk otherwise reads on for up to a megabyte at each place.
	std::setvbuf(f, nullptr, _IONBF, 0);
#ifdef POSIX_FADV_RANDOM
	posix_fadvise(fileno(f), 0, 0, POSIX_FADV_RANDOM);
#endif
	const int64_t size = size_of(f);
	if (size < 0) return {};
	const std::string mark = "s" + std::to_string(kind) + ":";
	if (kind == 2 || kind == 3) {
		Reading r(f, size, kind);
		bool done = false;
		if (!third(r, size, kind, done)) return {};
		if (done) return {mark + r.done(), false};
		Reading spread(f, size, 1);
		if (!spread.take_spread()) return {};
		return {mark + spread.done(), false};
	}
	Reading r(f, size, kind);
	bool sure = false, known = false;
	if (!(kind == 1 ? r.take_spread() : fourth(r, size, sure, known))) return {};
	if (kind == 1) known = mostly_music(r, size);
	return {mark + r.done(), sure || (known && r.strong())};
}

std::string file_signature(const std::string& path, int kind) { return sign_file(path, kind).text; }

}  // namespace arietta
