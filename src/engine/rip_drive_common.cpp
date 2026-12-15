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

bool q_skew_of(RipDrive& drive, int& skew) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	if (tracks.empty()) return false;
	const bool pointers = drive.c2();
	const int n = std::max(1, drive.largest_read());
	std::vector<uint8_t> audio((size_t)n * kCdSectorBytes), c2((size_t)n * kCdC2Bytes), q((size_t)n * 12);
	const int32_t first = tracks.front().start, last = tracks.back().end;
	std::map<int32_t, int> seen;
	int ok = 0;
	for (int32_t at : {first + 75, first + (last - first) / 2, last - 150 - n}) {
		if (at < first || at + n > last) continue;
		if (!drive.read_audio(at, n, audio.data(), pointers ? c2.data() : nullptr, q.data(), nullptr)) continue;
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

}  // namespace arietta
