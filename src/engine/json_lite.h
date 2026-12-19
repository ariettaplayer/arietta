// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// JSON as devices on the network speak it (Google Cast: cast.h): read into values of any
// shape, and written from them. What arrives is somebody else's text: nesting is bounded, and
// what is not JSON is refused as a whole, never half read.
#include <string>
#include <cstddef>
#include <string_view>
#include <vector>

namespace arietta {

struct Json {
	enum class Kind { Null, Bool, Number, String, Array, Object };
	Kind kind = Kind::Null;
	bool boolean = false;
	double number = 0;
	std::string string;
	std::vector<Json> items;                                   // of an array
	// Of an object, in their order: the names and their values side by side (a pair would want
	// this type whole before it is).
	std::vector<std::string> names;
	std::vector<Json> values;

	static Json text(std::string s);
	static Json of(double n);
	static Json yes_no(bool b);
	static Json array();
	static Json object();

	bool is_null() const { return kind == Kind::Null; }
	bool is_object() const { return kind == Kind::Object; }
	bool is_array() const { return kind == Kind::Array; }
	// A field of an object (the first of that name), or a null value for anything else.
	const Json& operator[](std::string_view name) const;
	// The value as text or a number, or `otherwise` where it is not of that kind.
	std::string str(std::string otherwise = {}) const { return kind == Kind::String ? string : otherwise; }
	double num(double otherwise = 0) const { return kind == Kind::Number ? number : otherwise; }

	Json& set(std::string name, Json value);                 // a field, replacing one of that name
	Json& push(Json value);                                  // an item of an array

	// As text on one line; numbers without a fraction as whole numbers, others with what they need.
	std::string dump() const;
};

// Reads one JSON value that is the whole of `text` (white space around it aside). False, with
// the reason, for anything else, for nesting deeper than 64, and for text longer than 16 MiB.
// `longest` allows more for text of this computer's own (a queue of a whole library).
bool parse_json(std::string_view text, Json& out, std::string* error = nullptr, size_t longest = 16u << 20);

}  // namespace arietta
