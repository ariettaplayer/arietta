// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// After what CUETools (GPL-2.0-or-later) and whipper read and work out, as their sources show;
// written anew here.
#include "engine/accuraterip.h"

#include <algorithm>
#include <cstdio>
#include <map>

namespace arietta {

namespace {

constexpr int64_t kSkip = 5 * kCdSectorFrames;   // 2940: five sectors

uint32_t le32(const uint8_t* p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int digit_sum(int n) {
	int s = 0;
	for (; n > 0; n /= 10) s += n % 10;
	return s;
}

}  // namespace

AccurateRipId accuraterip_id(const CdToc& toc) {
	AccurateRipId id;
	uint32_t n = 0;
	for (const CdTocTrack& t : toc.tracks) {
		if (!t.audio) continue;
		id.id1 += (uint32_t)t.start;
		id.id2 += (uint32_t)std::max<int32_t>(t.start, 1) * ++n;
	}
	id.tracks = (int)n;
	// The lead-out of the whole disc, a data session included.
	id.id1 += (uint32_t)toc.leadout;
	id.id2 += (uint32_t)std::max<int32_t>(toc.leadout, 1) * ++n;
	// FreeDB's number counts every track.
	int sum = 0;
	for (const CdTocTrack& t : toc.tracks) sum += digit_sum(t.start / 75 + 2);
	const int32_t first = toc.tracks.empty() ? 0 : toc.tracks.front().start;
	id.cddb = (uint32_t)((sum % 255) << 24) + (uint32_t)((toc.leadout / 75 - first / 75) << 8) + (uint32_t)toc.tracks.size();
	return id;
}

std::string AccurateRipId::text() const {
	char s[64];
	std::snprintf(s, sizeof s, "%03d-%08x-%08x-%08x", tracks, id1, id2, cddb);
	return s;
}

std::string AccurateRipId::url() const {
	char s[160];
	std::snprintf(s, sizeof s, "http://www.accuraterip.com/accuraterip/%x/%x/%x/dBAR-%s.bin", id1 & 15, id1 >> 4 & 15, id1 >> 8 & 15, text().c_str());
	return s;
}

std::vector<AccurateRipPressing> parse_accuraterip(const std::string& data, const AccurateRipId& id) {
	std::vector<AccurateRipPressing> out;
	const auto* p = (const uint8_t*)data.data();
	size_t at = 0;
	while (at + 13 <= data.size()) {
		const int count = p[at];
		const uint32_t id1 = le32(p + at + 1), id2 = le32(p + at + 5), cddb = le32(p + at + 9);
		const size_t need = 13 + (size_t)count * 9;
		if (count == 0 || at + need > data.size()) break;
		if (count == id.tracks && id1 == id.id1 && id2 == id.id2 && cddb == id.cddb) {
			AccurateRipPressing pressing;
			for (int t = 0; t < count; ++t) {
				const uint8_t* e = p + at + 13 + (size_t)t * 9;
				pressing.push_back({e[0], le32(e + 1), le32(e + 5)});
			}
			out.push_back(std::move(pressing));
		}
		at += need;
	}
	return out;
}

AccurateRipSum::AccurateRipSum(int64_t frames, bool first, bool last) : from_(first ? kSkip : 0), to_(last ? frames - kSkip : frames) {}

void AccurateRipSum::add(const uint8_t* samples, size_t frames) {
	for (size_t i = 0; i < frames; ++i) {
		const int64_t place = ++at_;
		if (place < from_ || place > to_) continue;
		const uint64_t product = (uint64_t)le32(samples + i * 4) * (uint64_t)(uint32_t)place;
		v1_ += (uint32_t)product;
		v2_ += (uint32_t)product + (uint32_t)(product >> 32);
	}
}

AccurateRipCrc accuraterip_crc(const uint8_t* samples, int64_t frames, bool first, bool last) {
	AccurateRipSum sum(frames, first, last);
	sum.add(samples, (size_t)frames);
	return sum.crc();
}

uint32_t accuraterip_crc450(const uint8_t* sector) {
	uint32_t crc = 0;
	for (uint32_t j = 0; j < (uint32_t)kCdSectorFrames; ++j) crc += le32(sector + j * 4) * (j + 1);
	return crc;
}

AccurateRipMatch accuraterip_match(const std::vector<AccurateRipPressing>& pressings, size_t track, const AccurateRipCrc& crc) {
	AccurateRipMatch m;
	m.pressings = (int)pressings.size();
	for (const AccurateRipPressing& p : pressings) {
		if (track >= p.size() || p[track].confidence == 0) continue;
		const AccurateRipEntry& e = p[track];
		m.asked = true;
		m.total += e.confidence;
		if (e.crc == crc.v2) {
			m.confidence += e.confidence;
			m.v2 = true;
		} else if (e.crc == crc.v1) m.confidence += e.confidence;
	}
	return m;
}

std::vector<AccurateRipOffset> accuraterip_offsets(const std::vector<AccurateRipPressing>& pressings, const std::vector<std::vector<uint8_t>>& around, int reach) {
	std::map<int, AccurateRipOffset> votes;
	int usable = 0;
	for (size_t t = 0; t < around.size(); ++t) {
		const std::vector<uint8_t>& w = around[t];
		if (w.size() < (size_t)(2 * reach + kCdSectorFrames) * 4) continue;
		std::map<uint32_t, int> wanted;             // the sector's checksums, and how many rips came to each
		for (const AccurateRipPressing& p : pressings)
			if (t < p.size() && p[t].crc450 != 0 && p[t].confidence > 0) wanted[p[t].crc450] += p[t].confidence;
		if (wanted.empty()) continue;
		++usable;
		for (int o = -reach; o <= reach; ++o) {
			const auto x = wanted.find(accuraterip_crc450(w.data() + (size_t)(reach + o) * 4));
			if (x == wanted.end()) continue;
			AccurateRipOffset& v = votes[o];
			v.offset = o;
			++v.tracks;
			v.confidence += x->second;
		}
	}
	std::vector<AccurateRipOffset> out;
	for (const auto& [o, v] : votes)
		if (v.tracks >= 2 || usable == 1) out.push_back(v);
	std::stable_sort(out.begin(), out.end(), [](const AccurateRipOffset& a, const AccurateRipOffset& b) {
		return a.tracks != b.tracks ? a.tracks > b.tracks : a.confidence > b.confidence;
	});
	return out;
}

}  // namespace arietta
