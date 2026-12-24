// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Numbers in text that is read and written by programs (playlists, tags): always with a point,
// whatever the computer's own way of writing numbers is. The C library's own functions follow
// that way once a program has asked for it (Qt does, for every program that uses it): "12.5"
// is then read as 12, and written as "12,5" into a file the next program cannot read.
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>

namespace arietta {

// The number a text begins with (after blanks and an optional "+"); `fallback` if it begins with none.
// "nan" and "inf", which programs write where they could not work a number out, are none: they pass
// every comparison with a limit or none of them, and a filter made with one gives nothing else.
inline double parse_number(std::string_view text, double fallback = 0, size_t* used = nullptr) {
	size_t at = 0;
	while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
	if (at < text.size() && text[at] == '+') ++at;
	double value = fallback;
	const auto [end, error] = std::from_chars(text.data() + at, text.data() + text.size(), value);
	if (error != std::errc() || !std::isfinite(value)) {
		if (used) *used = 0;
		return fallback;
	}
	if (used) *used = (size_t)(end - text.data());
	return value;
}

// A number as text, with as many digits behind the point as it needs and no more than `digits`.
inline std::string plain_number(double value, int digits = 6) {
	char text[64];
	const auto [end, error] = std::to_chars(text, text + sizeof text, value, std::chars_format::fixed, digits);
	if (error != std::errc()) return "0";
	std::string out(text, end);
	if (out.find('.') != std::string::npos) {
		while (out.back() == '0') out.pop_back();
		if (out.back() == '.') out.pop_back();
	}
	return out;
}

}  // namespace arietta
