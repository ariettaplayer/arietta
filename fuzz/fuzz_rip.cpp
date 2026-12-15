// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What a rip reads from elsewhere: AccurateRip's answer and its list of drives, the CUETools
// database's answer and parity (the decoder runs on whatever syndromes come), and the drive's
// sub-channel and table of contents. The first byte says which.
#include <algorithm>
#include <cstring>

#include "engine/accuraterip.h"
#include "engine/ctdb.h"
#include "engine/ctdb_repair.h"
#include "engine/rip_drive.h"
#include "fuzz_common.h"
#include "library/rip_drives.h"

using namespace arietta;

namespace {

CdToc toc_of(std::vector<int32_t> starts, int32_t leadout) {
	CdToc t;
	for (size_t i = 0; i < starts.size(); ++i) t.tracks.push_back({(int)i + 1, starts[i], true, false});
	t.leadout = leadout;
	return t;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size == 0) return 0;
	const std::string rest(fuzz::text(data + 1, size - 1));
	switch (data[0] % 6) {
	case 0: {
		const CdToc toc = toc_of({0, 1000, 2500}, 4000);
		const std::vector<AccurateRipPressing> p = parse_accuraterip(rest, accuraterip_id(toc));
		for (size_t t = 0; t < 4; ++t) accuraterip_match(p, t, {0x12345678, 0x9abcdef0});
		break;
	}
	case 1: {
		const std::vector<CtdbEntry> e = parse_ctdb(rest);
		for (size_t t = 0; t < 4; ++t) ctdb_track_confidence(e, t, 0x12345678);
		break;
	}
	case 2: {
		uint8_t q[12] = {};
		std::memcpy(q, rest.data(), std::min<size_t>(12, rest.size()));
		parse_subq(q);
		break;
	}
	case 3: {
		int offset = 0, n = 0;
		drive_offset_listed(rest, {"PLEXTOR", "DVDR PX-716A", "1.11"}, offset, &n);
		drive_offset_listed(rest, {"", "16X12 DVD DUAL", ""}, offset);
		break;
	}
	case 4: {
		// A disc of six rows of the code (four in its span), its samples a pattern, places taken
		// as doubtful and parity of the input's choosing: whatever the syndromes, the decoder must
		// not go wrong.
		if (rest.size() < 2) break;
		const int npar = 2 + (uint8_t)rest[0] % 15;
		std::vector<CtdbDoubt> doubtful;
		const size_t places = (uint8_t)rest[1] % 24;
		for (size_t k = 0; k < places && 2 + 3 * k + 3 <= rest.size(); ++k) {
			const uint8_t* b = (const uint8_t*)rest.data() + 2 + 3 * k;  // three bytes a place
			doubtful.push_back({(int64_t)(b[0] | b[1] << 8 | (b[2] & 0x3f) << 16) % (60 * 588 * 2 + 100) - 50, b[2] >> 6});
		}
		const std::string given = rest.substr(std::min(rest.size(), 2 + 3 * places));
		const CdToc toc = toc_of({0, 25}, 60);
		std::vector<uint8_t> audio(60 * 2352);
		for (size_t i = 0; i < audio.size(); ++i) audio[i] = (uint8_t)(i * 31 + (i >> 9));
		CtdbSyndromes ours(toc, npar);
		ours.add(0, audio.data(), audio.size() / 4);
		std::string parity = given;
		parity.resize((size_t)npar * kCtdbStrideWords * 2, '\0');
		const CtdbRepair r = ctdb_plan_repair(ours, parity, doubtful);
		ctdb_mended_crc(toc, 0x12345678, r.fixes);
		break;
	}
	default: {
		// A table of contents as a drive might give it.
		CdToc toc;
		size_t at = 0;
		while (at + 5 <= rest.size() && toc.tracks.size() < 99) {
			int32_t start;
			std::memcpy(&start, rest.data() + at, 4);
			toc.tracks.push_back({(int)toc.tracks.size() + 1, start % 400000, (rest[at + 4] & 1) == 0, (rest[at + 4] & 2) != 0});
			at += 5;
		}
		if (toc.tracks.empty()) break;
		toc.leadout = toc.tracks.back().start + 1000;
		accuraterip_id(toc).url();
		ctdb_toc(toc);
		ctdb_span(toc);
		CtdbSum sum(toc);
		uint8_t frame[4 * 64] = {};
		sum.add(toc.tracks.front().start * 588, frame, 64);
		break;
	}
	}
	return 0;
}
