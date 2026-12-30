// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The rule language (what is typed for a playlist that keeps itself), read without the library
// and with playlists at hand: a few of fixed rules, and "x", whose rule is the text itself (so
// "in x" reads it again within itself, which must end).
#include "library/query.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string text(fuzz::text(data, size));
	TrackQuery query;
	QueryError error;
	parse_query(text, 1765000000, query, &error);
	RuleContext context;
	context.playlist = [&](const std::string& name, int64_t& id, std::string& rule) -> int {
		id = name.empty() ? 0 : name[0];
		if (name == "a") return 1;
		if (name == "b") rule = "rated order by random limit 2 hours";
		else if (name == "c") rule = "in b or in c";
		else if (name == "d") rule = "in a and tag mood is calm order by length limit 3";
		else if (name == "x") rule = text;
		else return 0;
		return 2;
	};
	parse_query(text, 1765000000, query, &error, &context);
	context.self = 'x';
	parse_query(text, 1765000000, query, &error, &context);
	rule_text(text);
	return 0;
}
