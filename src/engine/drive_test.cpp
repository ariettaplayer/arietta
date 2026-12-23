// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/drive_test.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "engine/cd_toc.h"

namespace arietta {

std::vector<DriveWay> drive_ways() {
	constexpr int k1x = 176;
	// (24 sectors were the way of rips before 2026-12-23, which the system cut into 16 and 8.)
	return {
		{"16 sectors a read, as the ripper", 0, true, 16, 0, false},
		{"error pointers in 296 bytes", 0, true, 16, 0, false, 296},
		{"without error pointers", 0, false, 16, 0, false},
		{"24 sectors a read", 0, true, 24, 0, false},
		{"8 sectors a read", 0, true, 8, 0, false},
		{"1 sector a read", 0, true, 1, 0, false},
		{"1 sector a read, 296 bytes", 0, true, 1, 0, false, 296},
		{"at 16x", 16 * k1x, true, 16, 0, false},
		{"at 8x", 8 * k1x, true, 16, 0, false},
		{"at 4x", 4 * k1x, true, 16, 0, false},
		{"at 8x without error pointers", 8 * k1x, false, 16, 0, false},
		{"a look elsewhere every 96 sectors", 0, true, 16, 96, false},
		{"as playing reads", 0, false, 24, 0, true},
		{"as the first way, once more", 0, true, 16, 0, false},
	};
}

std::vector<DriveWayResult> test_drive(RipDrive& drive, const std::vector<DriveWay>& ways, int32_t from, int sectors, double most_seconds,
                                       const std::function<void(const DriveWayResult&)>& told) {
	std::vector<DriveWayResult> all;
	std::vector<std::vector<uint8_t>> heard;              // of each way, what came
	std::vector<std::vector<bool>> came;                  // and of which sectors
	const bool pointers = drive.c2();
	// Far from the stretch, on the disc: what is read there empties the drive's memory.
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	const int32_t end = tracks.empty() ? from + sectors : tracks.back().end;
	const int32_t far = from + sectors / 2 < end / 2 ? std::max<int32_t>(0, end - 1200) : 0;
	std::vector<uint8_t> elsewhere((size_t)24 * kCdSectorBytes);
	for (const DriveWay& way : ways) {
		DriveWayResult r;
		r.way = way;
		r.asked = r.missing = sectors;
		std::vector<bool> there((size_t)sectors, false);
		drive.set_speed(way.kbs);
		drive.set_way({ReadWay::By::ReadCd, way.c2 ? way.c2_bytes : 0, way.piece, false});
		for (int i = 0; i < 25; ++i) drive.read_audio(far + i * 24, 24, elsewhere.data(), nullptr, nullptr, nullptr);
		std::vector<uint8_t> got((size_t)sectors * kCdSectorBytes), c2((size_t)way.piece * kCdC2Bytes);
		const bool flags = way.c2 && pointers && !way.as_music;
		const double began = drive.clock();
		int rested = 0;
		for (int at = 0; at < sectors && drive.clock() - began < most_seconds;) {
			if (way.rest_every > 0 && at - rested >= way.rest_every) {
				drive.read_audio(far, 1, elsewhere.data(), nullptr, nullptr, nullptr);
				rested = at;
			}
			const int n = std::min(way.piece, sectors - at);
			uint8_t* const to = got.data() + (size_t)at * kCdSectorBytes;
			const double asked = drive.clock();
			const bool ok = way.as_music ? drive.read_as_music(from + at, n, to) : drive.read_audio(from + at, n, to, flags ? c2.data() : nullptr, nullptr, nullptr);
			const double took = drive.clock() - asked;
			r.longest = std::max(r.longest, took);
			int empty = 0;
			if (ok) {
				r.missing -= n;
				for (int i = 0; i < n; ++i) {
					there[(size_t)(at + i)] = true;
					const uint8_t* d = to + (size_t)i * kCdSectorBytes;
					empty += std::all_of(d, d + kCdSectorBytes, [](uint8_t b) { return b == 0; });
					if (flags) r.flagged += std::any_of(c2.data() + (size_t)i * kCdC2Bytes, c2.data() + (size_t)(i + 1) * kCdC2Bytes, [](uint8_t b) { return b != 0; });
				}
				r.empty += empty;
			} else ++r.refused;
			if (took >= 2) r.slow.push_back({at, took, empty, drive.last_answer()});
			at += n;
			r.sectors = at;
		}
		r.seconds = drive.clock() - began;
		got.resize((size_t)r.sectors * kCdSectorBytes);
		heard.push_back(std::move(got));
		came.push_back(std::move(there));
		if (told) told(r);
		all.push_back(std::move(r));
	}
	drive.set_speed(0);
	drive.set_way({});
	// What most of the ways gave stands for each sector; silence only where nothing else came (a
	// drive that stalls gives it in most ways at the same place).
	for (int i = 0; i < sectors; ++i) {
		const size_t place = (size_t)i * kCdSectorBytes;
		const auto same = [&](size_t a, size_t b) { return std::memcmp(heard[a].data() + place, heard[b].data() + place, kCdSectorBytes) == 0; };
		const auto silent = [&](size_t w) { return std::all_of(heard[w].data() + place, heard[w].data() + place + kCdSectorBytes, [](uint8_t b) { return b == 0; }); };
		std::vector<size_t> there;
		for (size_t w = 0; w < heard.size(); ++w)
			if (came[w][(size_t)i]) there.push_back(w);
		if (there.size() < 2) continue;                    // nothing to compare it with
		for (const size_t w : there) ++all[w].compared;
		const bool one_way = std::all_of(there.begin(), there.end(), [&](size_t w) { return same(w, there.front()); });
		if (one_way) continue;
		std::vector<int> alike(heard.size(), 0);
		int most = 0;
		for (const size_t w : there) {
			if (!silent(w))
				for (const size_t v : there) alike[w] += same(w, v);
			most = std::max(most, alike[w]);
		}
		// Two answers given as often as each other: neither is the measure.
		size_t first = heard.size();
		bool tied = false;
		for (const size_t w : there) {
			if (alike[w] < most) continue;
			if (first == heard.size()) first = w;
			else tied = tied || !same(w, first);
		}
		for (const size_t w : there) tied ? ++all[w].tied : all[w].otherwise += alike[w] < most;
	}
	return all;
}

std::string drive_way_text(const DriveWayResult& r) {
	char line[256];
	const double pace = r.seconds > 0 ? r.sectors / 75.0 / r.seconds : 0;
	std::snprintf(line, sizeof line, "%-34s %4d sectors in %6.1f s (%5.1fx), longest read %5.2f s, stalls %d, empty %d, refused %d, flagged %d", r.way.name.c_str(), r.sectors, r.seconds, pace,
	              r.longest, (int)r.slow.size(), r.empty, r.refused, r.flagged);
	std::string out = line;
	for (size_t i = 0; i < r.slow.size() && i < 6; ++i) {
		std::snprintf(line, sizeof line, "\n    at %4d: %5.2f s, %d empty; %s", r.slow[i].at, r.slow[i].seconds, r.slow[i].empty, r.slow[i].answer.c_str());
		out += line;
	}
	return out;
}

std::string drive_test_words(const std::vector<DriveWayResult>& all) {
	std::string other, missing;
	int tied = 0, compared = 0;
	for (const DriveWayResult& r : all) {
		compared = std::max(compared, r.compared);
		if (r.otherwise > 0) other += "\n  " + r.way.name + ": " + std::to_string(r.otherwise);
		if (r.missing > 0) missing += "\n  " + r.way.name + ": " + std::to_string(r.missing) + " of " + std::to_string(r.asked);
		tied = std::max(tied, r.tied);
	}
	std::string out;
	const auto say = [&](const std::string& words) { out += (out.empty() ? "" : "\n") + words; };
	if (!other.empty()) say("Sectors that came otherwise than in most ways:" + other);
	if (tied > 0) say("Sectors that came differently where no answer came more often than another: " + std::to_string(tied));
	if (compared == 0) say("No sector came in more than one way, so there is nothing to compare.");
	if (!missing.empty())
		say(std::string(compared > 0 && other.empty() && tied == 0 ? "What came in more than one way was the same in each, but not all of it was read" : "Not all of it was read") + "; sectors that did not come:" + missing);
	return out.empty() ? "Every way gave the same audio." : out;
}

}  // namespace arietta
