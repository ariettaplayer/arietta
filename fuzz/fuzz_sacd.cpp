// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// SACD images and DSDIFF files (plain or DST): the first byte says which. Every track read
// (up to a few seconds), and once from its middle; the disc's texts read.
#include <vector>

#include "engine/sacd_source.h"
#include "engine/sacd_text.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size < 1) return 0;
	const bool iso = !(data[0] & 1);
	const std::string path = fuzz::as_file(iso ? ".iso" : ".dff", data + 1, size - 1);
	std::vector<uint8_t> piece(16384);
	const auto play = [&](const TrackRef& ref) {
		try {
			SacdSource source(ref, iso ? SacdSource::Kind::Iso : SacdSource::Kind::Dsdiff);
			size_t total = 0;
			while (total < (4u << 20)) {
				const size_t n = source.read(piece.data(), piece.size());
				if (n == 0) break;
				total += n;
			}
			if (source.seek(source.duration() / 2)) source.read(piece.data(), piece.size());
		} catch (const std::exception&) {
		}
	};
	if (iso) {
		for (const TrackRef::Area area : {TrackRef::Area::Stereo, TrackRef::Area::Multichannel}) {
			const unsigned tracks = SacdSource::iso_track_count(path, area);
			for (unsigned t = 0; t < tracks && t < 4; ++t) {
				TrackRef ref{path, (int)t};
				ref.area = area;
				play(ref);
			}
		}
		SacdDiscText text;
		read_sacd_text(path, text);
	} else {
		play(TrackRef{path});
	}
	return 0;
}
