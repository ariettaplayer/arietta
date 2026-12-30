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
//   second read agree with the first whatever the disc says. So before a read that must be fresh
//   more has to be read than it holds, the rest of the track or what lies elsewhere (measure_cache()
//   finds how much that is; the drive's word on it is not believed), and the drive has to show that
//   this did it.
//
// **What a reading proves.** A reading of a sector is evidence only where all of these hold; any
// other adds to what the sector's samples may be, and never settles them:
// - it came as quickly as the drive reads: one that took seconds is what a drive gives when it has
//   given up (silence, what was left in its memory, or the music after all: nothing tells which);
// - it was asked for in a form (the command, its error pointers, the Q or none, one sector or several)
//   that has given audio known to be the disc's: a drive may do well in one and spoil another;
// - its Q, where it came with one, names the sector asked for;
// - it does not come quickly where the sector came after seconds before: that is the drive's memory
//   (until it was emptied), but for music where there was nothing but silence;
// - and where it is to confirm an earlier one, the drive showed that it had forgotten that one (forgotten()). One sector tells
//   it for all that were read before it: one of those to be read again, where the readings since may have done it, or the first
//   read elsewhere for that. It is asked for with the head far away, and at once again (shown()): the second answer comes from
//   the memory, the first took as much longer as the head needs for the way, or it came from there too. How long an answer takes
//   by itself says nothing: from the memory it takes a third of a millisecond on one drive, thirty on another. What the
//   memory was measured to hold says only where to begin (a measurement goes wrong, and an earlier rip's may be of another disc).
//   A disc hardly longer than the memory has nothing to empty it with: what comes the same way again there is read once
//   for certain (unconfirmed()), and said to be; it is no fault, and reading on would show no more.
// Read twice, a sector is sure where both readings are evidence; what may be the memory's is not even counted. A way that was
// tried is asked for as many sectors as it was tried with, always (or for one, a form of its own), and what is
// more than wanted is left; a drive whose trial found nothing to measure by is read plainly.
// (Five rules in place of a mending for each case met: tests/liar_drive.h makes up drives by the hundred,
// and tests/test_rip.cpp compares what is ripped through them with the disc.)
//
// Places are counted in stereo frames from LSN 0 (sector 0 of the disc's program, where track 1
// begins on most discs), as the disc's own, after the drive's offset has been made good.
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "engine/ctdb_repair.h"
#include "engine/rip_drive.h"

namespace arietta {

struct DriveTraits {
	// The read offset correction in samples, with AccurateRip's sign: a drive at +6 gives every
	// sample six places early, so sample N of the disc is the drive's N + 6.
	int offset = 0;
	bool offset_known = false;        // settled: it is not looked for again
	bool offset_listed = false;       // where not: it is the one AccurateRip's drive list names
	std::string offset_from;          // in words: "AccurateRip, from this disc", "the drive list" ...
	struct Met {                      // a disc AccurateRip knew (its ids), and every offset it may have shown
		std::string disc;
		std::vector<int> offsets;
		bool operator==(const Met&) const = default;
	};
	std::vector<Met> met;             // where not: the last few of those, the newest at the end
	bool caches = true;               // answers a sector asked for again from its memory
	bool untimed = false;             // its answers come too quickly to tell its memory's from the disc's
	int memory_sure = 0;              // in this rip: emptied by so many sectors, it was seen to have nothing left of what was read before (0: not yet)
	int memory_holds = 0;             // and after so many it still had what was read before them
	int64_t held_after = 0, too_little = 0; // after so many asked for it still had one of the disc's own sectors; and so many are all there is to read elsewhere, which did not empty it
	double from_memory = 1;           // seconds: as quickly as a sector asked for twice in a row came the second time
	double jump = 0;                  // and how much longer one takes that the head has to go to, as it was seen lately (0: not yet)
	bool begun = true;                // false until the first reading of a rip, before which its memory is emptied of what came before
	int64_t elsewhere = 0, emptyings = 0; // sectors read elsewhere in this rip to empty it, and how often that was done
	bool marks_in_blocks = false;     // it stalls over sectors asked for one by one: what shows that is asked for in blocks
	int64_t asked = 0;                // sectors asked for in this rip,
	std::vector<int64_t> asked_at;    // how many had been when a sector was last, from the pause before the disc's program on (-1: never),
	std::vector<int64_t> read_at;     // and when one of them last was that surely came from the disc then
	bool failed = false;              // the last read did not come: where the head is then is not known
	int cache_sectors = 0;            // how much it keeps, measured; 0 where not (kDefaultFlush is read)
	bool c2 = false;                  // gives error pointers
	ReadWay way;                      // how it is asked (drive_audition.h; changed where reading shows it is no good)
	bool q = true;                    // each sector's Q may be asked for with its audio
	bool q_slow = false;              // asked for it the drive reads much slower: not at a first reading, but where the pointers tell of damage
	bool tried = false;               // the way was found by trying the drive
	double pace = 0;                  // how fast it read then, times the music's; 0 not known
	std::string tried_words;          // what was found at each way, for the log
	bool examined = false;            // all of this was found out (not where that was stopped): it may be kept for the next rip
	int kbs = 0;                      // speed it is held to for the rest of a rip (0 the highest)
	int trials = 0;                   // how often a slow drive was tried another way in this rip
	double trying = 0, reading = 0;   // seconds of this rip those trials took, and its readings
	int64_t nothing = 0, next_nothing = 640;   // sectors of stretches of which nothing came (or fifths of a second they took), and at how many another way is tried whatever that took
	int64_t stalls = 0, next_search = 1; // reads that took seconds in this rip, and at which of them another way is looked for next
	bool stalled = false;             // it gave silence or nothing after seconds: from then on its silence is asked for again, past its memory
	double vain = 0;                  // seconds of this rip spent on asking again for sectors that did not come
	std::set<int32_t> shunned;        // stretches of kShunned sectors (by their number) in which reading to empty its memory failed or took seconds: not used for that again
	std::map<int32_t, bool> slow_gave; // the sectors that came after seconds since its memory was emptied, and whether as more than silence: given again quickly, they come from there
	std::vector<uint32_t> proven, disproved; // the forms of asking (SecureReader::form) that gave audio known to be the disc's, and that did not
	std::vector<std::string> changes; // what was changed while reading, and why, in words
	bool before_zero = false;         // reads the sectors just before LSN 0 (a negative offset needs them)
	bool past_end = false;            // reads into the lead-out (a positive offset needs it)
	bool before_zero_sure = false, past_end_sure = false;   // found out (not where it was refused beside a data track: another disc tells)
};

// What is read to empty a cache whose size was not measured: more than drives keep of audio.
constexpr int kDefaultFlush = 2400;
constexpr int kNoneFlush = 1200;    // where the drive was measured to keep nothing (hardly any does, and few keep more)

// Finds out what the drive does: error pointers, sectors outside the program, and its cache
// (timed with the drive's clock: a sector asked for again comes back at once from memory, after
// a turn of the disc or a seek from the disc). The offset is not found here (accuraterip.h).
// Reads a few hundred sectors; takes seconds. `stop`: given up, and `examined` stays false.
void examine_drive(RipDrive& drive, DriveTraits& traits, const std::function<bool()>& stop = {});
// Whether it reads the sectors just before LSN 0 and those behind the music, where that is not known yet.
// What is refused beside a data track says nothing of the drive, and stays to be asked on another disc.
void examine_edges(RipDrive& drive, DriveTraits& traits, const std::function<bool()>& stop = {});
// The cache alone: false where it cannot be told (traits are then left as they were).
// `slow`: what came after seconds meanwhile (DriveTraits::slow_gave).
bool measure_cache(RipDrive& drive, bool& caches, int& sectors, const std::function<bool()>& stop = {}, std::map<int32_t, bool>* slow = nullptr);

// Where the pause before each audio track begins (its INDEX 00), as the disc's sub-channel says:
// one place for each of cd_audio_tracks(), its start where it has no pause. The first track's is
// -150 (the two seconds before every disc's music, never ripped), or 0 where the first track
// begins later (music hidden before it: its pause from LSN 0 is that music), or its start where
// data lies before it. A drive that gives no
// sub-channel leaves `found` false and every track without a pause. The Q of a sector says its
// own place on the disc, so a drive that gives the Q of a neighbour is not believed about where.
// Where a scratch spoils the Q around a track's start, that track's pause is not known (it is
// taken as none, or as far as it was found) and its number goes into `unknown`.
// `wanted` is asked before every command: false, and the rest is left as not looked for.
std::vector<int32_t> find_pauses(RipDrive& drive, bool* found = nullptr, std::vector<int>* unknown = nullptr, const std::function<bool()>& wanted = {});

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
	int slow = 0;                     // reads that took seconds (they settle nothing)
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
	// Sectors read differently, flagged or failed at some read, or never settled, in order.
	std::vector<Suspect> suspects() const;
	bool tested() const { return tested_; }
	int64_t tested_sectors() const { return tested_sectors_; }  // read again by test()
	// Of those, the sectors that came alike but may have come from the drive's memory the second time, which nothing on a
	// disc as short as this one empties: read once for certain.
	std::vector<int32_t> unconfirmed() const;
	int64_t sectors() const { return (int64_t)sectors_.size(); }
	int64_t silent_frames() const { return silent_frames_; }  // outside what the drive reads, given as silence
	// The samples of the stretch that no reading vouches for, as words (disc frame * 2 + channel,
	// in order): in each sector that never settled, those its readings disagree on, those the
	// drive's pointers flagged at any read, or all of it where it never came; and the silence of a
	// sector in which the music broke off into it at every read. Each with how little it is to be
	// trusted. A repair may take them for places known to be doubtful.
	std::vector<CtdbDoubt> doubtful_words() const;
	// How often the drive took seconds over a read, said that it had done it, and gave whole sectors
	// of silence: read again at once, since a drive that stalls gives nothing that way (seen: every
	// 128 sectors, unflagged, on a disc that came rightly when asked again).
	int64_t stalls() const { return stalls_; }
	// The traits as they are after reading: where the drive stalled or crawled and another way of
	// asking did better, that way, for the next reader.
	const DriveTraits& traits() const { return traits_; }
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
		int slow = 0;                 // reads that took seconds, whatever they gave
		int proofs = 0;               // reads that prove something
		int settling = 0;             // reads of it in settle()
		double vain = 0;              // seconds settle() asked for it without a reading that proves anything
		bool settled = true;
		bool again = false;           // read a second time: two readings must count (test)
		bool dead = false;            // the music broke off into silence in it, as read (doubt_dead_silence)
		bool proven = false;          // in the stretch test() was told is proved
		bool unconfirmed = false;     // its second reading may be the first one again (unconfirmed())
		bool readable = true;         // a place the drive reads at all
		std::vector<uint8_t> blend;   // put together sample by sample (sectors that came more than one way)
		std::vector<uint8_t> unsure;  // per sample: 1 where it never settled (empty: all settled)
		std::vector<uint8_t> c2_seen; // every byte the drive's pointers flagged at any read
	};

	// Sectors by themselves (`alone`), or in blocks as long as the way was tried with, whatever is wanted of them: from the
	// first wanted on, or up to the last (`ends_with`).
	bool read_into(int32_t first, int count, int64_t& done, int64_t total, bool alone = false, bool ends_with = false);
	// One reading of a sector; `sure` false where it proves nothing (above).
	void add(Sector& s, const uint8_t* data, const uint8_t* c2, bool sure, bool remembered);
	// Another way with pointers for a drive that just stalled over these sectors: the first that
	// gives them at once, and not as silence. Behind a scratch none does.
	// First whether it is the Q that makes it stall, where that was asked for (`q`): then it is asked for no more.
	bool other_way(int32_t lsn, int n, bool q);
	bool quick(const ReadWay& way, int32_t lsn, int n);
	// Whether such a way gives the audio known to be the disc's: that of the sectors near `lsn` that
	// were read unflagged and settled, or of [lsn, lsn + n) read without pointers, alike twice, where none
	// are known yet. Speed alone says nothing of it. Sets where the way has the Q; `q` false where it has none.
	bool proves(ReadWay& way, int32_t lsn, int n, bool& q);
	// The nearest `count` sectors in a row whose audio is known, before `lsn` or behind `lsn + n`; empty where none are.
	std::vector<uint8_t> known_near(int32_t lsn, int n, int count, int32_t& from) const;
	// The form of asking that a read of the way the drive is read now has, and whether what it gives is believed:
	// tried on known sectors when it is first used.
	static uint32_t form(const ReadWay& way, bool c2, bool q, bool alone);
	bool trusted(int32_t lsn, int n, bool c2, bool q);
	// The watch over a drive that reads far slower than it can: other ways and a lower speed are
	// tried on the sectors that come next, in turn with the way it is read now, and one that is
	// much quicker both times stays. A disc that is slow every way stays as it is.
	// `lost`: how many of the sectors just read came to nothing (a drive may refuse them quickly).
	void watch(int32_t next, int32_t end, int sectors, double seconds, int lost);
	double pace_at(const ReadWay& way, int32_t lsn, bool with_q = false);
	void without_q(int32_t lsn, const std::string& why);
	void change_to(const ReadWay& way, bool q, int32_t lsn, const std::string& why);
	double watched_ = 0, best_pace_ = 0;
	int watched_sectors_ = 0, watched_lost_ = 0;
	// A read whose silence is believed only where the drive was not stalling. `empty`: the sectors
	// of it that came as nothing however often they were asked for (none: an empty list). False where the
	// drive did not give it (or the way it is asked was changed, or it is to stop: stopping_). slow_ says
	// whether the last read took seconds.
	bool read_checked(int32_t lsn, int n, uint8_t* audio, uint8_t* c2, uint8_t* q, std::vector<uint8_t>& empty);
	bool took_seconds(double seconds, int n);
	// Every read goes through this: what comes after seconds is noted, whatever it was read for.
	bool ask(int32_t lsn, int n, uint8_t* audio, uint8_t* c2, uint8_t* q, double* took = nullptr);
	bool slow_place(int32_t lsn, int n) const;                   // whether any of them came so
	bool given_again(int32_t lsn, const uint8_t* data) const;    // this may be what came so
	int64_t asked_at(int32_t lsn) const;                          // DriveTraits::asked_at of it
	// Whether the drive has forgotten these sectors (in the order they are to be read in) by the time each is asked for:
	// because more was read since than it keeps, or else by emptying its memory. False where that could not be done, or was
	// not seen to be (the drive stalls elsewhere too; or the disc is too short for it: too_short_), so that what is read
	// next may be what it gave before.
	bool forgotten(const std::vector<int32_t>& targets, bool thorough);
	bool gone_meanwhile(const std::vector<int32_t>& targets, bool thorough);
	int64_t age_of(const std::vector<int32_t>& targets, int64_t enough) const;
	void read_since(const std::vector<int32_t>& targets, int enough);             // reads elsewhere till so many were asked for since
	// Empties its memory by reading elsewhere than round `near`, or than round the `targets`; `thorough`: more than it was
	// found to keep. False as above.
	bool flush(int32_t near, bool thorough = false, const std::vector<int32_t>* targets = nullptr);
	enum class Memory { Emptied, Held, Unknown };
	Memory read_elsewhere(int32_t near, bool thorough, const std::set<int32_t>& avoid, bool targets, int& got);
	// Whether a sector (or a block, where it gives none alone) comes from the disc, by the drive's clock: the head has to
	// come from elsewhere (`away`), and at once afterwards it is asked for again (from_the_disc).
	Memory shown(int32_t lsn, int n, const std::vector<int32_t>& away);
	struct Turned {
		double took = 0;              // seconds the head took to go elsewhere (0: it was not seen to go)
		double quick = 1;             // and what followed there took to come
	};
	bool from_the_disc(int32_t lsn, int n, double took, const Turned& turned);
	Turned turn_away(const std::vector<int32_t>& to, int n);
	std::vector<int32_t> far_from(int32_t lsn, int n, const std::set<int32_t>& spared, bool all_the_same) const;
	bool comes(int32_t lsn, int n, double* took = nullptr);       // it does, and not after seconds
	bool longer(double took, double quick, double turned);
	// The stretches of kShunned sectors for that, in their order: those that were not asked for of late, as far from
	// where the next reads go as the disc allows, round the places in which the drive had trouble.
	std::vector<int32_t> places_elsewhere(int32_t near, int n, const std::set<int32_t>& avoid) const;
	void choose(Sector& s);
	// The frame where the music goes on before the sector (side -1) or behind it, as the sectors there stand; null where
	// that is further than the drive's silence is ever long.
	const uint8_t* neighbour(size_t index, int side) const;
	bool step(int64_t done, int64_t total);
	bool go_on() { return step(done_, total_); }   // between the reads of one step

	RipDrive& drive_;
	DriveTraits traits_;
	ReadOptions options_;
	int64_t from_, to_;
	int32_t first_lsn_ = 0;           // the drive sector of sectors_[0]
	std::vector<Sector> sectors_;
	int64_t silent_frames_ = 0, reads_ = 0, stalls_ = 0;
	int64_t done_ = 0, total_ = 0;    // as last said
	bool stopping_ = false;
	bool slow_ = false;               // the last read took seconds
	bool stale_ = false;              // the drive's memory could not be emptied before this reading
	std::set<int32_t> late_;          // nor of these sectors, where it could of the others (forgotten())
	bool too_short_ = false;          // since there is not enough on the disc to read for that
	bool surely_ = false;              // the last answer told from one of its memory took so much longer that none comes so late from there
	std::vector<uint8_t> spare_;      // what is read for that alone
	double usual_ = 0;                // seconds a sector takes, by the last reads (0: not known yet)
	int form_trials_ = 0;
	bool settling_ = false;           // settle() goes round by itself and empties the cache each time
	int32_t silent_to_ = INT32_MIN;   // up to here the disc was found to be silent
	bool use_q_ = false;              // the drive gives each sector's Q with its audio
	int q_skew_ = 0;                  // where that Q lies from the sector asked for on a good disc
	bool tested_ = false;
	int64_t tested_sectors_ = 0;
};

}  // namespace arietta
