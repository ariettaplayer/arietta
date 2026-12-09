// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// AccurateRip: a database of the checksums other people's rips of a pressing came to, kept by
// the makers of dBpoweramp and asked by EAC, CUETools, whipper and others. A rip whose checksum
// of a track is in it has, to the bit, the samples that other drives read from that pressing;
// that is the proof a ripper can give that nothing went wrong.
//
// What is asked is a file named after the disc's table of contents (`AccurateRipId::url`), plain
// HTTP; nothing is sent beyond that name. The answer holds a block for each pressing it knows of
// that table: per track how many rips agreed (the confidence), their checksum, and the checksum
// of one sector of the track (450), by which the read offset of a drive can be found.
//
// Two checksums of a track: v1 (the first, which loses the top half of every product and so
// misses some errors) and v2 (since 2008, which keeps it). The database holds either; both are
// worked out and either may match. The first five sectors of a disc and the last five are left
// out of both, since a drive's offset puts sectors there that it may not read.
//
// Samples are 16-bit stereo, low byte first, as the disc has them, after the drive's offset has
// been made good.
#include <cstdint>
#include <string>
#include <vector>

#include "engine/cd_toc.h"

namespace arietta {

struct AccurateRipId {
	int tracks = 0;                    // audio tracks
	uint32_t id1 = 0, id2 = 0, cddb = 0;
	std::string url() const;           // the address of its file in the database
	std::string text() const;          // "012-0012abcd-00a1b2c3-a50c3e0c"
};
AccurateRipId accuraterip_id(const CdToc& toc);

struct AccurateRipEntry {
	int confidence = 0;
	uint32_t crc = 0;                  // of the track, v1 or v2
	uint32_t crc450 = 0;               // of its sector 450, for finding a drive's offset
};
// One pressing: an entry for each audio track.
using AccurateRipPressing = std::vector<AccurateRipEntry>;

// The answer's blocks for this disc (others are left out). Empty where it is not that file.
std::vector<AccurateRipPressing> parse_accuraterip(const std::string& data, const AccurateRipId& id);

struct AccurateRipCrc {
	uint32_t v1 = 0, v2 = 0;
};

// Both checksums of a track, worked out as its samples come (in pieces of any size).
class AccurateRipSum {
public:
	// `frames`: the track's length; `first`/`last`: it is the disc's first or last audio track.
	AccurateRipSum(int64_t frames, bool first, bool last);
	void add(const uint8_t* samples, size_t frames);
	AccurateRipCrc crc() const { return {v1_, v2_}; }

private:
	int64_t at_ = 0;                   // frames taken so far
	int64_t from_, to_;                // 1-based places that count, inclusive
	uint32_t v1_ = 0, v2_ = 0;
};
AccurateRipCrc accuraterip_crc(const uint8_t* samples, int64_t frames, bool first, bool last);

// The checksum of one sector as the database keeps it for sector 450 of each track: 588 frames.
uint32_t accuraterip_crc450(const uint8_t* sector);

struct AccurateRipMatch {
	bool asked = false;                // there were entries for this track
	bool v2 = false;                   // matched by the v2 checksum (else v1)
	int confidence = 0;                // of the rips that came to this checksum (all pressings)
	int total = 0;                     // of all rips of this track in the database
	int pressings = 0;                 // of the disc in the database
	bool accurate() const { return confidence > 0; }
};
AccurateRipMatch accuraterip_match(const std::vector<AccurateRipPressing>& pressings, size_t track, const AccurateRipCrc& crc);

// The drive's read offset from sector 450 of tracks: `around[t]` holds the frames of track t from
// 450 * 588 - `reach` to 451 * 588 + `reach` as the drive gave them with no offset made good (an
// empty one is passed over). Each offset within the reach for which the sector's checksum is in
// the database counts once per track; the offset found in the most tracks (two at least, or the
// only track there is) is the drive's. False where none is.
bool accuraterip_offset(const std::vector<AccurateRipPressing>& pressings, const std::vector<std::vector<uint8_t>>& around, int reach, int& offset,
                        int* tracks_agreeing = nullptr);

}  // namespace arietta
