// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What comes in at the program's door on the network (requests from phones and players), and
// what devices answer when they are asked something.
#include "engine/http_lite.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string s(fuzz::text(data, size));
	HttpRequest request;
	parse_request_head(s, request);
	HttpAnswer answer;
	parse_answer_head(s, answer);
	std::string body;
	bool complete = false;
	http_unchunk(s, body, complete);
	parse_url(s);
	const size_t line = s.find('\n');
	if (line != std::string::npos) join_url(s.substr(0, line), s.substr(line + 1));
	return 0;
}
