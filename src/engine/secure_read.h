// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reading the music of a disc so that what is kept is what was pressed (the ripper's reading;
// library/rip_job.h is the rest of the ripper).
//
// **What a drive does wrong, and what is done about it here:**
// - **It gives the audio a few samples early or late** (its read offset: most drives give it
//   early, +6 samples or so, some 600 and more late). Every sector is asked for that much later
//   or earlier, so the samples kept are the disc's own at their own places: the same as every
//   other drive gives once corrected, which is what makes a rip comparable with the rips of
//   others (accuraterip.h). Where that needs a sector the drive will not read (the lead-out past
//   the last track, the pause before the first), the missing samples are silence and counted.
// - **It gives a sector wrongly now and then** (a scratch, a speck, a weak pressing), mostly
//   without a word, sometimes with its error pointers (C2) saying which bytes it could not
//   correct. So the music is read once (copy()); where the rip job cannot prove it right by the
//   databases of other people's rips it is read again (test()) and compared sector by sector, and
//   a sector that came two ways, or that the drive flagged, or could not give, is read again and
//   again (settle()) **sample by sample**: a sample is settled when one value of it has come three
//   times, more often than any other, and once without the pointers flagging it; the sector when
//   all its samples are. (Whole sectors that agree were the rule first: a scratch makes every read
//   of a sector differ by a few samples, so they never agreed, while what the drive gives in place
//   of what it cannot read is the same every time, and won.) What never settles keeps the most
//   frequent value of each sample, and is named in the report with its place.
// - **It gives silence in place of what it cannot read** (its own concealment), the same silence
//   at every read, with or without its pointers saying so: a run of exact zeros in both channels
//   where another read of the sector has sound is not counted as a reading of those samples if
//   the music stops dead into it and starts again out of it (loud on both sides, four frames or
//   more: music falls silent by ever smaller values), or if most reads have sound there (32 frames
//   or more). Seen on a real
//   drive: 13 ms of a scratched sector came as zeros three times in thirteen reads, once
//   unflagged, and was kept.
// - **It gives another place's audio** (seen on a slim drive with a scratched disc): after a
//   sector it could not read, the rest of a read came as what was left in its memory, the sectors
//   it had read to empty that memory or read on ahead (nine sectors further), unflagged; and since
//   the memory is emptied the same way before every read, the same leftovers came every time and
//   outvoted the disc. So where the drive gives each sector's Q sub-channel with its audio (it
//   names the place on the disc the sector was read from), a sector whose Q names another place,
//   or whose Q is unreadable among such, is not counted as a reading of the sector asked for.
// - **It answers from its memory** (its cache: most drives keep the last megabyte or two of
//   audio they read and give it again when asked again, errors and all), which would make a
//   second read agree with the first whatever the disc says. So before every read that must be
//   fresh, the cache is emptied by reading elsewhere more than it holds (measure_cache() finds
//   how much that is; the drive's word on it is not believed).
//
// Places are counted in stereo frames from LSN 0 (sector 0 of the disc's program, where track 1
// begins on most discs), as the disc's own, after the drive's offset has been made good.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/ctdb_repair.h"
#include "engine/rip_drive.h"

namespace arietta {

struct DriveTraits {
	// The read offset correction in samples, with AccurateRip's sign: a drive at +6 gives every
	// sample six places early, so sample N of the disc is the drive's N + 6.
	int offset = 0;
	bool offset_known = false;
	std::string offset_from;          // in words: "AccurateRip, from this disc", "the drive list" ...
	bool caches = true;               // answers a sector asked for again from its memory
	int cache_sectors = 0;            // how much it keeps, measured; 0 where not (kDefaultFlush is read)
	bool c2 = false;                  // gives error pointers
	bool before_zero = false;         // reads the sectors just before LSN 0 (a negative offset needs them)
	bool past_end = false;            // reads into the lead-out (a positive offset needs it)
};

// What is read to empty a cache whose size was not measured: more than drives keep of audio.
constexpr int kDefaultFlush = 2400;

// Finds out what the drive does: error pointers, sectors outside the program, and its cache
// (timed with the drive's clock: a sector asked for again comes back at once from memory, after
// a turn of the disc or a seek from the disc). The offset is not found here (accuraterip.h).
// Reads a few hundred sectors; takes seconds.
void examine_drive(RipDrive& drive, DriveTraits& traits);
// The cache alone: false where it cannot be told (traits are then left as they were).
bool measure_cache(RipDrive& drive, bool& caches, int& sectors);

// Where the pause before each audio track begins (its INDEX 00), as the disc's sub-channel says:
// one place for each of cd_audio_tracks(), its start where it has no pause. The first track's is
// -150 (the two seconds before every disc's music, never ripped), or 0 where the first track
// begins later (music hidden before it: its pause from LSN 0 is that music). A drive that gives no
// sub-channel leaves `found` false and every track without a pause. The Q of a sector says its
// own place on the disc, so a drive that gives the Q of a neighbour is not believed about where.
// Where a scratch spoils the Q around a track's start, that track's pause is not known (it is
// taken as none, or as far as it was found) and its number goes into `unknown`.
std::vector<int32_t> find_pauses(RipDrive& drive, bool* found = nullptr, std::vector<int>* unknown = nullptr);

struct ReadOptions {
	int most_rereads = 16;            // of a sector that does not come the same way three times
	int agree = 3;                    // identical reads that settle a sector that came two ways
	int slow_kbs = 0;                 // speed for reading again (0: leave the drive's own)
	// Called as sectors are read (done, of all that the step will read); false stops.
	std::function<bool(int64_t done, int64_t total)> progress;
};

// A sector read more than once, and how it ended.
struct Suspect {
	int32_t lsn = 0;                  // the drive's sector
	int reads = 0;                    // all the reads of it
	int agreed = 0;                   // of which gave the sector as it was kept
	bool flagged = false;             // the drive's error pointers said so at some read
	bool failed = false;              // the drive could not give it at some read
	bool settled = false;             // every sample came one way `agree` times (see settle())
	bool pieced = false;              // settled sample by sample, no whole reading agreeing `agree` times
	int ways = 0;                     // the different ways it came (0: never given)
	bool clean = false;               // came at least once without error pointers
	int muted = 0;                    // reads in which the drive gave silence for part of it (not counted)
	int misplaced = 0;                // reads in which the drive gave another place's audio (not counted)
	bool dead = false;                // the music broke off into silence in it, so it was read again (one way: at every read)
	int unsure = 0;                   // its samples (one channel's) that never settled
};

// The music of one stretch of the disc [from, to) in frames, read securely.
class SecureReader {
public:
	SecureReader(RipDrive& drive, const DriveTraits& traits, int64_t from, int64_t to, const ReadOptions& options = {});

	// Reads every sector once (with error pointers where the drive gives them). False if stopped.
	bool copy();
	// Reads every sector again after emptying the cache (or only those outside `[keep_from,
	// keep_to)`, the frames something else has proved right) and compares: a sector that differs
	// is a suspect. False if stopped.
	bool test(int64_t keep_from = 0, int64_t keep_to = 0);
	// After copy() (and test(), if it ran): every sector that came one way so far in which the music
	// breaks off into digital silence and comes back out of it (four frames to half a second, loud
	// on both sides, within the stretch: what a drive gives in place of what it cannot read, which
	// music practically never is)
	// is taken as unsettled, to be read again until it comes one way `agree` times; two readings
	// alike prove nothing there, since a drive gives its silence the same way at every read. Not
	// the sectors test() was told are proved. How many. A sector that keeps that silence stays a
	// suspect (Suspect::dead with one way) and its silence goes into doubtful_words().
	int doubt_dead_silence();
	// Reads the suspects again until each has come the same way often enough. False if stopped.
	bool settle();

	// The samples as they stand: 2352 bytes a sector, the stretch's frames exactly.
	std::vector<uint8_t> audio() const;
	// Sectors read differently, flagged or failed at some read, in order.
	std::vector<Suspect> suspects() const;
	bool tested() const { return tested_; }
	int64_t tested_sectors() const { return tested_sectors_; }  // read again by test()
	int64_t sectors() const { return (int64_t)sectors_.size(); }
	int64_t silent_frames() const { return silent_frames_; }  // outside what the drive reads, given as silence
	// The samples of the stretch that no reading vouches for, as words (disc frame * 2 + channel,
	// in order): in each sector that never settled, those its readings disagree on, those the
	// drive's pointers flagged at any read, or all of it where it never came; and the silence of a
	// sector in which the music broke off into it at every read. Each with how little it is to be
	// trusted. A repair may take them for places known to be doubtful.
	std::vector<CtdbDoubt> doubtful_words() const;
	int64_t reads() const { return reads_; }                  // sectors read from the drive in all

	// The drive's sectors that hold frame `frame` of the disc (for words about a place).
	int32_t lsn_of(int64_t frame) const;

private:
	struct Version {
		std::vector<uint8_t> data;
		int count = 0;
		int clean = 0;                // reads of it that the drive did not flag
		std::vector<uint8_t> flagged; // per sample: reads of it whose pointers flagged it (empty: none)
		std::vector<uint8_t> muted;   // per sample: 1 where it is the drive's silence (empty: none)
	};
	struct Sector {
		std::vector<Version> versions;
		int kept = -1;                // the version that stands, -1 none (failed every time)
		int reads = 0;
		bool flagged = false, failed = false, differs = false;
		int misplaced = 0;            // reads that gave another place's audio, by the Q that came with it
		bool settled = true;
		bool dead = false;            // the music broke off into silence in it, as read (doubt_dead_silence)
		bool proven = false;          // in the stretch test() was told is proved
		bool readable = true;         // a place the drive reads at all
		std::vector<uint8_t> blend;   // put together sample by sample (sectors that came more than one way)
		std::vector<uint8_t> unsure;  // per sample: 1 where it never settled (empty: all settled)
		std::vector<uint8_t> c2_seen; // every byte the drive's pointers flagged at any read
	};

	bool read_into(int32_t first, int count, bool fresh_pass, int64_t& done, int64_t total);
	// One reading of a sector; `sure` false where nothing says it came from its place (its read
	// had no Q that could be read).
	void add(Sector& s, const uint8_t* data, const uint8_t* c2, bool sure);
	void flush(int32_t near);
	void choose(Sector& s);
	// The last frame of the sector before (side -1) or the first of the one after, as it stands.
	const uint8_t* neighbour(size_t index, int side) const;
	bool step(int64_t done, int64_t total);

	RipDrive& drive_;
	DriveTraits traits_;
	ReadOptions options_;
	int64_t from_, to_;
	int32_t first_lsn_ = 0;           // the drive sector of sectors_[0]
	std::vector<Sector> sectors_;
	int64_t silent_frames_ = 0, reads_ = 0;
	bool use_q_ = false;              // the drive gives each sector's Q with its audio
	int q_skew_ = 0;                  // where that Q lies from the sector asked for on a good disc
	bool tested_ = false;
	int64_t tested_sectors_ = 0;
};

}  // namespace arietta
