// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/tag_texts.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string_view>
#include <utility>

#include <id3v1genres.h>

#include "engine/file_seek.h"
#include "engine/text_in.h"
#include "library/flac_tags.h"

namespace arietta {

namespace {

constexpr uint64_t kMostTag = 512ull << 20;      // more than any real tag has; a bound for what is read into memory
constexpr uint64_t kMostBeforeTag = 1ull << 20;  // of a file that begins with neither a tag nor music
constexpr size_t kMostChunks = 100000;           // of a file: so many small ones are no music

struct Broken {
	const char* why;
};

struct Closer {
	void operator()(std::FILE* f) const {
		if (f) std::fclose(f);
	}
};

// The file, read piece by piece at places the file itself names: none of them is believed.
class Pieces {
public:
	explicit Pieces(const std::string& path) : f_(std::fopen(path.c_str(), "rb")) {
		if (!f_) throw Broken{"the file cannot be opened"};
		if (std::fseek(f_.get(), 0, SEEK_END) != 0) throw Broken{"the file cannot be read"};
#ifdef _WIN32
		size_ = (uint64_t)_ftelli64(f_.get());
#else
		size_ = (uint64_t)ftello(f_.get());
#endif
	}
	uint64_t size() const { return size_; }
	// As many of the bytes as there are.
	std::string at(uint64_t place, uint64_t bytes) const {
		if (place >= size_) return {};
		bytes = std::min(bytes, size_ - place);
		if (bytes > kMostTag) throw Broken{"its tags are too large to be looked at"};
		std::string out((size_t)bytes, '\0');
		if (!seek_to(f_.get(), place)) throw Broken{"the file cannot be read"};
		if (std::fread(out.data(), 1, out.size(), f_.get()) != out.size()) throw Broken{"the file cannot be read"};
		return out;
	}

private:
	std::unique_ptr<std::FILE, Closer> f_;
	uint64_t size_ = 0;
};

uint64_t number(std::string_view b, size_t at, size_t bytes, bool low_first) {
	uint64_t v = 0;
	for (size_t i = 0; i < bytes; ++i) v = v << 8 | (uint8_t)b[at + (low_first ? bytes - 1 - i : i)];
	return v;
}
uint32_t seven_bits(std::string_view b, size_t at) {
	uint32_t v = 0;
	for (size_t i = 0; i < 4; ++i) v = v << 7 | ((uint8_t)b[at + i] & 0x7Fu);
	return v;
}

std::string capitals(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

void put_letter(std::string& out, uint32_t c) {
	if (c < 0x80) out += (char)c;
	else if (c < 0x800) out += {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 0x3F))};
	else if (c < 0x10000) out += {(char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 0x3F)), (char)(0x80 | (c & 0x3F))};
	else out += {(char)(0xF0 | c >> 18), (char)(0x80 | (c >> 12 & 0x3F)), (char)(0x80 | (c >> 6 & 0x3F)), (char)(0x80 | (c & 0x3F))};
}

using Out = std::vector<TagText>;

void add(Out& out, const char* tag, std::string name, std::string text, bool readable) {
	if (!text.empty()) out.push_back({tag, std::move(name), std::move(text), readable});
}
void add_utf8(Out& out, const char* tag, const std::string& name, std::string_view bytes) {
	add(out, tag, name, std::string(bytes), valid_utf8(bytes));
}
// Values divided by zero bytes.
void add_utf8_values(Out& out, const char* tag, const std::string& name, std::string_view bytes) {
	for (size_t from = 0; from <= bytes.size();) {
		const size_t end = std::min(bytes.find('\0', from), bytes.size());
		add_utf8(out, tag, name, bytes.substr(from, end - from));
		from = end + 1;
	}
}

// --- The INFO list of a WAV file ------------------------------------------------------------------

void read_info(std::string_view list, Out& out) {
	for (size_t at = 0; at + 8 <= list.size();) {
		const uint64_t size = std::min<uint64_t>(number(list, at + 4, 4, true), list.size() - at - 8);
		const std::string_view value = list.substr(at + 8, (size_t)size);
		add_utf8(out, "INFO", std::string(list.substr(at, 4)), value.substr(0, value.find('\0')));
		at += 8 + (size_t)size + ((size & 1) ? 1 : 0);
	}
}

// --- ID3v2 ----------------------------------------------------------------------------------------

std::string without_stuffing(std::string_view b) {               // FF 00 stands for FF ("unsynchronisation")
	std::string out;
	out.reserve(b.size());
	for (size_t i = 0; i < b.size(); ++i) {
		out += b[i];
		if ((uint8_t)b[i] == 0xFF && i + 1 < b.size() && b[i + 1] == 0) ++i;
	}
	return out;
}

struct Said {
	std::string text;
	bool readable = true;
};

// A frame's texts, divided by zeros, in the letters its first byte names (0: Latin-1, 1: UTF-16 with a
// mark in front of each, 2: UTF-16 without, the high byte first, 3: UTF-8). `most`: the last has the rest.
std::vector<Said> texts_of(uint8_t letters, std::string_view b, size_t most = SIZE_MAX) {
	std::vector<Said> out;
	const bool wide = letters == 1 || letters == 2;
	bool first_marked = false, first_low = false;
	for (size_t from = 0; from < b.size();) {
		size_t end = b.size(), next = b.size();
		if (out.size() + 1 < most) {
			for (size_t i = from; i + (wide ? 2 : 1) <= b.size(); i += wide ? 2 : 1)
				if (b[i] == 0 && (!wide || b[i + 1] == 0)) {
					end = i, next = i + (wide ? 2 : 1);
					break;
				}
		}
		std::string_view one = b.substr(from, end - from);
		from = next;
		Said said;
		if (!wide) {
			while (!one.empty() && one.back() == 0) one.remove_suffix(1);
			if (letters == 3) {
				said.text = std::string(one);
				said.readable = valid_utf8(one);
			} else {
				for (const char c : one) put_letter(said.text, (uint8_t)c);
			}
			out.push_back(std::move(said));
			continue;
		}
		while (one.size() >= 2 && one[one.size() - 1] == 0 && one[one.size() - 2] == 0) one.remove_suffix(2);
		bool low = false;
		std::string_view units = one;
		if (letters == 1 && !one.empty()) {
			const bool low_mark = one.starts_with("\xFF\xFE"), high_mark = one.starts_with("\xFE\xFF");
			if (low_mark || high_mark) {
				low = low_mark;
				units.remove_prefix(2);
				if (out.empty()) first_marked = true, first_low = low;
			} else if (first_marked) {
				low = first_low;                                    // as the first one says
			} else {
				out.push_back({std::string(one), false});
				continue;
			}
		}
		for (size_t i = 0; i + 2 <= units.size(); i += 2) {
			uint32_t c = (uint32_t)number(units, i, 2, low);
			if (c >= 0xD800 && c < 0xDC00 && i + 4 <= units.size())
				if (const auto d = (uint32_t)number(units, i + 2, 2, low); d >= 0xDC00 && d < 0xE000) {
					c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
					i += 2;
				}
			put_letter(said.text, c);
		}
		out.push_back(std::move(said));
	}
	return out;
}

// The frames of the oldest kind of tag (three letters) that have texts a listener would miss, by
// their names since.
std::string later_name(const std::string& old) {
	static const std::pair<const char*, const char*> names[] = {
	    {"TT1", "TIT1"}, {"TT2", "TIT2"}, {"TT3", "TIT3"}, {"TP1", "TPE1"}, {"TP2", "TPE2"}, {"TP3", "TPE3"}, {"TP4", "TPE4"}, {"TAL", "TALB"}, {"TCM", "TCOM"},
	    {"TCO", "TCON"}, {"TRK", "TRCK"}, {"TPA", "TPOS"}, {"TYE", "TYER"}, {"TDA", "TDAT"}, {"TIM", "TIME"}, {"TRD", "TRDA"}, {"TOR", "TORY"}, {"TSI", "TSIZ"},
	    {"TXX", "TXXX"}, {"TST", "TSOT"}, {"TSP", "TSOP"}, {"TSA", "TSOA"}, {"TS2", "TSO2"}, {"TSC", "TSOC"}, {"COM", "COMM"}, {"ULT", "USLT"}, {"IPL", "IPLS"},
	    {"WXX", "WXXX"}};
	for (const auto& [from, to] : names)
		if (old == from) return to;
	return old;
}

void read_frame(const std::string& id, std::string_view b, Out& out) {
	constexpr const char* tag = "ID3v2";
	if (b.empty()) return;
	const auto letters = (uint8_t)b[0];
	if (id == "TXXX" || id == "WXXX") {
		const std::vector<Said> said = texts_of(letters, b.substr(1));
		if (said.empty()) return;
		const std::string name = id + ":" + (said[0].readable ? capitals(said[0].text) : std::string("?"));
		if (id == "TXXX") {
			for (size_t i = 1; i < said.size(); ++i) add(out, tag, name, said[i].text, said[i].readable);
		}
		if (!said[0].readable) add(out, tag, name, said[0].text, false);
	} else if (id == "COMM" || id == "USLT") {
		// The language's three letters, a name of its own, the words.
		if (b.size() > 4)
			for (Said& s : texts_of(letters, b.substr(4), 2)) add(out, tag, id, std::move(s.text), s.readable);
	} else if (id[0] == 'T' || id == "IPLS") {
		for (Said& s : texts_of(letters, b.substr(1))) add(out, tag, id, std::move(s.text), s.readable);
	}
}

// The tag at the beginning of `b`; how many bytes it takes there, 0 where there is none.
uint64_t read_id3(std::string_view b, Out& out) {
	if (b.size() < 10 || !b.starts_with("ID3") || (uint8_t)b[3] == 0xFF) return 0;
	const unsigned version = (uint8_t)b[3], flags = (uint8_t)b[5];
	const uint64_t size = seven_bits(b, 6);
	const uint64_t whole = 10 + size + (version >= 4 && (flags & 0x10) ? 10 : 0);
	if (version < 2 || version > 4) throw Broken{"its ID3 tag is of a version nobody knows"};
	std::string kept;
	std::string_view body = b.substr(10, (size_t)std::min<uint64_t>(size, b.size() - 10));
	if (version < 4 && (flags & 0x80)) {
		kept = without_stuffing(body);
		body = kept;
	}
	size_t at = 0;
	if (version > 2 && (flags & 0x40) && body.size() >= 4) at = version == 3 ? (size_t)number(body, 0, 4, false) + 4 : seven_bits(body, 0);   // a header more
	const size_t head = version == 2 ? 6 : 10, name = version == 2 ? 3 : 4;
	const auto is_name = [&](size_t from) {
		if (from + name > body.size()) return false;
		return std::all_of(body.begin() + (ptrdiff_t)from, body.begin() + (ptrdiff_t)(from + name), [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
	};
	while (at + head <= body.size() && is_name(at)) {
		std::string id(body.substr(at, name));
		uint64_t length = version == 2 ? number(body, at + 3, 3, false) : version == 3 ? number(body, at + 4, 4, false) : seven_bits(body, at + 4);
		if (version == 4 && length > 127) {
			// Lengths written as in the version before, by a program that did not know better: taken for
			// that where the next frame then lies where it should and does not otherwise.
			const uint64_t plain = number(body, at + 4, 4, false);
			const auto follows = [&](uint64_t n) { return at + head + n == body.size() || (at + head + n < body.size() && (body[at + head + (size_t)n] == 0 || is_name(at + head + (size_t)n))); };
			if (plain != length && !follows(length) && follows(plain)) length = plain;
		}
		const unsigned form = version == 2 ? 0 : (uint8_t)body[at + 9];
		at += head;
		if (length > body.size() - at) break;
		std::string_view b2 = body.substr(at, (size_t)length);
		at += (size_t)length;
		if (version == 2) id = later_name(id);
		std::string plain;
		if (version == 3) {
			if (form & 0xC0) continue;                                       // packed or locked: not to be looked into
			if ((form & 0x20) && !b2.empty()) b2.remove_prefix(1);
		} else if (version == 4) {
			if (form & 0x0C) continue;
			if ((form & 0x40) && !b2.empty()) b2.remove_prefix(1);
			if ((form & 0x01) && b2.size() >= 4) b2.remove_prefix(4);
			if (form & 0x02) {
				plain = without_stuffing(b2);
				b2 = plain;
			}
		}
		read_frame(id, b2, out);
	}
	return whole;
}

// ID3v2 tags one behind the other from `at` on; where they end.
uint64_t read_id3_at(const Pieces& file, uint64_t at, Out& out) {
	for (;;) {
		const std::string head = file.at(at, 10);
		if (head.size() < 10 || !head.starts_with("ID3")) return at;
		const uint64_t taken = read_id3(file.at(at, 20 + (uint64_t)seven_bits(head, 6)), out);
		if (taken == 0) return at;
		at += taken;
	}
}

// Where the first ID3v2 tag of a file of frames begins: at its beginning, or behind bytes that are neither
// a tag nor music (an MP3 cut out of something else), where programs look for it too.
uint64_t id3_from(const Pieces& file, std::string_view head) {
	for (const char* known : {"ID3", "fLaC", "MAC ", "wvpk", "MPCK", "MP+", "TTA", "APETAGEX"})
		if (head.starts_with(known)) return 0;
	const auto sync = [](std::string_view b, size_t at) { return at + 1 < b.size() && (uint8_t)b[at] == 0xFF && ((uint8_t)b[at + 1] & 0xE0) == 0xE0 && (uint8_t)b[at + 1] != 0xFF; };
	if (sync(head, 0)) return 0;
	const std::string front = file.at(0, kMostBeforeTag);
	const size_t at = front.find("ID3");
	return at != std::string::npos && at + 10 <= front.size() && ((uint8_t)front[at + 6] | (uint8_t)front[at + 7] | (uint8_t)front[at + 8] | (uint8_t)front[at + 9]) < 0x80 ? at : 0;
}

// --- Chunks: WAV and AIFF, DSDIFF -----------------------------------------------------------------

bool is_chunk_name(std::string_view s) {
	return s.size() == 4 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 32 && c < 127; });
}

void read_chunks(const Pieces& file, uint64_t at, uint64_t end, size_t size_bytes, bool low_first, Out& out, bool inside = false) {
	const size_t head = 4 + size_bytes;
	for (size_t n = 0; at + head <= end; ++n) {
		if (n >= kMostChunks) throw Broken{"it has too many parts to be looked at"};
		const std::string h = file.at(at, head + 4);
		if (h.size() < head || !is_chunk_name(std::string_view(h).substr(0, 4))) return;
		const uint64_t size = number(h, 4, size_bytes, low_first), from = at + head;
		if (h.starts_with("ID3 ") || h.starts_with("id3 ")) read_id3(file.at(from, size), out);
		else if (h.starts_with("LIST") && std::string_view(h).substr(head) == "INFO" && size >= 4) read_info(std::string_view(file.at(from, size)).substr(4), out);
		else if (h.starts_with("PROP") && size_bytes == 8 && size >= 4 && !inside) read_chunks(file, from + 4, from + std::min(size, end - from), size_bytes, low_first, out, true);
		if (size >= end - from) return;
		at = from + size;
		// Filled up to an even length, but by programs that forget it.
		if (at & 1) {
			const std::string next = file.at(at, 5);
			if (next.empty() || next[0] == 0 || is_chunk_name(std::string_view(next).substr(1))) ++at;
		}
	}
}

// --- Vorbis comments ------------------------------------------------------------------------------

void add_comment(Out& out, std::string_view entry) {
	const size_t cut = std::min(entry.find('='), entry.size());
	add_utf8(out, "comments", capitals(std::string(entry.substr(0, cut))), cut == entry.size() ? entry : entry.substr(cut + 1));
}

void read_comments(std::string_view b, Out& out) {
	size_t at = 0;
	const auto piece = [&]() -> std::string_view {
		if (b.size() - at < 4) throw Broken{"its comments end too early"};
		const uint64_t length = number(b, at, 4, true);
		at += 4;
		if (length > b.size() - at) throw Broken{"its comments end too early"};
		const std::string_view got = b.substr(at, (size_t)length);
		at += (size_t)length;
		return got;
	};
	piece();                                                             // who wrote it
	if (b.size() - at < 4) throw Broken{"its comments end too early"};
	const uint64_t count = number(b, at, 4, true);
	at += 4;
	for (uint64_t i = 0; i < count; ++i) add_comment(out, piece());
}

// The second packet of the file's first stream holds the comments, in whatever way the codec has it.
void read_ogg(const Pieces& file, Out& out) {
	std::string first, second;
	bool in_second = false;
	std::string serial;
	for (uint64_t at = 0;;) {
		const std::string head = file.at(at, 27 + 255);
		if (head.size() < 27 || !head.starts_with("OggS")) throw Broken{"its comments cannot be found"};
		const auto parts = (size_t)(uint8_t)head[26];
		if (head.size() < 27 + parts) throw Broken{"its comments cannot be found"};
		size_t all = 0;
		for (size_t i = 0; i < parts; ++i) all += (uint8_t)head[27 + i];
		if (serial.empty()) serial = head.substr(14, 4);
		if (serial == std::string_view(head).substr(14, 4)) {
			const std::string page = file.at(at + 27 + parts, all);
			size_t from = 0;
			for (size_t i = 0; i < parts; ++i) {
				const size_t length = std::min((size_t)(uint8_t)head[27 + i], page.size() - from);
				(in_second ? second : first).append(page, from, length);
				from += length;
				if (second.size() > kMostTag) throw Broken{"its tags are too large to be looked at"};
				if ((uint8_t)head[27 + i] == 255) continue;
				if (in_second) {
					const std::string_view c = second;
					if (first.starts_with("\x01vorbis") && c.starts_with("\x03vorbis")) return read_comments(c.substr(7), out);
					if (first.starts_with("OpusHead") && c.starts_with("OpusTags")) return read_comments(c.substr(8), out);
					if (first.starts_with("\x7F" "FLAC") && c.size() > 4 && (c[0] & 0x7F) == 4) return read_comments(c.substr(4), out);
					if (first.starts_with("Speex   ")) return read_comments(c, out);
					throw Broken{"its comments cannot be found"};
				}
				in_second = true;
			}
		}
		at += 27 + parts + all;
	}
}

// --- APE tags -------------------------------------------------------------------------------------

// The names TagLib writes for these, whichever of the two a file has.
std::string ape_name(const std::string& key) {
	static const std::pair<const char*, const char*> same[] = {{"TRACKNUMBER", "TRACK"}, {"DATE", "YEAR"}, {"ALBUMARTIST", "ALBUM ARTIST"}, {"DISCNUMBER", "DISC"},
	                                                           {"REMIXER", "MIXARTIST"}, {"RELEASESTATUS", "MUSICBRAINZ_ALBUMSTATUS"}, {"RELEASETYPE", "MUSICBRAINZ_ALBUMTYPE"}};
	const std::string name = capitals(key);
	for (const auto& [one, other] : same)
		if (name == other) return one;
	return name;
}

void read_ape(const Pieces& file, Out& out) {
	uint64_t end = file.size();
	if (end >= 128 && file.at(end - 128, 3) == "TAG") end -= 128;        // an ID3v1 tag behind it
	if (end < 32) return;
	const std::string foot = file.at(end - 32, 32);
	if (!foot.starts_with("APETAGEX")) return;
	const uint64_t size = number(foot, 12, 4, true), count = number(foot, 16, 4, true);
	if (size < 32 || size > end) throw Broken{"its APE tag is longer than the file"};
	const std::string all = file.at(end - size, size - 32);
	const std::string_view b = all;
	size_t at = 0;
	for (uint64_t i = 0; i < count && at + 8 < b.size(); ++i) {
		const uint64_t length = number(b, at, 4, true);
		const auto kind = (unsigned)(number(b, at + 4, 4, true) >> 1 & 3);
		at += 8;
		const size_t ends = b.find('\0', at);
		if (ends == std::string_view::npos || length > b.size() - ends - 1) throw Broken{"its APE tag is broken"};
		const std::string name = ape_name(std::string(b.substr(at, ends - at)));
		const std::string_view value = b.substr(ends + 1, (size_t)length);
		at = ends + 1 + (size_t)length;
		if (kind == 0) add_utf8_values(out, "APE", name, value);
		else add(out, "APE", name, std::string(value), true);            // pictures, addresses: bytes
	}
}

// --- MP4's atoms ----------------------------------------------------------------------------------

struct Atom {
	std::string name;
	uint64_t from = 0, to = 0;               // its content
};

std::vector<Atom> atoms_in(const Pieces& file, uint64_t at, uint64_t end) {
	std::vector<Atom> out;
	while (at + 8 <= end) {
		if (out.size() >= kMostChunks) throw Broken{"it has too many parts to be looked at"};
		const std::string h = file.at(at, 16);
		if (h.size() < 8) break;
		uint64_t size = number(h, 0, 4, false), head = 8;
		if (size == 1 && h.size() == 16) size = number(h, 8, 8, false), head = 16;
		else if (size == 0) size = end - at;
		if (size < head || size > end - at) break;
		out.push_back({h.substr(4, 4), at + head, at + size});
		at += size;
	}
	return out;
}

bool is_mp4(std::string_view head) {
	if (head.size() < 8) return false;
	for (const char* first : {"ftyp", "moov", "mdat", "free", "skip", "wide"})
		if (head.substr(4, 4) == first) return true;
	return false;
}

// What one value of an atom says. Whatever kind it says it is, it is one of these: an atom passed over here
// would be one that can be lost without a word (the library that writes tags takes a text only where its kind
// says so, and leaves out the atoms it does not know).
void add_atom(Out& out, const std::string& name, uint64_t kind, std::string_view value) {
	static const std::vector<std::string_view> numbers = {"tmpo", "cpil", "pgap", "pcst", "hdvd", "shwm", "stik", "rtng", "akID", "geID", "cnID", "sfID", "atID", "plID", "cmID", "tvsn", "tves",
	                                                      "rate", "\xA9mvi", "\xA9mvc"};
	if (kind != 1 && (name == "trkn" || name == "disk") && value.size() >= 6) {
		// Two zero bytes, the number, of how many; more zeros behind them, or none.
		add(out, "MP4", name, std::to_string(number(value, 2, 2, false)) + "/" + std::to_string(number(value, 4, 2, false)), true);
	} else if (kind != 1 && std::find(numbers.begin(), numbers.end(), name) != numbers.end() && !value.empty() && value.size() <= 8) {
		add(out, "MP4", name, std::to_string(number(value, 0, value.size(), false)), true);     // in as many bytes as it likes
	} else if (kind != 1 && name == "gnre" && value.size() == 2) {
		// A genre by its number, which is written as its name.
		const auto genre = (int)number(value, 0, 2, false) - 1;
		const std::string its = genre >= 0 ? TagLib::ID3v1::genre(genre).to8Bit(true) : std::string();
		add(out, "MP4", its.empty() ? name : "\xA9gen", its.empty() ? std::string(value) : its, true);
	} else if (kind == 1 || name == "purl" || name == "egid") {
		add_utf8(out, "MP4", name, value);                               // (a podcast's addresses are text of no kind)
	} else {
		add(out, "MP4", name, std::string(value), true);
	}
}

void read_mp4(const Pieces& file, Out& out) {
	uint64_t from = 0, to = file.size();
	for (const char* step : {"moov", "udta", "meta", "ilst"}) {
		const std::vector<Atom> here = atoms_in(file, from, to);
		const auto found = std::find_if(here.begin(), here.end(), [&](const Atom& a) { return a.name == step; });
		if (found == here.end()) return;                                 // no names in it
		from = found->from;
		to = found->to;
		if (found->name == "meta" && file.at(from + 4, 4) != "hdlr") from += 4;     // a version and flags of its own, but for QuickTime's
	}
	for (const Atom& atom : atoms_in(file, from, to)) {
		const bool own = atom.name == "----";
		std::string name = atom.name;
		for (const Atom& part : atoms_in(file, atom.from, atom.to)) {
			const std::string b = file.at(part.from, part.to - part.from);
			if (own && (part.name == "mean" || part.name == "name") && b.size() >= 4) name += ":" + b.substr(4);
			if (part.name != "data" || b.size() < 8) continue;
			const uint64_t kind = number(b, 0, 4, false) & 0xFFFFFF;
			add_atom(out, name, kind, std::string_view(b).substr(8));
		}
	}
}

}  // namespace

bool read_tag_texts(const std::string& path, std::vector<TagText>& out, std::string* problem) {
	out.clear();
	try {
		const Pieces file(path);
		const std::string head = file.at(0, 16);
		const std::string_view h = head;
		if (h.starts_with("RIFF") || h.starts_with("FORM")) {
			read_chunks(file, 12, file.size(), 4, h[0] == 'R', out);
		} else if (h.starts_with("FRM8")) {
			read_chunks(file, 16, file.size(), 8, false, out);
		} else if (h.starts_with("DSD ")) {
			const std::string whole = file.at(0, 28);
			if (whole.size() == 28)
				if (const uint64_t at = number(whole, 20, 8, true); at != 0) read_id3_at(file, at, out);
		} else if (h.starts_with("OggS")) {
			read_ogg(file, out);
		} else if (is_mp4(h)) {
			read_mp4(file, out);
		} else if (!h.starts_with("\x30\x26\xB2\x75\x8E\x66\xCF\x11")) {     // (WMA)
			const uint64_t behind = read_id3_at(file, id3_from(file, h), out);
			if (file.at(behind, 4) == "fLaC") {
				FlacBlocks flac;
				std::string why;
				if (!read_flac_blocks(path, flac, &why)) throw Broken{"its tags cannot be followed"};
				for (const std::string& entry : flac.comments) add_comment(out, entry);
			}
			read_ape(file, out);
		}
		return true;
	} catch (const Broken& b) {
		if (problem) *problem = b.why;
	}
	return false;
}

}  // namespace arietta
