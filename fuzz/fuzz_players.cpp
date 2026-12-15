// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Other players' records: Rhythmbox's two files, iTunes' list, addresses, and a database read as
// a player's record. The first byte says which.
#include "fuzz_common.h"
#include "library/player_import.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size == 0) return 0;
	const std::string_view rest = fuzz::text(data + 1, size - 1);
	switch (data[0] % 4) {
	case 0: {
		// The songs, then (after a zero byte) the playlists.
		const size_t zero = rest.find('\0');
		parse_rhythmdb(rest.substr(0, zero), zero == std::string_view::npos ? std::string_view() : rest.substr(zero + 1));
		break;
	}
	case 1:
		parse_itunes_xml(rest);
		break;
	case 2:
		path_of_url(rest);
		break;
	default:
		try {
			read_player(fuzz::as_file(".db", data + 1, size - 1));
		} catch (const ImportError&) {
		}
		break;
	}
	return 0;
}
