// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/file_signature.h"

#include "engine/file_seek.h"
#include "engine/sha256.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace arietta {

namespace {

constexpr int64_t kEnds = 64 * 1024;    // left out at either end, where tags are kept
static_assert(kSignedWhole == 3 * kEnds);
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

// What each digest begins with.
std::string heading(int kind, int64_t as_size) { return "Arietta file signature " + std::to_string(kind) + "\n" + (kind < 5 ? std::to_string(as_size) + "\n" : ""); }

class Reading {
public:
	Reading(std::FILE* f, int64_t size, int kind, int64_t as_size) : f_(f), size_(size) { digest_.add(heading(kind, as_size)); }
	void add(int64_t number) { put(std::to_string(number) + "\n"); }

	bool read(int64_t at, int64_t bytes) {
		buffer_.resize((size_t)bytes);
		return bytes > 0 && seek_to(f_, (uint64_t)at) && std::fread(buffer_.data(), 1, buffer_.size(), f_) == buffer_.size();
	}
	// Into the digest, and counted by pieces for what they say.
	bool take(int64_t at, int64_t bytes, int64_t piece = kPiece) {
		if (!(paged_ ? read_pages(at, bytes) : !parts_.empty() ? read_parts(at, bytes) : read(at, bytes))) return false;
		add(buffer_.data(), buffer_.size());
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
	void add(const uint8_t* data, size_t size) { put({(const char*)data, size}); }
	const std::vector<uint8_t>& buffer() const { return buffer_; }
	void paged(bool on) { paged_ = on; }
	// The music lies in these stretches of the file: a place is counted from the first one's beginning, through all of them.
	void in_parts(std::vector<std::pair<int64_t, int64_t>> parts) { parts_ = std::move(parts); }
	// What went into the digest behind its heading is kept: the same under another heading is one more digest, and no reading.
	void keep_what_is_taken() { keep_ = true; }
	const std::string& taken() const { return taken_; }
	bool whole() const { return whole_; }
	void all_of_it() { least_ = 1; }               // (all of the music is looked at: one piece that says something is enough)
	bool strong() const { return (whole_ && size_ > 0) || (telling_ >= least_ && telling_ * 4 >= pieces_); }
	std::string done() {
		const Digest d = digest_.done();
		return hex(d.data(), 16);
	}

private:
	void put(std::string_view data) {
		digest_.add(data.data(), data.size());
		if (keep_) taken_.append(data);
	}
	bool read_parts(int64_t at, int64_t bytes) {
		std::vector<uint8_t> all;
		for (const auto& [from, to] : parts_) {
			if (at >= to - from) {
				at -= to - from;
				continue;
			}
			const int64_t here = std::min(bytes - (int64_t)all.size(), to - from - at);
			if (!read(from + at, here)) return false;
			all.insert(all.end(), buffer_.begin(), buffer_.end());
			at = 0;
			if ((int64_t)all.size() == bytes) break;
		}
		buffer_ = std::move(all);
		return (int64_t)buffer_.size() == bytes;
	}
	// A stretch of an Ogg file without what each page's head says of its place in the file: its number and its sum change
	// for all of them when the heads in front take another page, and the stream's number is made up by whoever writes the file.
	bool read_pages(int64_t at, int64_t bytes) {
		constexpr int64_t kNumber = 14, kSum = 26;      // in a page's head: the stream's number, the page's, then its sum, to here
		const int64_t before = std::min(at, kSum - 1);  // (a head can begin in front of the stretch)
		if (!read(at - before, bytes + before)) return false;
		static constexpr uint8_t mark[] = {'O', 'g', 'g', 'S', 0};
		for (auto page = buffer_.begin(); (page = std::search(page, buffer_.end(), std::begin(mark), std::end(mark))) != buffer_.end(); ++page)
			for (int64_t i = kNumber; i < kSum && i < buffer_.end() - page; ++i) page[(std::ptrdiff_t)i] = 0;
		buffer_.erase(buffer_.begin(), buffer_.begin() + (std::ptrdiff_t)before);
		return true;
	}

	std::FILE* f_;
	int64_t size_;
	Sha256 digest_;
	std::vector<uint8_t> buffer_;
	int pieces_ = 0, telling_ = 0, least_ = 2;
	bool whole_ = false, paged_ = false, keep_ = false;
	std::vector<std::pair<int64_t, int64_t>> parts_;
	std::string taken_;
};

bool begins(const uint8_t* head, const char* mark) { return std::memcmp(head, mark, std::strlen(mark)) == 0; }

// Where a file's music lies, from its own account of itself. A picture can be most of a file, and two recordings with the
// same picture are not one: only what lies in here is looked at, and where it is not known the signature is no proof.
struct Payload {
	int64_t from = 0, to = 0;
	bool known = false, compressed = false, paged = false;
	bool several = false;              // of an MP4 file: this is the largest of several pieces of music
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
		// (Several mdat: the largest. The kinds before the fifth look at that one alone.)
		if (here && size > 0 && out.known) out.several = true;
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

// All of the music in an MP4 file: one written in fragments (a stream that was kept, a recording that could be cut off at any moment)
// has a piece of it every second or so. False where not all of them were found.
bool find_fragments(Reading& r, int64_t at, int64_t end, std::vector<std::pair<int64_t, int64_t>>& out) {
	for (int looked = 0; at + 8 <= end; ++looked) {
		if (looked == 20000 || !r.read(at, 8)) return false;
		const bool here = std::memcmp(r.buffer().data() + 4, "mdat", 4) == 0;
		int64_t size = number(r.buffer().data(), 4, true), head = 8;
		if (size == 1) {
			if (at + 16 > end || !r.read(at + 8, 8)) return false;
			size = number(r.buffer().data(), 8, true);
			head = 16;
		} else if (size == 0) size = end - at;
		if (size < head) return false;
		const int64_t next = size > end - at ? end : at + size;
		if (here && next > at + head) out.emplace_back(at + head, next);
		at = next;
	}
	return !out.empty();
}

// In which form the samples are: channels, rate and bits, as the file's own words for them.
void add_form(Reading& r, int64_t at, int64_t end, const char* name, bool big, int64_t bytes) {
	Payload form;
	if (!find_chunk(r, at, end, name, big, form) || form.to - form.from < bytes || !r.read(form.from, bytes)) return;
	const std::vector<uint8_t> is = r.buffer();
	r.add(is.data(), is.size());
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

// The chunk of a DSDIFF file that holds its music: eight bytes each for a chunk's size, the largest first.
bool find_dsdiff(Reading& r, int64_t at, int64_t end, Payload& out) {
	for (int looked = 0; looked < 200 && at + 12 <= end; ++looked) {
		if (!r.read(at, 12)) return false;
		const uint8_t* const h = r.buffer().data();
		const int64_t bytes = number(h + 4, 8, true);
		if (bytes < 0) return false;
		if (begins(h, "PROP") && bytes > 4) {
			// (Its form: the rate and the channels, among what else is said of the sound.)
			for (int64_t in = at + 16, last = std::min(end, at + 12 + bytes); in + 12 <= last;) {
				if (!r.read(in, 12)) return false;
				const std::vector<uint8_t> chunk = r.buffer();
				const int64_t here = number(chunk.data() + 4, 8, true);
				if (here < 0 || here > last - in - 12) break;
				if ((begins(chunk.data(), "FS  ") || begins(chunk.data(), "CHNL")) && here > 0 && here <= 1024) {
					if (!r.read(in + 12, here)) return false;
					const std::vector<uint8_t> is = r.buffer();
					r.add(is.data(), is.size());
				}
				in += 12 + here + (here & 1);
			}
			at += 12 + bytes + (bytes & 1);
			continue;
		}
		if (begins(h, "DSD ") || begins(h, "DST ")) {
			out = {at + 12, std::min(end, at + 12 + bytes), true, begins(h, "DST ")};
			return out.to > out.from;
		}
		if (bytes > end - at - 12) return false;
		at += 12 + bytes + (bytes & 1);
	}
	return false;
}

// Behind the heads of an Ogg file, a page that ends no sound and has none before it: where a later one begins.
bool find_ogg(Reading& r, int64_t at, int64_t end, Payload& out) {
	for (int looked = 0; looked < 4000 && at + 28 <= end; ++looked) {
		if (!r.read(at, std::min<int64_t>(27 + 255, end - at))) return false;
		const uint8_t* const h = r.buffer().data();
		if (!begins(h, "OggS") || h[4] != 0) return false;
		bool sounds = false, none = true;                  // (a page that ends nothing says -1)
		for (int i = 6; i < 14; ++i) sounds = sounds || h[i] != 0, none = none && h[i] == 0xff;
		if (sounds && !none) {
			out = {at, end, true, true, true};
			return true;
		}
		int64_t bytes = 27 + h[26];
		if ((size_t)bytes > r.buffer().size()) return false;
		for (int i = 0; i < h[26]; ++i) bytes += h[27 + i];
		at += bytes;
	}
	return false;
}

// The data object of an ASF file, which follows its header.
bool find_asf(Reading& r, int64_t at, int64_t end, const uint8_t* h, Payload& out) {
	const int64_t header = number(h + 16, 8, false);
	if (header < 30 || header > end - at - 50 || !r.read(at + header, 24) || !begins(r.buffer().data(), "\x36\x26\xb2\x75")) return false;
	const int64_t bytes = number(r.buffer().data() + 16, 8, false), from = at + header;
	out = {from + 50, bytes > 50 && bytes <= end - from ? from + bytes : end, true, true};
	return true;
}

// Where the music lies, for the fifth kind: also where the fourth did not know it.
Payload music_of(Reading& r, int64_t size, int64_t at, const std::vector<uint8_t>& head) {
	const uint8_t* const h = head.data();
	Payload p;
	if (begins(h, "OggS")) return find_ogg(r, at, size, p) ? p : payload(r, size, at, head);
	if (begins(h, "\x30\x26\xb2\x75")) return find_asf(r, at, size, h, p) ? p : payload(r, size, at, head);
	if (begins(h, "FRM8")) return find_dsdiff(r, at + 16, size, p) ? p : payload(r, size, at, head);
	if (begins(h, "MPCK") || begins(h, "MP+") || begins(h, "OFR ")) {
		p = {at, without_tail(r, size), false, true};
		p.known = p.to > p.from;
		return p;
	}
	if (begins(h, "RF64") && begins(h + 8, "WAVE") && begins(h + 12, "ds64")) {
		// (The sizes that four bytes cannot say are in the chunk in front.)
		if (!find_chunk(r, at + 12, size, "data", false, p)) return payload(r, size, at, head);
		const int64_t bytes = number(h + 28, 8, false);
		if (bytes > 0) p.to = bytes < size - p.from ? p.from + bytes : size;
		return p;
	}
	return payload(r, size, at, head);
}

// The file's first 64 bytes, or those behind an ID3 tag (some put one before a FLAC file as well), which is `at` bytes.
bool head_of(Reading& r, int64_t size, int64_t& at, std::vector<uint8_t>& head) {
	constexpr int64_t kHead = 64;
	at = 0;
	if (size < kHead) {
		head.clear();
		return true;
	}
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

// A FLAC file's own checksum, where it has one.
bool own_checksum(Reading& r, const std::vector<uint8_t>& head, bool& sure) {
	if (!begins(head.data(), "fLaC") || (head[4] & 0x7f) != 0) return false;
	// STREAMINFO: block sizes (4), least and largest frame (3 and 3), rate, channels, bits and samples (8), MD5 (16).
	const uint8_t* info = head.data() + 8;
	const int largest = info[7] << 16 | info[8] << 8 | info[9];
	if (largest <= 0 || std::all_of(info + 18, info + 34, [](uint8_t b) { return b == 0; })) return false;
	r.add(info + 10, 24);
	sure = largest > 64;                            // (digital silence is a dozen bytes a frame)
	return true;
}

// Three places of compressed music, or all of it.
bool take_places(Reading& r, int64_t from, int64_t to, int64_t shift = 0) {
	if (to - from <= 8 * kPlace) return r.take(from + shift, to - from);
	for (int i = 1; i <= 3; ++i)
		if (!r.take(from + (to - from) * i / 4 - kPlace / 2 + shift, kPlace, kPlace)) return false;
	return true;
}

// The fourth kind. False where the file cannot be read. `sure`: its own checksum is in it; `known`: what was looked at is music.
// `as_size`: of a file of this size with this music.
bool fourth(Reading& r, int64_t size, int64_t as_size, bool& sure, bool& known, bool& certain) {
	known = true;
	if (as_size < 3 * kEnds || size < 3 * kEnds) {
		certain = false;                               // (its tags are in it)
		return as_size == size && r.take_spread();
	}
	int64_t at = 0;
	std::vector<uint8_t> head;
	if (!head_of(r, size, at, head)) return false;
	if (own_checksum(r, head, sure)) return true;
	const Payload p = payload(r, size, at, head);
	known = (p.known && !p.several) || size >= kNoPicture;
	// (Not known where: away from the ends, where tags are kept.)
	const int64_t from = p.known ? p.from : std::max(p.from, kEnds), to = p.known ? p.to : as_size - kEnds;
	if (to <= from) {
		known = false;
		return as_size == size && r.take_spread();
	}
	if (p.known) return p.compressed ? take_places(r, from, to) : r.take_pieces(from, to);
	// In Ogg and ASF the tags lie in front, and what lies behind them has moved by as much as they have grown.
	const bool front = at == 0 && (begins(head.data(), "OggS") || begins(head.data(), "\x30\x26\xb2\x75"));
	if (as_size != size && !front) return false;
	const int64_t shift = size - as_size;
	certain = shift == 0;
	if (front) {
		const Payload music = music_of(r, size, at, head);
		const int64_t first = to - from <= 8 * kPlace ? from : from + (to - from) / 4 - kPlace / 2;
		if (music.known && first + shift >= music.from && first + shift >= 0) known = true;
		else if (as_size != size) return false;
	}
	return p.compressed ? take_places(r, from, to, shift) : r.take_pieces(from, to);
}

// The fifth: of the music alone, where the file says where it is.
bool fifth(Reading& r, int64_t size, bool& sure, bool& known) {
	int64_t at = 0;
	std::vector<uint8_t> head;
	if (!head_of(r, size, at, head)) return false;
	known = true;
	Payload p{0, size, false, false};
	if (!head.empty()) {
		if (own_checksum(r, head, sure)) return true;
		p = music_of(r, size, at, head);
		const uint8_t* const h = head.data();
		if (p.several) {
			std::vector<std::pair<int64_t, int64_t>> all;
			if (find_fragments(r, at, size, all)) {
				p.from = p.to = 0;
				for (const auto& [from, to] : all) p.to += to - from;
				r.in_parts(std::move(all));
			} else p.known = false;                    // (not all of it: the file's size and places all over it, which prove nothing)
		} else if (begins(h, "RIFF") || begins(h, "RF64")) add_form(r, at + 12, size, "fmt ", false, 16);
		else if (begins(h, "FORM")) add_form(r, at + 12, size, "COMM", true, 18);
		else if (begins(h, "DSD ")) r.add(h + 48, 16);         // (kind of channels, how many, rate, bits)
	}
	if (p.known && p.to > p.from) {
		r.add(p.to - p.from);
		r.paged(p.paged);
		if (p.to - p.from <= (p.compressed ? 8 * kPlace : 4 * kPieces * kPiece)) r.all_of_it();
		return p.compressed ? take_places(r, p.from, p.to) : r.take_pieces(p.from, p.to);
	}
	r.add(size);
	if (size < 3 * kEnds) return r.take_spread();
	known = size >= kNoPicture;
	const int64_t from = std::max(p.from, kEnds), to = size - kEnds;
	if (to <= from) {
		known = false;
		return r.take_spread();
	}
	return p.compressed ? take_places(r, from, to) : r.take_pieces(from, to);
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

namespace {

class Opened {
public:
	explicit Opened(const std::string& path) : file(std::fopen(path.c_str(), "rb")) {
		if (!file) return;
		// No more than is asked for: a disk otherwise reads on for up to a megabyte at each place.
		std::setvbuf(file, nullptr, _IONBF, 0);
#ifdef POSIX_FADV_RANDOM
		posix_fadvise(fileno(file), 0, 0, POSIX_FADV_RANDOM);
#endif
		size = size_of(file);
	}
	~Opened() {
		if (file) std::fclose(file);
	}
	Opened(const Opened&) = delete;
	Opened& operator=(const Opened&) = delete;
	std::FILE* const file;
	int64_t size = -1;
};

}  // namespace

std::vector<FileSignature> sign_file_as(const std::string& path, const std::vector<int64_t>& sizes) {
	std::vector<FileSignature> out(sizes.size());
	const Opened opened(path);
	if (opened.size < 0) return out;
	// (What is taken of a file of more than that is the same whatever its size, but for Ogg and ASF, where that says at which places.)
	std::string taken;
	bool have = false, strong = false, again = false;
	for (size_t i = 0; i < sizes.size(); ++i) {
		if (have && sizes[i] >= 3 * kEnds) {
			Sha256 digest;
			digest.add(heading(4, sizes[i]) + taken);
			const Digest d = digest.done();
			out[i] = {"s4:" + hex(d.data(), 16), strong, true};
			continue;
		}
		Reading r(opened.file, opened.size, 4, sizes[i]);
		r.keep_what_is_taken();
		bool sure = false, known = false, certain = true;
		if (!fourth(r, opened.size, sizes[i], sure, known, certain)) continue;
		strong = sure || (known && r.strong());
		if (!again) {
			int64_t at = 0;
			std::vector<uint8_t> head;
			again = true;
			have = opened.size >= 3 * kEnds && sizes[i] >= 3 * kEnds && head_of(r, opened.size, at, head) && (sure || payload(r, opened.size, at, head).known);
			if (have) taken = r.taken();
		}
		out[i] = {"s4:" + r.done(), strong, certain};
	}
	return out;
}

namespace {

FileSignature sign(std::FILE* f, int64_t size, int kind, int64_t as_size) {
	if (size < 0) return {};
	if (as_size < 0) as_size = size;
	if (as_size != size && kind != 4) return {};
	const std::string mark = "s" + std::to_string(kind) + ":";
	if (kind == 2 || kind == 3) {
		Reading r(f, size, kind, size);
		bool done = false;
		if (!third(r, size, kind, done)) return {};
		if (done) return {mark + r.done(), false};
		Reading spread(f, size, 1, size);
		if (!spread.take_spread()) return {};
		return {mark + spread.done(), false};
	}
	Reading r(f, size, kind, as_size);
	bool sure = false, known = false, certain = true;
	if (!(kind == 1 ? r.take_spread() : kind == 4 ? fourth(r, size, as_size, sure, known, certain) : fifth(r, size, sure, known))) return {};
	if (kind == 1) {
		known = mostly_music(r, size);
		certain = !r.whole();
	}
	const bool strong = sure || (known && r.strong());
	return {mark + r.done() + (kind == 5 && !strong ? "?" : ""), strong, certain};
}

}  // namespace

FileSignature sign_file(const std::string& path, int kind, int64_t as_size) {
	const Opened opened(path);
	return sign(opened.file, opened.size, kind, as_size);
}

std::string signature_of_beginning(const std::string& path, int64_t size, int kind) {
	const Opened opened(path);
	return opened.size < size ? std::string() : sign(opened.file, size, kind, size).text;
}

int64_t take_signed_size(std::string& signature) {
	const size_t at = signature.find('@');
	if (at == std::string::npos) return -1;
	int64_t size = -1;
	std::from_chars(signature.data() + at + 1, signature.data() + signature.size(), size);
	signature.resize(at);
	return size;
}

std::string file_signature(const std::string& path, int kind) { return sign_file(path, kind).text; }

}  // namespace arietta
