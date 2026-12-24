// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/xml_lite.h"

#include <algorithm>
#include <cstdlib>

namespace arietta {

namespace {

// A tag as it was found: where it begins and ends in the text, its name without a prefix, and
// whether it opens, closes, or is whole in itself.
struct Tag {
	size_t begin = 0, end = 0;         // of "<...>"; end is one past ">"
	std::string_view name;
	bool closing = false, empty = false;
};

// The next tag at or after `from`. Comments, instructions and the like are passed over; the
// text of a CDATA section is no tag. False at the end of the text.
bool next_tag(std::string_view xml, size_t from, Tag& tag) {
	for (;;) {
		const size_t open = xml.find('<', from);
		if (open == std::string_view::npos) return false;
		if (xml.compare(open, 4, "<!--") == 0) {
			const size_t close = xml.find("-->", open + 4);
			if (close == std::string_view::npos) return false;
			from = close + 3;
			continue;
		}
		if (xml.compare(open, 9, "<![CDATA[") == 0) {
			const size_t close = xml.find("]]>", open + 9);
			if (close == std::string_view::npos) return false;
			from = close + 3;
			continue;
		}
		const size_t close = xml.find('>', open + 1);
		if (close == std::string_view::npos) return false;
		if (open + 1 < xml.size() && (xml[open + 1] == '?' || xml[open + 1] == '!')) {
			from = close + 1;
			continue;
		}
		tag.begin = open;
		tag.end = close + 1;
		size_t at = open + 1;
		tag.closing = at < close && xml[at] == '/';
		if (tag.closing) ++at;
		tag.empty = close > at && xml[close - 1] == '/';
		size_t name_end = at;
		while (name_end < close && xml[name_end] != ' ' && xml[name_end] != '\t' && xml[name_end] != '\r' && xml[name_end] != '\n' && xml[name_end] != '/') ++name_end;
		std::string_view name = xml.substr(at, name_end - at);
		const size_t colon = name.rfind(':');
		if (colon != std::string_view::npos) name.remove_prefix(colon + 1);
		tag.name = name;
		return true;
	}
}

// The value an opening tag gives an attribute, as text; false if it gives none.
bool attribute_of(std::string_view tag, std::string_view attribute, std::string& value) {
	size_t at = tag.find_first_of(" \t\r\n");         // past the element's name
	while (at != std::string_view::npos && at < tag.size()) {
		while (at < tag.size() && (tag[at] == ' ' || tag[at] == '\t' || tag[at] == '\r' || tag[at] == '\n')) ++at;
		const size_t name_begin = at;
		while (at < tag.size() && tag[at] != '=' && tag[at] != ' ' && tag[at] != '\t' && tag[at] != '\r' && tag[at] != '\n' && tag[at] != '>' && tag[at] != '/') ++at;
		std::string_view name = tag.substr(name_begin, at - name_begin);
		if (name.empty()) return false;
		if (const size_t colon = name.rfind(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
		while (at < tag.size() && (tag[at] == ' ' || tag[at] == '\t' || tag[at] == '\r' || tag[at] == '\n')) ++at;
		if (at >= tag.size() || tag[at] != '=') continue;   // an attribute without a value
		++at;
		while (at < tag.size() && (tag[at] == ' ' || tag[at] == '\t' || tag[at] == '\r' || tag[at] == '\n')) ++at;
		if (at >= tag.size() || (tag[at] != '"' && tag[at] != '\'')) return false;
		const size_t close = tag.find(tag[at], at + 1);
		if (close == std::string_view::npos) return false;
		if (name == attribute) {
			value = xml_unescape(tag.substr(at + 1, close - at - 1));
			return true;
		}
		at = close + 1;
	}
	return false;
}

// What stands inside the elements of that name whose opening tag `wanted` says yes to.
template <typename Wanted>
std::vector<std::string> elements(std::string_view xml, std::string_view name, Wanted wanted) {
	// In one pass: each opening tag of the name waits on a stack for the tag that closes it, so
	// elements of the name inside another are found too (a device in a device). Those nested
	// deeper than kDeepest in each other are not given: a description nests devices two or
	// three deep, and each element given holds those inside it, so that a document of nothing
	// but nested elements would be copied once for every one of them. (The first version
	// looked for each element's end from its beginning: 136 KB of nested elements took 37 s
	// under the address sanitizer, found by fuzzing; a device may send megabytes.)
	constexpr size_t kDeepest = 16;
	constexpr size_t kTooDeep = std::string_view::npos;
	constexpr size_t kNotWanted = std::string_view::npos - 1;
	struct Found {
		size_t inside, end;
	};
	std::vector<Found> found;
	std::vector<size_t> open;          // where the inside of each element open now begins
	size_t from = 0;
	Tag tag;
	while (next_tag(xml, from, tag)) {
		from = tag.end;
		if (tag.name != name) continue;
		if (tag.empty && !tag.closing) {
			if (wanted(xml.substr(tag.begin, tag.end - tag.begin))) found.push_back({tag.end, tag.end});
		} else if (!tag.closing) {
			open.push_back(open.size() >= kDeepest ? kTooDeep : wanted(xml.substr(tag.begin, tag.end - tag.begin)) ? tag.end : kNotWanted);
		} else if (!open.empty()) {            // (a closing tag that closes nothing is passed over)
			if (open.back() != kTooDeep && open.back() != kNotWanted) found.push_back({open.back(), tag.begin});
			open.pop_back();
		}
		// What is never closed is no element.
	}
	// In the order the elements begin in.
	std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.inside < b.inside; });
	std::vector<std::string> out;
	out.reserve(found.size());
	for (const Found& f : found) out.emplace_back(xml.substr(f.inside, f.end - f.inside));
	return out;
}

}  // namespace

std::vector<std::string> xml_elements(std::string_view xml, std::string_view name) {
	return elements(xml, name, [](std::string_view) { return true; });
}

std::vector<std::string> xml_elements_with(std::string_view xml, std::string_view name, std::string_view attribute, std::string_view value) {
	return elements(xml, name, [&](std::string_view tag) {
		std::string given;
		return attribute_of(tag, attribute, given) && given == value;
	});
}

std::string xml_unescape(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		if (text.compare(i, 9, "<![CDATA[") == 0) {
			const size_t close = text.find("]]>", i + 9);
			if (close == std::string_view::npos) break;
			out.append(text.substr(i + 9, close - i - 9));
			i = close + 3;
			continue;
		}
		if (text[i] != '&') {
			out.push_back(text[i++]);
			continue;
		}
		// No name of a sign is longer than ten letters: looked for no further (else a text of many
		// "&" without a ";" would be gone through again from each).
		const size_t end = text.substr(0, std::min(text.size(), i + 11)).find(';', i);
		const std::string_view what = end == std::string_view::npos ? std::string_view() : text.substr(i + 1, end - i - 1);
		if (what == "lt") out.push_back('<');
		else if (what == "gt") out.push_back('>');
		else if (what == "amp") out.push_back('&');
		else if (what == "quot") out.push_back('"');
		else if (what == "apos") out.push_back('\'');
		else if (what.size() > 1 && what[0] == '#') {
			// A sign by its number, written out as UTF-8.
			const std::string digits(what.substr(what[1] == 'x' || what[1] == 'X' ? 2 : 1));
			unsigned long code = std::strtoul(digits.c_str(), nullptr, what[1] == 'x' || what[1] == 'X' ? 16 : 10);
			if (code == 0 || (code >= 0xD800 && code < 0xE000)) code = 0xFFFD;   // no sign: nothing, and the halves of UTF-16 pairs
			if (code < 0x80) out.push_back((char)code);
			else if (code < 0x800) {
				out.push_back((char)(0xC0 | (code >> 6)));
				out.push_back((char)(0x80 | (code & 0x3F)));
			} else if (code < 0x10000) {
				out.push_back((char)(0xE0 | (code >> 12)));
				out.push_back((char)(0x80 | ((code >> 6) & 0x3F)));
				out.push_back((char)(0x80 | (code & 0x3F)));
			} else if (code < 0x110000) {
				out.push_back((char)(0xF0 | (code >> 18)));
				out.push_back((char)(0x80 | ((code >> 12) & 0x3F)));
				out.push_back((char)(0x80 | ((code >> 6) & 0x3F)));
				out.push_back((char)(0x80 | (code & 0x3F)));
			}
		} else {
			out.push_back('&');                            // not one of those: as written
			++i;
			continue;
		}
		i = end + 1;
	}
	return out;
}

std::string xml_value(std::string_view xml, std::string_view name) {
	const std::vector<std::string> found = xml_elements(xml, name);
	if (found.empty()) return {};
	std::string text = xml_unescape(found[0]);
	size_t a = 0, b = text.size();
	while (a < b && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r' || text[a] == '\n')) ++a;
	while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r' || text[b - 1] == '\n')) --b;
	return text.substr(a, b - a);
}

std::string xml_escape(std::string_view text) {
	std::string out;
	for (const char c : text) {
		switch (c) {
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '&': out += "&amp;"; break;
		case '"': out += "&quot;"; break;
		case '\'': out += "&apos;"; break;
		default: out.push_back(c);
		}
	}
	return out;
}

}  // namespace arietta
