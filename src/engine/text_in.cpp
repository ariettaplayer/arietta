// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/text_in.h"

#include <cstring>
#include <filesystem>

#if ARIETTA_HAVE_ICONV
#include <iconv.h>
#endif
#if ARIETTA_HAVE_UCHARDET
#include <uchardet.h>
#endif

namespace arietta {

namespace {

void append_utf8(std::string& out, unsigned code) {
	if (code < 0x80) {
		out += (char)code;
	} else if (code < 0x800) {
		out += (char)(0xC0 | (code >> 6));
		out += (char)(0x80 | (code & 0x3F));
	} else if (code < 0x10000) {
		out += (char)(0xE0 | (code >> 12));
		out += (char)(0x80 | ((code >> 6) & 0x3F));
		out += (char)(0x80 | (code & 0x3F));
	} else {
		out += (char)(0xF0 | (code >> 18));
		out += (char)(0x80 | ((code >> 12) & 0x3F));
		out += (char)(0x80 | ((code >> 6) & 0x3F));
		out += (char)(0x80 | (code & 0x3F));
	}
}

// UTF-16 in the byte order given. Half a pair on its own becomes the sign for "not a letter".
std::string from_utf16(std::string_view s, bool big) {
	std::string out;
	out.reserve(s.size());
	const auto unit = [&](size_t i) -> unsigned {
		const unsigned a = (unsigned char)s[i], b = (unsigned char)s[i + 1];
		return big ? a << 8 | b : b << 8 | a;
	};
	for (size_t i = 0; i + 1 < s.size(); i += 2) {
		unsigned code = unit(i);
		if (code >= 0xD800 && code < 0xDC00 && i + 3 < s.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000) {
			code = 0x10000 + ((code - 0xD800) << 10) + (unit(i + 2) - 0xDC00);
			i += 2;
		} else if (code >= 0xD800 && code < 0xE000) {
			code = 0xFFFD;
		}
		append_utf8(out, code);
	}
	return out;
}

// UTF-16 that does not say so: text of mostly Latin letters has a zero in every other byte.
// 0: not that; 1: lowest byte first; 2: highest first.
int unmarked_utf16(std::string_view s) {
	if (s.size() < 8 || s.size() % 2 != 0) return 0;
	size_t even = 0, odd = 0;
	for (size_t i = 0; i < s.size(); ++i)
		if (s[i] == 0) ++(i % 2 == 0 ? even : odd);
	const size_t half = s.size() / 2;
	if (odd * 10 >= half * 6 && even * 10 <= half) return 1;
	if (even * 10 >= half * 6 && odd * 10 <= half) return 2;
	return 0;
}

#if ARIETTA_HAVE_ICONV

// The text read as being in the encoding named, if it is such text without a fault.
bool convert(const char* from, std::string_view s, std::string& out) {
	const iconv_t conv = iconv_open("UTF-8", from);
	if (conv == (iconv_t)-1) return false;
	out.assign(s.size() * 4 + 16, '\0');
	char* in = const_cast<char*>(s.data());
	size_t in_left = s.size();
	char* to = out.data();
	size_t to_left = out.size();
	const bool ok = iconv(conv, &in, &in_left, &to, &to_left) != (size_t)-1 && in_left == 0;
	iconv_close(conv);
	if (!ok) return false;
	out.resize(out.size() - to_left);
	return true;
}

#endif

#if ARIETTA_HAVE_UCHARDET

// Text in such encodings has its bytes above ASCII in rows (two bytes a sign, or words in
// another script); Western text has them one at a time, an accented letter among plain ones.
bool high_bytes_stand_together(std::string_view s) {
	size_t alone = 0, together = 0;
	for (size_t i = 0; i < s.size();) {
		if ((unsigned char)s[i] < 0x80) {
			++i;
			continue;
		}
		size_t end = i;
		while (end < s.size() && (unsigned char)s[end] >= 0x80) ++end;
		(end - i == 1 ? alone : together) += end - i;
		i = end;
	}
	return together > alone;
}

// The encodings the detector is believed about, by the names it gives them (which are the
// names the converter knows them by).
bool believed(const char* name) {
	static const char* const kNames[] = {
		"GB18030", "GB2312", "GBK", "BIG5", "EUC-TW", "SHIFT_JIS", "EUC-JP", "EUC-KR", "UHC", "JOHAB",
		"WINDOWS-1251", "KOI8-R", "KOI8-U", "ISO-8859-5", "IBM866", "IBM855", "MAC-CYRILLIC",
		"WINDOWS-1253", "ISO-8859-7", "WINDOWS-1255", "ISO-8859-8", "WINDOWS-1256", "ISO-8859-6",
		"TIS-620", "ISO-8859-11", "WINDOWS-874",
	};
	for (const char* known : kNames)
		if (std::strcmp(name, known) == 0) return true;
	return false;
}

bool detected(std::string_view s, std::string& out) {
	if (!high_bytes_stand_together(s)) return false;
	const uchardet_t detector = uchardet_new();
	if (!detector) return false;
	std::string name;
	if (uchardet_handle_data(detector, s.data(), s.size()) == 0) {
		uchardet_data_end(detector);
		name = uchardet_get_charset(detector);
	}
	uchardet_delete(detector);
	if (name.empty() || !believed(name.c_str())) return false;
	// The international standards leave 0x80 to 0x9F to control signs no text has; the code
	// pages of the same scripts have letters and quotation marks there.
	bool between = false;
	for (const char c : s) between = between || ((unsigned char)c >= 0x80 && (unsigned char)c < 0xA0);
	if (between) {
		if (name == "ISO-8859-7") name = "WINDOWS-1253";
		else if (name == "ISO-8859-8") name = "WINDOWS-1255";
		else if (name == "TIS-620" || name == "ISO-8859-11") name = "WINDOWS-874";
	}
	// The older names of the Korean and Chinese code pages, as converters know them.
	if (name == "UHC") name = "CP949";
	return convert(name.c_str(), s, out) && valid_utf8(out);
}

#endif

}  // namespace

size_t utf8_length(std::string_view s, size_t i) {
	if (i >= s.size()) return 0;
	const auto c = (unsigned char)s[i];
	const size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
	if (n == 0 || i + n > s.size()) return 0;
	uint32_t code = n == 1 ? c : c & (0xFF >> (n + 1));
	for (size_t k = 1; k < n; ++k) {
		const auto next = (unsigned char)s[i + k];
		if ((next & 0xC0) != 0x80) return 0;
		code = (code << 6) | (next & 0x3F);
	}
	static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
	if (code < least[n] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return 0;
	return n;
}

bool valid_utf8(std::string_view s) {
	for (size_t i = 0; i < s.size();) {
		const size_t n = utf8_length(s, i);
		if (n == 0) return false;
		i += n;
	}
	return true;
}

std::string western_to_utf8(std::string_view s) {
	static const unsigned high[32] = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
	                                  0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
	std::string out;
	out.reserve(s.size() + s.size() / 8);
	for (const char ch : s) {
		const unsigned char c = (unsigned char)ch;
		append_utf8(out, c >= 0x80 && c < 0xA0 ? high[c - 0x80] : c);
	}
	return out;
}

namespace {

// `sure`: the text says what it is written in (a mark, or being valid UTF-8); otherwise what
// comes back is the likeliest reading.
std::string read(std::string_view s, bool& sure) {
	sure = true;
	if (s.substr(0, 3) == "\xEF\xBB\xBF") {
		s.remove_prefix(3);
		if (valid_utf8(s)) return std::string(s);
	} else if (s.substr(0, 2) == "\xFF\xFE") {
		return from_utf16(s.substr(2), false);
	} else if (s.substr(0, 2) == "\xFE\xFF") {
		return from_utf16(s.substr(2), true);
	} else if (const int order = unmarked_utf16(s)) {
		return from_utf16(s, order == 2);
	}
	if (valid_utf8(s)) return std::string(s);
	sure = false;
#if ARIETTA_HAVE_UCHARDET
	std::string out;
	if (detected(s, out)) return out;
#endif
	return western_to_utf8(s);
}

size_t how_many_are_there(const std::vector<std::string>& files) {
	size_t there = 0;
	std::error_code ec;
	for (const std::string& file : files) there += std::filesystem::exists(file, ec) ? 1 : 0;
	return there;
}

}  // namespace

std::string text_to_utf8(std::string_view s) {
	bool sure = false;
	return read(s, sure);
}

std::string text_to_utf8(std::string_view s, const NamedFiles& named) {
	bool sure = false;
	std::string best = read(s, sure);
	if (sure || !named) return best;
#if ARIETTA_HAVE_ICONV
	const std::vector<std::string> files = named(best);
	size_t most = how_many_are_there(files);
	if (most == files.size()) return best;
	// The code pages of Windows first (most such files were written there), then those of
	// other systems of the time. A reading that finds no more files than one before it
	// does not take its place.
	for (const char* name : {"WINDOWS-1252", "WINDOWS-1250", "WINDOWS-1251", "WINDOWS-1253", "WINDOWS-1254", "WINDOWS-1257", "WINDOWS-1255", "WINDOWS-1256", "WINDOWS-1258",
	                         "WINDOWS-874", "ISO-8859-2", "ISO-8859-5", "ISO-8859-7", "ISO-8859-15", "KOI8-R", "KOI8-U", "CP932", "GB18030", "BIG5", "CP949", "EUC-JP",
	                         "CP850", "CP852", "CP866", "CP437", "MACINTOSH"}) {
		std::string reading;
		if (!convert(name, s, reading) || !valid_utf8(reading)) continue;
		const size_t there = how_many_are_there(named(reading));
		if (there > most) {
			most = there;
			best = std::move(reading);
		}
	}
#endif
	return best;
}

}  // namespace arietta
