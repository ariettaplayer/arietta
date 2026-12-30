// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The CUETools database (CTDB): the other database of rips, with a CRC32 of each track and of
// the whole disc for every pressing submitted, and with it data from which a rip with a few
// wrong samples can be put right (Reed-Solomon over the disc's 16-bit words; ctdb_repair()).
//
// Asked by the disc's table of contents (`ctdb_lookup_url`), plain HTTP; nothing else is sent.
// The CRCs leave out the first ten sectors of the disc's music and its last ten or more (what
// is left is a whole number of strides of 5880 frames), so that a drive's offset does not
// reach into what they cover.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "engine/cd_toc.h"

namespace arietta {

// CRC-32 as zlib and every zip file have it.
uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t bytes);   // crc: 0 to begin
inline uint32_t crc32_of(const uint8_t* data, size_t bytes) { return crc32_update(0, data, bytes); }

// "0:11413:25024:45713:55220": every track's start, a data track's with a "-", then the lead-out.
std::string ctdb_toc(const CdToc& toc);
std::string ctdb_lookup_url(const CdToc& toc);

struct CtdbEntry {
	int confidence = 0;                // rips submitted
	uint32_t crc = 0;                  // of the disc
	std::vector<uint32_t> tracks;      // of each audio track (empty where the entry has none)
	int npar = 0;                      // repair data: parity symbols per stride
	std::string parity_url;            // where the repair data is ("" none)
	std::string syndrome;              // its first part, base64, to check the data fetched
	std::string toc;
	int id = 0;
};
// The entries of an answer; empty where it is none.
std::vector<CtdbEntry> parse_ctdb(const std::string& xml, const std::string& server = "http://db.cuetools.net");

// Where the CRCs begin and end, in frames from LSN 0, for this disc.
struct CtdbSpan {
	int64_t from = 0, to = 0;          // what the disc's CRC covers
	int64_t music_from = 0, music_to = 0;  // track 1's start to the end of the music
	int64_t strides = 0;               // (to - from) / 5880
};
CtdbSpan ctdb_span(const CdToc& toc);

// The CRCs of a rip, worked out track by track as the samples come in the disc's order (from
// track 1's start; music hidden before it is not given).
class CtdbSum {
public:
	explicit CtdbSum(const CdToc& toc);
	// Samples of frames [at, at + frames) from LSN 0.
	void add(int64_t at, const uint8_t* samples, size_t frames);
	uint32_t disc() const { return disc_; }
	uint32_t track(size_t i) const { return i < tracks_.size() ? tracks_[i] : 0; }
	size_t count() const { return tracks_.size(); }
	// The frames (from LSN 0) that a track's CRC covers.
	std::pair<int64_t, int64_t> covers(size_t i) const { return i < starts_.size() ? std::pair{starts_[i], ends_[i]} : std::pair<int64_t, int64_t>{0, 0}; }

private:
	CtdbSpan span_;
	std::vector<int64_t> starts_, ends_;   // what each track's CRC covers
	std::vector<uint32_t> tracks_;
	uint32_t disc_ = 0;
};

struct CtdbResult {
	bool asked = false;                // an answer came
	std::string said;                  // what came of asking, in words
	std::vector<CtdbEntry> entries;
	int matched = -1;                  // the entry whose disc CRC this rip has
	int confidence = 0;                // of that entry
	int total = 0;                     // of all entries
};
// Whether a track's CRC is in an entry, and with how many rips behind it.
int ctdb_track_confidence(const std::vector<CtdbEntry>& entries, size_t track, uint32_t crc);

// Whether these frames of 16-bit stereo would be told from the same music some samples on (1 to 5880: other pressings of a
// disc lie so far from it at the most), for each of those distances. Silence would not, nor a level that stands, nor a
// tone that repeats itself: a sum of such a stretch is the same at another place, and shows nothing of where a rip lies.
// `changed`: frames that do not count (in order), what an answer has put there. Then every distance must be told by
// `witnesses` frames that do.
bool ctdb_tells_place(const uint8_t* samples, size_t frames, const std::vector<int64_t>& changed = {}, int witnesses = 1);

}  // namespace arietta
