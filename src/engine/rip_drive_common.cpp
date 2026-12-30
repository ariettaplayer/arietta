// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What every build has of rip_drive.h, with or without libcdio.
#include "engine/rip_drive.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>

namespace arietta {

namespace {

int bcd(uint8_t v, bool& ok) {
	if ((v >> 4) > 9 || (v & 15) > 9) ok = false;
	return (v >> 4) * 10 + (v & 15);
}

// CRC-16 with the polynomial x^16 + x^12 + x^5 + 1, as the Q sub-channel carries it (inverted).
uint16_t crc16(const uint8_t* data, int n) {
	uint16_t crc = 0;
	for (int i = 0; i < n; ++i) {
		crc ^= (uint16_t)(data[i] << 8);
		for (int b = 0; b < 8; ++b) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
	}
	return crc;
}

}  // namespace

std::string DriveIdentity::name() const {
	std::string out = vendor;
	for (const std::string* part : {&model, &revision})
		if (!part->empty()) out += (out.empty() ? "" : " ") + *part;
	return out;
}

SubQ parse_subq(const uint8_t q[12]) {
	SubQ out;
	out.control = q[0] >> 4;
	if (!q[10] && !q[11]) {
		// Some drives leave the check out (zeros): then the first byte is believed.
		if ((q[0] & 15) != 1) return out;
	} else {
		// Where the check is there it must agree. A Q that agrees as it came is the disc's,
		// whatever kind it is (the catalogue number and ISRC come in Qs of other kinds). One
		// that does not may have a first byte of the drive's own, while the other nine and the
		// check are the disc's: one drive seen here put its table of contents' "copy permitted"
		// into the control bits of every sector of a track, and at one place gave first bytes
		// that changed from read to read, the kind of Q among them. The disc's first byte is
		// then the one under which the check agrees (of a position, the only kind worked out).
		const uint16_t stored = (uint16_t)(~((q[10] << 8) | q[11]));
		if (crc16(q, 10) == stored) {
			if ((q[0] & 15) != 1) return out;
		} else {
			uint8_t mine[10];
			std::memcpy(mine, q, 10);
			bool agrees = false;
			for (int control = q[0] >> 4, tried = 0; tried < 16 && !agrees; ++tried, control = (control + 1) & 15) {
				mine[0] = (uint8_t)(control << 4 | 1);
				if (crc16(mine, 10) == stored) {
					agrees = true;
					out.control = control;
				}
			}
			if (!agrees) return out;
		}
	}
	bool ok = true;
	out.track = q[1] == 0xaa ? 0xaa : bcd(q[1], ok);
	out.index = bcd(q[2], ok);
	const int32_t rel = (bcd(q[3], ok) * 60 + bcd(q[4], ok)) * 75 + bcd(q[5], ok);
	out.relative = out.index == 0 ? -rel : rel;
	out.absolute = (bcd(q[7], ok) * 60 + bcd(q[8], ok)) * 75 + bcd(q[9], ok) - kCdLeadIn;
	out.ok = ok;
	return out;
}

size_t cdtext_bytes(const uint8_t* reply, size_t held) {
	if (held < 4) return 0;
	const size_t said = (size_t)reply[0] << 8 | reply[1];   // counts the bytes after these two
	if (said <= 2) return 0;
	const size_t bytes = std::min(said - 2, held - 4);
	return bytes - bytes % 18;
}

std::string ReadWay::words() const {
	std::string out = by == By::ReadCd ? "READ CD" : by == By::ReadCdda ? "READ CD-DA" : "the system's own reading";
	out += ", " + std::to_string(sectors) + (sectors == 1 ? " sector" : " sectors") + " a read";
	return out + (c2 ? ", error pointers in " + std::to_string(c2) + " bytes" : std::string(", no error pointers"));
}

std::vector<ReadWay> read_ways() {
	using By = ReadWay::By;
	return {
		{By::ReadCd, 294, 16, false}, {By::ReadCd, 296, 16, false}, {By::ReadCd, 294, 1, false}, {By::ReadCd, 296, 1, false},
		{By::ReadCd, 0, 16, false},   {By::ReadCd, 0, 1, false},    {By::ReadCdda, 0, 16, false}, {By::System, 0, 16, false},
	};
}

int answer_bytes(const ReadWay& way, bool c2, bool q) { return kCdSectorBytes + (c2 ? way.c2 : 0) + (q ? 16 : 0); }

void take_apart(const uint8_t* answer, int count, const ReadWay& way, uint8_t* audio, uint8_t* c2, uint8_t* q) {
	const int each = answer_bytes(way, c2, q);
	for (int i = 0; i < count; ++i) {
		const uint8_t* const at = answer + (size_t)i * each;
		std::memcpy(audio + (size_t)i * kCdSectorBytes, at, kCdSectorBytes);
		// (The Q's 16 bytes: its 12, and four to fill up.)
		const uint8_t* const q_at = at + kCdSectorBytes + (c2 && !way.q_first ? way.c2 : 0);
		if (q) std::memcpy(q + (size_t)i * 12, q_at, 12);
		if (!c2) continue;
		const uint8_t* const p = at + kCdSectorBytes + (q && way.q_first ? 16 : 0);
		uint8_t* const out = c2 + (size_t)i * kCdC2Bytes;
		if (way.c2 != 296) {
			std::memcpy(out, p, kCdC2Bytes);
			continue;
		}
		// The byte over all of them comes in front (MMC) or, on some drives, behind: it is told by
		// what it says. Where both fit (a flag in the sector's first byte or in its last two looks like
		// such a byte), what either way flags is flagged; where neither fits, nothing is known of the
		// sector, so all of it is.
		const auto over = [&](const uint8_t* bits) {
			uint8_t any = 0;
			for (int b = 0; b < kCdC2Bytes; ++b) any |= bits[b];
			return any;
		};
		const auto fits = [](uint8_t said, uint8_t any) { return (said != 0) == (any != 0); };
		const bool front = fits(p[0], over(p + 2)) && p[1] == 0, behind = fits(p[kCdC2Bytes], over(p)) && p[kCdC2Bytes + 1] == 0;
		if (!front && !behind) std::memset(out, 0xff, kCdC2Bytes);
		else
			for (int b = 0; b < kCdC2Bytes; ++b) out[b] = (uint8_t)((front ? p[b + 2] : 0) | (behind ? p[b] : 0));
	}
}

bool q_skew_of(RipDrive& drive, int& skew) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	if (tracks.empty()) return false;
	const bool pointers = drive.way().c2 > 0 && drive.c2();
	const int n = std::max(1, drive.largest_read()), piece = std::clamp(drive.way().sectors, 1, n);
	std::vector<uint8_t> audio((size_t)n * kCdSectorBytes), c2((size_t)n * kCdC2Bytes), q((size_t)n * 12);
	const int32_t first = tracks.front().start, last = tracks.back().end;
	std::map<int32_t, int> seen;
	int ok = 0;
	for (int32_t at : {first + 75, first + (last - first) / 2, last - 150 - n}) {
		if (at < first || at + n > last) continue;
		bool came = true;
		for (int i = 0; i < n && came; i += piece) {
			// (A place it takes seconds over says nothing, and is left with that read.)
			const double asked = drive.clock();
			came = drive.read_audio(at + i, std::min(piece, n - i), audio.data() + (size_t)i * kCdSectorBytes, pointers ? c2.data() : nullptr, q.data() + (size_t)i * 12, nullptr) &&
			       drive.clock() - asked < 2;
		}
		if (!came) continue;
		for (int i = 0; i < n; ++i) {
			const SubQ sq = parse_subq(q.data() + (size_t)i * 12);
			if (!sq.ok) continue;
			++ok;
			++seen[sq.absolute - (at + i)];
		}
	}
	int most = 0;
	for (auto [off, times] : seen)
		if (times > most) {
			most = times;
			skew = off;
		}
	return ok >= 20 && most * 10 >= ok * 9;
}

void note_slow(std::map<int32_t, bool>& slow, int32_t lsn, int count, const uint8_t* audio) {
	for (int i = 0; i < count; ++i) {
		const uint8_t* const sector = audio + (size_t)i * kCdSectorBytes;
		slow[lsn + i] |= std::any_of(sector, sector + kCdSectorBytes, [](uint8_t b) { return b != 0; });
	}
}

}  // namespace arietta
