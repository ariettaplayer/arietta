// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/text.h"

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace arietta {

namespace {

struct Fold {
	uint32_t code;
	const char* to;
};
const Fold kFolds[] = {
#include "library/fold_table.inc"
};

// The code point at s[i] and its length; a byte that is not UTF-8 counts as one unknown character.
uint32_t decode(std::string_view s, size_t i, size_t& length) {
	const auto c = (unsigned char)s[i];
	size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
	if (n == 0 || i + n > s.size()) {
		length = 1;
		return 0xFFFD;
	}
	uint32_t code = n == 1 ? c : c & (0xFF >> (n + 1));
	for (size_t k = 1; k < n; ++k) {
		const auto next = (unsigned char)s[i + k];
		if ((next & 0xC0) != 0x80) {
			length = 1;
			return 0xFFFD;
		}
		code = (code << 6) | (next & 0x3F);
	}
	length = n;
	return code;
}

}  // namespace

std::string fold(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	bool space = false;
	const auto put = [&](std::string_view piece) {
		for (const char c : piece) {
			if (c == ' ') {
				space = true;
				continue;
			}
			if (space && !out.empty()) out.push_back(' ');
			space = false;
			out.push_back(c);
		}
	};
	for (size_t i = 0; i < text.size();) {
		size_t n = 1;
		const uint32_t code = decode(text, i, n);
		if (code < 0x80) {
			const char c = (char)code;
			if (c >= 'A' && c <= 'Z') put(std::string_view(&"abcdefghijklmnopqrstuvwxyz"[c - 'A'], 1));
			else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) put(text.substr(i, 1));
			else space = true;
		} else if (code == 0xFFFD) {
			space = true;
		} else {
			const Fold* found = std::lower_bound(std::begin(kFolds), std::end(kFolds), code, [](const Fold& f, uint32_t c) { return f.code < c; });
			if (found != std::end(kFolds) && found->code == code) put(found->to);
			else put(text.substr(i, n));
		}
		i += n;
	}
	return out;
}

std::vector<std::string> fold_words(std::string_view text) {
	std::vector<std::string> words;
	const std::string folded = fold(text);
	size_t start = 0;
	while (start < folded.size()) {
		size_t end = folded.find(' ', start);
		if (end == std::string::npos) end = folded.size();
		if (end > start) words.push_back(folded.substr(start, end - start));
		start = end + 1;
	}
	return words;
}

bool written_without_spaces(uint32_t c) {
	return (c >= 0x0E00 && c <= 0x0EFF)          // Thai, Lao
	       || (c >= 0x1000 && c <= 0x109F)       // Myanmar
	       || (c >= 0x1780 && c <= 0x17FF)       // Khmer
	       || (c >= 0x1950 && c <= 0x19FF)       // Tai Le, New Tai Lue, Khmer symbols
	       || (c >= 0x1A20 && c <= 0x1AAF)       // Tai Tham
	       || (c >= 0x2E80 && c <= 0x2FDF)       // CJK and Kangxi radicals
	       || (c >= 0x3005 && c <= 0x3007)       // 々 〆 〇
	       || (c >= 0x3021 && c <= 0x3029) || (c >= 0x3031 && c <= 0x3035) || (c >= 0x3038 && c <= 0x303C)
	       || (c >= 0x3041 && c <= 0x30FF)       // Hiragana, Katakana (with ー)
	       || (c >= 0x3100 && c <= 0x312F)       // Bopomofo
	       || (c >= 0x31A0 && c <= 0x31BF) || (c >= 0x31F0 && c <= 0x31FF)
	       || (c >= 0x3400 && c <= 0x4DBF)       // CJK extension A
	       || (c >= 0x4E00 && c <= 0x9FFF)       // CJK unified ideographs
	       || (c >= 0xA9E0 && c <= 0xA9FF) || (c >= 0xAA60 && c <= 0xAADF)   // Myanmar extensions, Tai Viet
	       || (c >= 0xF900 && c <= 0xFAFF)       // CJK compatibility ideographs
	       || (c >= 0xFF66 && c <= 0xFF9F)       // halfwidth Katakana
	       || (c >= 0x1B000 && c <= 0x1B16F)     // Kana supplement and extensions
	       || (c >= 0x20000 && c <= 0x323AF);    // CJK extensions B to H
}

bool has_unspaced_letters(std::string_view text) {
	for (size_t i = 0; i < text.size();) {
		size_t n = 1;
		if (written_without_spaces(decode(text, i, n))) return true;
		i += n;
	}
	return false;
}

std::string search_words(std::string_view folded) {
	std::string out;
	out.reserve(folded.size() + folded.size() / 2);
	bool apart = false;                                  // the last letter put stands apart: what follows does too
	for (size_t i = 0; i < folded.size();) {
		size_t n = 1;
		const bool unspaced = written_without_spaces(decode(folded, i, n));
		if ((unspaced || apart) && !out.empty() && out.back() != ' ' && folded[i] != ' ') out.push_back(' ');
		out.append(folded, i, n);
		apart = unspaced;
		i += n;
	}
	return out;
}

std::string sort_key(std::string_view text) {
	std::string folded = fold(text);
	if (folded.rfind("the ", 0) == 0 && folded.size() > 4) folded.erase(0, 4);
	// Numbers are written with as many digits as the longest one a title is likely to hold, so
	// that comparing the texts compares the numbers.
	std::string out;
	out.reserve(folded.size() + 8);
	for (size_t i = 0; i < folded.size();) {
		if (folded[i] < '0' || folded[i] > '9') {
			out.push_back(folded[i++]);
			continue;
		}
		size_t end = i;
		while (end < folded.size() && folded[end] >= '0' && folded[end] <= '9') ++end;
		size_t first = i;
		while (first + 1 < end && folded[first] == '0') ++first;
		const size_t digits = end - first;
		if (digits < 8) out.append(8 - digits, '0');
		out.append(folded, first, digits);
		i = end;
	}
	return out;
}

std::string fold_keeping_signs(std::string_view text) {
	std::string out, piece;
	const auto close = [&] {
		const std::string folded = fold(piece);
		out += folded.empty() && piece.find_first_not_of(' ') != std::string::npos ? piece : folded;      // (signs beyond ASCII stay as they are)
		piece.clear();
	};
	bool space = false;
	for (const char c : text) {
		const unsigned char u = (unsigned char)c;
		if (u >= 0x80 || (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')) {
			if (space && !(out.empty() && piece.empty())) {
				close();
				out += ' ';
			}
			space = false;
			piece += c;
		} else if (u <= 0x20 || u == 0x7F) {
			space = true;
		} else {
			close();
			if (space && !out.empty()) out += ' ';
			space = false;
			out += c;
		}
	}
	close();
	return out;
}

}  // namespace arietta
