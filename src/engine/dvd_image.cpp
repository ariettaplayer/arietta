// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dvd_image.h"

#include <fstream>
#include <string_view>

namespace arietta {
namespace {
constexpr int64_t sector = 2048;
using Bytes = std::string_view;

uint32_t be(Bytes b, size_t at, size_t n = 4) {
	uint32_t v = 0;
	for (size_t i = 0; i < n; ++i) v = (v << 8) | (unsigned char)b[at + i];
	return v;
}

// ISO 9660 stores both byte orders. Use the big-endian copies of extent and length.
DvdPart extent(Bytes row) {
	const int64_t start = sector * be(row, 6);
	return {start, start + be(row, 14)};
}

struct Image {
	std::ifstream file;
	int64_t size;

	std::string read(DvdPart part) {
		const int64_t count = part.end - part.start;
		if (part.start < 0 || part.end > size || count <= 0 || count > 1024 * 1024) return {};
		std::string bytes((size_t)count, 0);
		if (!file.seekg(part.start).read(bytes.data(), count)) return {};
		return bytes;
	}

	// Directory records may not straddle a sector. A large file can have several records.
	DvdPart find(Bytes directory, Bytes name, bool folder = false) const {
		DvdPart found{};
		for (size_t p = 0; p < directory.size();) {
			const size_t n = (unsigned char)directory[p];
			if (!n) {
				p += sector - p % sector;
				continue;
			}
			if (n < 34 || n > directory.size() - p || p % sector + n > sector) return {};
			const Bytes row = directory.substr(p, n);
			p += n;
			const size_t len = (unsigned char)row[32];
			if (len > n - 33) return {};
			const Bytes id = row.substr(33, len);
			if (id.substr(0, id.find(';')) != name) continue;
			if (bool(row[25] & 2) != folder || row[1] || row[26] || row[27]) return {};
			const auto part = extent(row);
			if (part.end > size || part.start >= part.end) return {};
			if (!found.end) found = part;
			else if (found.end == part.start) found.end = part.end;
			else return {};
			if (!(row[25] & 0x80)) return found;
		}
		return {};
	}
};

// Subdivide only within the title data, never into another file in the image.
bool append(std::vector<DvdPart>& out, DvdPart data, uint32_t first, uint32_t last) {
	const int64_t start = data.start + sector * first, end = data.start + sector * (1LL + last);
	if (first > last || end > data.end || (!out.empty() && start < out.back().end)) return false;
	out.push_back({start, end});
	return true;
}

// DVD-Audio, one track and one audio cell per title. ATS_PGCI offsets are relative
// to the directory of titles. The cell's sectors count across the AOB file splits.
std::vector<DvdPart> audio_titles(Bytes info, DvdPart data) {
	if (info.size() < 0xd0 || !info.starts_with("DVDAUDIO-ATS")) return {};
	const int64_t offset = sector * be(info, 0xcc);
	if (offset < sector || offset + 8 > (int64_t)info.size()) return {};
	const Bytes table = info.substr((size_t)offset);
	const unsigned count = be(table, 0, 2);
	if (!count || count > 99 || 8 + 8 * count > table.size()) return {};
	std::vector<DvdPart> out;
	for (unsigned i = 0; i < count; ++i) {
		const size_t p = be(table, 12 + i * 8);
		if (p > table.size() - 16 || table[p + 2] != 1 || table[p + 3] != 1) return {};
		const size_t cell = be(table, p + 12, 2);
		if (cell < 16 || cell > table.size() - p - 12) return {};
		if (!append(out, data, be(table, p + cell + 4), be(table, p + cell + 8))) return {};
	}
	return out;
}

// DVD-Video, a single program chain. Group contiguous playback cells by program.
// Multiple angles or branches would require a navigation engine.
std::vector<DvdPart> video_programs(Bytes info, DvdPart data) {
	if (info.size() < 0xd0 || !info.starts_with("DVDVIDEO-VTS")) return {};
	const int64_t offset = sector * be(info, 0xcc);
	if (offset < sector || offset + 16 > (int64_t)info.size() || be(info, offset, 2) != 1) return {};
	const int64_t chain = offset + be(info, offset + 12);
	if (chain + 236 > (int64_t)info.size()) return {};
	const Bytes pgc = info.substr((size_t)chain);
	const unsigned programs = (unsigned char)pgc[2], cells = (unsigned char)pgc[3];
	const size_t map = be(pgc, 230, 2), playback = be(pgc, 232, 2);
	if (!programs || programs > cells || map < 236 || map + programs > pgc.size() ||
	    playback < 236 || playback + 24 * cells > pgc.size()) return {};
	std::vector<DvdPart> out;
	for (unsigned i = 0; i < programs; ++i) {
		const unsigned begin = (unsigned char)pgc[map + i];
		const unsigned end = i + 1 < programs ? (unsigned char)pgc[map + i + 1] : cells + 1;
		if (!begin || end <= begin || end > cells + 1) return {};
		uint32_t first = 0, last = 0;
		for (unsigned c = begin; c < end; ++c) {
			const size_t at = playback + (c - 1) * 24;
			const uint32_t start = be(pgc, at + 8);
			if ((pgc[at] & 0xf0) || (c != begin && start != last + 1LL)) return {};
			if (c == begin) first = start;
			last = be(pgc, at + 20);
			if (last < start) return {};
		}
		if (!append(out, data, first, last)) return {};
	}
	return out;
}
}  // namespace

std::vector<DvdPart> dvd_parts(const std::string& path) {
	Image image{std::ifstream(path, std::ios::binary | std::ios::ate), 0};
	if (!image.file) return {};
	image.size = image.file.tellg();
	const auto volume = image.read({16 * sector, 17 * sector});
	if (!volume.starts_with("\1CD001\1") || be(volume, 130, 2) != sector) return {};
	const auto root = image.read(extent(Bytes(volume).substr(156)));
	for (bool audio : {true, false}) {
		const auto dir = image.read(image.find(root, audio ? "AUDIO_TS" : "VIDEO_TS", true));
		const std::string prefix = audio ? "ATS_01_" : "VTS_01_";
		const auto info = image.read(image.find(dir, prefix + "0.IFO"));
		if (info.empty()) continue;
		DvdPart data{};
		for (int n = 1; n <= 9; ++n) {
			const auto piece = image.find(dir, prefix + std::to_string(n) + (audio ? ".AOB" : ".VOB"));
			if (!piece.end) break;
			if (n == 1) data = piece;
			else if (data.end == piece.start) data.end = piece.end;
			else return {};
		}
		auto parts = audio ? audio_titles(info, data) : video_programs(info, data);
		for (auto& part : parts) part.audio = audio;
		return parts;
	}
	return {};
}
}  // namespace arietta
