// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What a station says: what it plays within its
// stream ("StreamTitle='...';"), its "icy-" lines, and the name made from an address. All of
// it comes from anybody on the internet.
#include <string>
#include <string_view>

#include "engine/radio.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string text(fuzz::text(data, size));
	parse_stream_title(text);
	icy_value(text, "icy-name");
	station_name_of(text);
	is_stream_url(text);
	return 0;
}
