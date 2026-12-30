// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// After what CUETools (GPL-2.0-or-later) asks and works out, as its sources show; written anew.
#include "engine/ctdb.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace arietta {

namespace {

constexpr int64_t kStride = 5880;   // frames: ten sectors

const std::array<uint32_t, 256>& crc_table() {
	static const std::array<uint32_t, 256> table = [] {
		std::array<uint32_t, 256> t{};
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i;
			for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
		return t;
	}();
	return table;
}

// The value of an attribute in a tag's text (`name="..."`), "" where it is not there.
std::string attribute(std::string_view tag, std::string_view name) {
	size_t at = 0;
	while ((at = tag.find(name, at)) != std::string_view::npos) {
		const bool starts = at > 0 && (tag[at - 1] == ' ' || tag[at - 1] == '\t' || tag[at - 1] == '\n' || tag[at - 1] == '\r');
		const size_t eq = at + name.size();
		if (starts && eq + 1 < tag.size() && tag[eq] == '=' && (tag[eq + 1] == '"' || tag[eq + 1] == '\'')) {
			const char quote = tag[eq + 1];
			const size_t end = tag.find(quote, eq + 2);
			if (end == std::string_view::npos) return {};
			return std::string(tag.substr(eq + 2, end - eq - 2));
		}
		at = eq;
	}
	return {};
}

bool hex32(std::string_view s, uint32_t& out) {
	if (s.empty() || s.size() > 8) return false;
	uint32_t v = 0;
	for (const char c : s) {
		int d;
		if (c >= '0' && c <= '9') d = c - '0';
		else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
		else return false;
		v = v << 4 | (uint32_t)d;
	}
	out = v;
	return true;
}

int number(const std::string& s) {
	if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789") != std::string::npos) return 0;
	return std::atoi(s.c_str());
}

}  // namespace

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t bytes) {
	const auto& t = crc_table();
	crc ^= 0xffffffffu;
	for (size_t i = 0; i < bytes; ++i) crc = t[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
	return crc ^ 0xffffffffu;
}

std::string ctdb_toc(const CdToc& toc) {
	std::string out;
	for (const CdTocTrack& t : toc.tracks) out += (t.audio ? "" : "-") + std::to_string(t.start) + ":";
	return out + std::to_string(toc.leadout);
}

std::string ctdb_lookup_url(const CdToc& toc) {
	return "http://db.cuetools.net/lookup2.php?version=3&ctdb=1&fuzzy=1&metadata=none&toc=" + ctdb_toc(toc);
}

std::vector<CtdbEntry> parse_ctdb(const std::string& xml, const std::string& server) {
	std::vector<CtdbEntry> out;
	size_t at = 0;
	while (out.size() < 1000 && (at = xml.find("<entry", at)) != std::string::npos) {
		const size_t end = xml.find('>', at);
		if (end == std::string::npos) break;
		const std::string_view tag(xml.data() + at, end - at);
		at = end;
		CtdbEntry e;
		e.confidence = number(attribute(tag, "confidence"));
		if (!hex32(attribute(tag, "crc32"), e.crc)) continue;
		e.npar = number(attribute(tag, "npar"));
		e.id = number(attribute(tag, "id"));
		e.syndrome = attribute(tag, "syndrome");
		e.toc = attribute(tag, "toc");
		std::string parity = attribute(tag, "hasparity");
		if (!parity.empty() && parity.front() == '/') parity = server + parity;
		if (parity.rfind("http://", 0) == 0 || parity.rfind("https://", 0) == 0) e.parity_url = parity;
		const std::string tracks = attribute(tag, "trackcrcs");
		size_t p = 0;
		while (p < tracks.size() && e.tracks.size() < 100) {
			const size_t q = std::min(tracks.find(' ', p), tracks.size());
			uint32_t v;
			if (q > p) {
				if (!hex32(std::string_view(tracks).substr(p, q - p), v)) {
					e.tracks.clear();
					break;
				}
				e.tracks.push_back(v);
			}
			p = q + 1;
		}
		out.push_back(std::move(e));
	}
	return out;
}

CtdbSpan ctdb_span(const CdToc& toc) {
	CtdbSpan s;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(toc);
	if (tracks.empty()) return s;
	s.music_from = (int64_t)tracks.front().start * kCdSectorFrames;
	s.music_to = (int64_t)tracks.back().end * kCdSectorFrames;
	const int64_t n = s.music_to - s.music_from;
	s.from = s.music_from + kStride;
	s.to = s.music_to - (kStride + n % kStride);
	if (s.to < s.from) s.to = s.from;
	s.strides = (s.to - s.from) / kStride;
	return s;
}

CtdbSum::CtdbSum(const CdToc& toc) : span_(ctdb_span(toc)) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(toc);
	for (size_t i = 0; i < tracks.size(); ++i) {
		int64_t a = (int64_t)tracks[i].start * kCdSectorFrames, b = (int64_t)tracks[i].end * kCdSectorFrames;
		if (i == 0) a = span_.from;
		if (i + 1 == tracks.size()) b = span_.to;
		starts_.push_back(a);
		ends_.push_back(std::max(a, b));
	}
	tracks_.assign(tracks.size(), 0);
}

void CtdbSum::add(int64_t at, const uint8_t* samples, size_t frames) {
	const int64_t end = at + (int64_t)frames;
	auto take = [&](uint32_t& crc, int64_t a, int64_t b) {
		a = std::max(a, at);
		b = std::min(b, end);
		if (b > a) crc = crc32_update(crc, samples + (a - at) * 4, (size_t)(b - a) * 4);
	};
	take(disc_, span_.from, span_.to);
	for (size_t i = 0; i < tracks_.size(); ++i) take(tracks_[i], starts_[i], ends_[i]);
}

int ctdb_track_confidence(const std::vector<CtdbEntry>& entries, size_t track, uint32_t crc) {
	int n = 0;
	for (const CtdbEntry& e : entries)
		if (track < e.tracks.size() && e.tracks[track] == crc) n += e.confidence;
	return n;
}

bool ctdb_tells_place(const uint8_t* samples, size_t frames, const std::vector<int64_t>& changed, int witnesses) {
	constexpr size_t kFarthest = 5880;
	std::vector<bool> out(frames, false);
	for (const int64_t f : changed)
		if (f >= 0 && (size_t)f < frames) out[(size_t)f] = true;
	const auto at = [&](size_t i) {
		uint32_t v;
		std::memcpy(&v, samples + i * 4, 4);
		return v;
	};
	// Where it stops being what it begins with: for any distance up to there the frames before that place are enough.
	size_t first = 0;
	while (first < frames && out[first]) ++first;
	size_t other = first;
	while (other < frames && (out[other] || at(other) == at(first))) ++other;
	if (other >= frames) return false;
	// (Music is told within a few frames. What is not after so many is next to silent, and is not taken for a proof.)
	size_t steps = std::max<size_t>(200000000, 4 * frames);
	for (size_t by = 1; by <= kFarthest; ++by) {
		int seen = 0;
		for (size_t i = other > by ? other - by : 0; i + by < frames && seen < witnesses; ++i) {
			if (steps-- == 0) return false;
			if (!out[i] && !out[i + by] && at(i) != at(i + by)) ++seen;
		}
		if (seen < witnesses) return false;
	}
	return true;
}

}  // namespace arietta
