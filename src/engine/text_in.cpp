// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/text_in.h"

#include <algorithm>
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

// UTF-8 with a fault or two in it (a name of another code page in a list made with "find", a text cut in
// its last letter, a sign beyond the first plane written as its two halves of UTF-16): read as UTF-8, and
// only what is faulty as Windows-1252. False where it is no such text: ten letters of two bytes and more
// to each faulty byte, or no fault but a cut at the very end.
bool mended_utf8(std::string_view s, std::string& out, bool said_so = false) {
	size_t good = 0, faulty = 0;
	bool cut = false;
	const auto half = [&](size_t i, unsigned char least, unsigned char most) {      // of a pair, in three bytes
		return i + 2 < s.size() && (unsigned char)s[i] == 0xED && (unsigned char)s[i + 1] >= least && (unsigned char)s[i + 1] <= most && ((unsigned char)s[i + 2] & 0xC0) == 0x80;
	};
	out.clear();
	for (size_t i = 0; i < s.size();) {
		if (const size_t n = utf8_length(s, i)) {
			good += n > 1;
			out.append(s.substr(i, n));
			i += n;
			continue;
		}
		if (half(i, 0xA0, 0xAF) && half(i + 3, 0xB0, 0xBF)) {
			const auto bits = [&](size_t at) { return (unsigned)((unsigned char)s[at + 1] & 0x0F) << 6 | (unsigned)((unsigned char)s[at + 2] & 0x3F); };
			append_utf8(out, 0x10000 + (bits(i) << 10) + bits(i + 3));
			++good;
			i += 6;
			continue;
		}
		// A letter begun and not ended by the end of the text is left out.
		const unsigned char c = (unsigned char)s[i];
		const size_t whole = c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
		if (whole && s.size() - i < whole && std::all_of(s.begin() + (ptrdiff_t)i + 1, s.end(), [](char x) { return ((unsigned char)x & 0xC0) == 0x80; })) {
			cut = true;
			break;
		}
		++faulty;
		out += western_to_utf8(s.substr(i, 1));
		++i;
	}
	return good > 0 && (said_so || (faulty == 0 ? !cut || good > 1 : good >= 10 * faulty));
}

// How sure a reading is: the text says what it is written in (a mark, or letters of three bytes that are UTF-8's);
// or it is UTF-8 throughout by letters of two bytes, which a short text in one of the code pages of the East may be by
// chance; or what comes back is the likeliest reading.
enum class Sure { Yes, Almost, No };

bool has_long_letters(std::string_view s) {
	return std::any_of(s.begin(), s.end(), [](char c) { return (unsigned char)c >= 0xE0; });
}

std::string read(std::string_view s, Sure& sure) {
	sure = Sure::Yes;
	if (s.substr(0, 3) == "\xEF\xBB\xBF") {
		s.remove_prefix(3);
		if (valid_utf8(s)) return std::string(s);
		// (It says that it is UTF-8: one letter of it is enough to be believed.)
		if (std::string mended; mended_utf8(s, mended, true)) return mended;
	} else if (s.substr(0, 2) == "\xFF\xFE") {
		return from_utf16(s.substr(2), false);
	} else if (s.substr(0, 2) == "\xFE\xFF") {
		return from_utf16(s.substr(2), true);
	} else if (const int order = unmarked_utf16(s)) {
		return from_utf16(s, order == 2);
	}
	if (valid_utf8(s)) {
		if (!has_long_letters(s) && std::any_of(s.begin(), s.end(), [](char c) { return (unsigned char)c >= 0x80; })) sure = Sure::Almost;
		return std::string(s);
	}
	sure = Sure::No;
	if (std::string mended; mended_utf8(s, mended)) return mended;
#if ARIETTA_HAVE_UCHARDET
	std::string out;
	if (detected(s, out)) return out;
#endif
	return western_to_utf8(s);
}

// Which of the files a text names tell how it is to be read: those with letters beyond ASCII behind what is the same
// in all of them (the folder they lie in is not the text's). So many at most, from all of the list: each is looked for
// under every code page, and a long list from another computer was looked for three million times.
constexpr size_t kMostLooks = 500, kMostWhereAlmostSure = 50, kMostOfTheOthers = 20;
std::vector<size_t> those_that_tell(const std::vector<std::string>& files, size_t most) {
	if (files.empty()) return {};
	const auto beyond_ascii = [](char c) { return (unsigned char)c >= 0x80; };
	size_t same = files[0].size();
	for (const std::string& file : files) same = (size_t)(std::mismatch(files[0].begin(), files[0].begin() + (ptrdiff_t)same, file.begin(), file.end()).first - files[0].begin());
	std::vector<size_t> tell;
	for (const size_t from : {files.size() > 1 ? same : 0, size_t(0)}) {
		for (size_t i = 0; i < files.size(); ++i)
			if (std::any_of(files[i].begin() + (ptrdiff_t)from, files[i].end(), beyond_ascii)) tell.push_back(i);
		if (!tell.empty()) break;
	}
	const auto some_of = [](const std::vector<size_t>& all, size_t n) {
		if (all.size() <= n) return all;
		std::vector<size_t> some;
		for (size_t k = 0; k < n; ++k) some.push_back(all[k * all.size() / n]);
		return some;
	};
	std::vector<size_t> asked = some_of(tell, most);
	// What is the same in all of them may be the text's after all (every song in one folder it names), and the few with
	// letters of their own behind it may be gone: a few of the others are asked for too.
	if (std::any_of(files[0].begin(), files[0].begin() + (ptrdiff_t)same, beyond_ascii)) {
		std::vector<size_t> others;
		for (size_t i = 0, k = 0; i < files.size(); ++i) {
			while (k < tell.size() && tell[k] < i) ++k;
			if (k == tell.size() || tell[k] != i) others.push_back(i);
		}
		for (const size_t i : some_of(others, kMostOfTheOthers)) asked.push_back(i);
	}
	return asked;
}

size_t how_many_are_there(const std::vector<std::string>& files, const std::vector<size_t>& which) {
	size_t there = 0;
	std::error_code ec;
	for (const size_t i : which) there += i < files.size() && std::filesystem::exists(files[i], ec) ? 1 : 0;
	return there;
}

}  // namespace

std::string text_to_utf8(std::string_view s) {
	Sure sure;
	return read(s, sure);
}

std::string text_to_utf8(std::string_view s, const NamedFiles& named) {
	Sure sure;
	std::string best = read(s, sure);
	if (sure == Sure::Yes || !named) return best;
#if ARIETTA_HAVE_ICONV
	const std::vector<std::string> files = named(best);
	const std::vector<size_t> which = those_that_tell(files, sure == Sure::Almost ? kMostWhereAlmostSure : kMostLooks);
	size_t most = how_many_are_there(files, which);
	if (most == which.size()) return best;
	// The code pages of Windows first (most such files were written there), then those of
	// other systems of the time. A reading that finds no more files than one before it
	// does not take its place.
	for (const char* name : {"WINDOWS-1252", "WINDOWS-1250", "WINDOWS-1251", "WINDOWS-1253", "WINDOWS-1254", "WINDOWS-1257", "WINDOWS-1255", "WINDOWS-1256", "WINDOWS-1258",
	                         "WINDOWS-874", "ISO-8859-2", "ISO-8859-5", "ISO-8859-7", "ISO-8859-15", "KOI8-R", "KOI8-U", "CP932", "GB18030", "BIG5", "CP949", "EUC-JP",
	                         "CP850", "CP852", "CP866", "CP437", "MACINTOSH"}) {
		std::string reading;
		if (!convert(name, s, reading) || !valid_utf8(reading)) continue;
		const size_t there = how_many_are_there(named(reading), which);
		if (there > most) {
			most = there;
			best = std::move(reading);
		}
	}
#endif
	return best;
}

}  // namespace arietta
