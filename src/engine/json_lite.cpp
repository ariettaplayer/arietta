// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/json_lite.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "engine/numbers.h"

namespace arietta {

namespace {

constexpr int kDeepest = 64;
constexpr size_t kLongest = 16u << 20;

const Json& none() {
	static const Json n;
	return n;
}

struct Reader {
	explicit Reader(std::string_view text) : t(text) {}
	std::string_view t;
	size_t at = 0;
	std::string why;

	bool fail(const char* what) {
		if (why.empty()) why = std::string(what) + " at " + std::to_string(at);
		return false;
	}
	void space() {
		while (at < t.size() && (t[at] == ' ' || t[at] == '\t' || t[at] == '\n' || t[at] == '\r')) ++at;
	}
	bool word(std::string_view w) {
		if (t.substr(at, w.size()) != w) return fail("not a value");
		at += w.size();
		return true;
	}
	static void utf8(std::string& to, uint32_t c) {
		if (c < 0x80) {
			to += (char)c;
		} else if (c < 0x800) {
			to += (char)(0xC0 | c >> 6);
			to += (char)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			to += (char)(0xE0 | c >> 12);
			to += (char)(0x80 | (c >> 6 & 0x3F));
			to += (char)(0x80 | (c & 0x3F));
		} else {
			to += (char)(0xF0 | c >> 18);
			to += (char)(0x80 | (c >> 12 & 0x3F));
			to += (char)(0x80 | (c >> 6 & 0x3F));
			to += (char)(0x80 | (c & 0x3F));
		}
	}
	bool hex4(uint32_t& v) {
		if (at + 4 > t.size()) return fail("a \\u cut short");
		v = 0;
		for (int i = 0; i < 4; ++i) {
			const char c = t[at++];
			v <<= 4;
			if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
			else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
			else return fail("not a hexadecimal digit");
		}
		return true;
	}
	bool string(std::string& out) {
		++at;                                      // the quote
		for (;;) {
			if (at >= t.size()) return fail("a text without its end");
			const char c = t[at++];
			if (c == '"') return true;
			if ((unsigned char)c < 0x20) return fail("a control character in a text");
			if (c != '\\') {
				out += c;
				continue;
			}
			if (at >= t.size()) return fail("a text without its end");
			const char e = t[at++];
			switch (e) {
			case '"': out += '"'; break;
			case '\\': out += '\\'; break;
			case '/': out += '/'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case 'n': out += '\n'; break;
			case 'r': out += '\r'; break;
			case 't': out += '\t'; break;
			case 'u': {
				uint32_t c1 = 0;
				if (!hex4(c1)) return false;
				// Half of a pair: the other half follows, or the letter is none.
				if (c1 >= 0xD800 && c1 < 0xDC00 && t.substr(at, 2) == "\\u") {
					at += 2;
					uint32_t c2 = 0;
					if (!hex4(c2)) return false;
					if (c2 >= 0xDC00 && c2 < 0xE000) c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
					else c1 = 0xFFFD;
				} else if (c1 >= 0xD800 && c1 < 0xE000) {
					c1 = 0xFFFD;
				}
				utf8(out, c1);
				break;
			}
			default: return fail("an unknown escape in a text");
			}
		}
	}
	bool value(Json& v, int depth) {
		if (depth >= kDeepest) return fail("nested too deep");
		space();
		if (at >= t.size()) return fail("nothing where a value should be");
		const char c = t[at];
		if (c == '{') {
			v.kind = Json::Kind::Object;
			++at;
			space();
			if (at < t.size() && t[at] == '}') {
				++at;
				return true;
			}
			for (;;) {
				space();
				if (at >= t.size() || t[at] != '"') return fail("a field without a name");
				std::string name;
				if (!string(name)) return false;
				space();
				if (at >= t.size() || t[at] != ':') return fail("a field without a colon");
				++at;
				Json item;
				if (!value(item, depth + 1)) return false;
				v.names.push_back(std::move(name));
				v.values.push_back(std::move(item));
				space();
				if (at < t.size() && t[at] == ',') {
					++at;
					continue;
				}
				if (at < t.size() && t[at] == '}') {
					++at;
					return true;
				}
				return fail("an object without its end");
			}
		}
		if (c == '[') {
			v.kind = Json::Kind::Array;
			++at;
			space();
			if (at < t.size() && t[at] == ']') {
				++at;
				return true;
			}
			for (;;) {
				Json item;
				if (!value(item, depth + 1)) return false;
				v.items.push_back(std::move(item));
				space();
				if (at < t.size() && t[at] == ',') {
					++at;
					continue;
				}
				if (at < t.size() && t[at] == ']') {
					++at;
					return true;
				}
				return fail("an array without its end");
			}
		}
		if (c == '"') {
			v.kind = Json::Kind::String;
			return string(v.string);
		}
		if (c == 't') {
			v.kind = Json::Kind::Bool;
			v.boolean = true;
			return word("true");
		}
		if (c == 'f') {
			v.kind = Json::Kind::Bool;
			return word("false");
		}
		if (c == 'n') return word("null");
		if (c == '-' || (c >= '0' && c <= '9')) {
			// JSON's own form: a sign, digits, a fraction, an exponent.
			const size_t from = at;
			if (t[at] == '-') ++at;
			const size_t digits = at;
			while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
			if (at == digits) return fail("a number without digits");
			if (at < t.size() && t[at] == '.') {
				++at;
				const size_t fraction = at;
				while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
				if (at == fraction) return fail("a number without digits after its point");
			}
			if (at < t.size() && (t[at] == 'e' || t[at] == 'E')) {
				++at;
				if (at < t.size() && (t[at] == '+' || t[at] == '-')) ++at;
				const size_t exponent = at;
				while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
				if (at == exponent) return fail("a number without digits in its exponent");
			}
			v.kind = Json::Kind::Number;
			v.number = parse_number(t.substr(from, at - from));
			if (!std::isfinite(v.number)) v.number = 0;
			return true;
		}
		return fail("not a value");
	}
};

void quote(std::string& to, const std::string& s) {
	to += '"';
	for (const char c : s) {
		switch (c) {
		case '"': to += "\\\""; break;
		case '\\': to += "\\\\"; break;
		case '\n': to += "\\n"; break;
		case '\r': to += "\\r"; break;
		case '\t': to += "\\t"; break;
		default:
			if ((unsigned char)c < 0x20) {
				char e[8];
				std::snprintf(e, sizeof e, "\\u%04x", (unsigned)(unsigned char)c);
				to += e;
			} else {
				to += c;
			}
		}
	}
	to += '"';
}

void write(std::string& to, const Json& v) {
	switch (v.kind) {
	case Json::Kind::Null: to += "null"; break;
	case Json::Kind::Bool: to += v.boolean ? "true" : "false"; break;
	case Json::Kind::Number:
		// The shortest text that reads back as the same number (a fixed count of decimals lost the
		// small ones, and wrote -0 as 0: found by the fuzzer). JSON has no infinity: what reads as
		// one (1e999) is written so.
		if (std::isnan(v.number)) {
			to += "null";
		} else if (std::isinf(v.number)) {
			to += v.number < 0 ? "-1e999" : "1e999";
		} else if (std::floor(v.number) == v.number && std::fabs(v.number) < 1e15 && !(v.number == 0 && std::signbit(v.number))) {
			to += std::to_string((long long)v.number);
		} else {
			char text[64];
			const auto [end, error] = std::to_chars(text, text + sizeof text, v.number);
			to.append(text, error == std::errc() ? end : text);
		}
		break;
	case Json::Kind::String: quote(to, v.string); break;
	case Json::Kind::Array:
		to += '[';
		for (size_t i = 0; i < v.items.size(); ++i) {
			if (i) to += ',';
			write(to, v.items[i]);
		}
		to += ']';
		break;
	case Json::Kind::Object:
		to += '{';
		for (size_t i = 0; i < v.names.size(); ++i) {
			if (i) to += ',';
			quote(to, v.names[i]);
			to += ':';
			write(to, v.values[i]);
		}
		to += '}';
		break;
	}
}

}  // namespace

Json Json::text(std::string s) {
	Json j;
	j.kind = Kind::String;
	j.string = std::move(s);
	return j;
}

Json Json::of(double n) {
	Json j;
	j.kind = Kind::Number;
	j.number = n;
	return j;
}

Json Json::yes_no(bool b) {
	Json j;
	j.kind = Kind::Bool;
	j.boolean = b;
	return j;
}

Json Json::array() {
	Json j;
	j.kind = Kind::Array;
	return j;
}

Json Json::object() {
	Json j;
	j.kind = Kind::Object;
	return j;
}

const Json& Json::operator[](std::string_view name) const {
	if (kind != Kind::Object) return none();
	for (size_t i = 0; i < names.size(); ++i)
		if (names[i] == name) return values[i];
	return none();
}

Json& Json::set(std::string name, Json value) {
	kind = Kind::Object;
	for (size_t i = 0; i < names.size(); ++i)
		if (names[i] == name) {
			values[i] = std::move(value);
			return *this;
		}
	names.push_back(std::move(name));
	values.push_back(std::move(value));
	return *this;
}

Json& Json::push(Json value) {
	kind = Kind::Array;
	items.push_back(std::move(value));
	return *this;
}

std::string Json::dump() const {
	std::string s;
	write(s, *this);
	return s;
}

bool parse_json(std::string_view text, Json& out, std::string* error) {
	out = Json();
	if (text.size() > kLongest) {
		if (error) *error = "too long";
		return false;
	}
	Reader r(text);
	Json v;
	bool ok = r.value(v, 0);
	if (ok) {
		r.space();
		if (r.at != text.size()) ok = r.fail("more after the value");
	}
	if (!ok) {
		if (error) *error = r.why;
		return false;
	}
	out = std::move(v);
	return true;
}

}  // namespace arietta
