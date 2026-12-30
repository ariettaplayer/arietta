// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/secure_read.h"
#include "engine/drive_audition.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>

namespace arietta {

namespace {

int64_t floor_div(int64_t a, int64_t b) {
	return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// The end of the program: where the last audio track ends (an enhanced CD's data session after it
// is not music, and the drive reads nothing between the two).
int32_t program_end(const CdToc& toc) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(toc);
	return tracks.empty() ? toc.leadout : tracks.back().end;
}

// And where what a drive reads as audio begins: sector 0, music hidden before track 1 included, or the
// first audio track where data lies before it.
int32_t program_begin(const CdToc& toc) {
	if (toc.tracks.empty() || toc.tracks.front().audio) return 0;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(toc);
	return tracks.empty() ? 0 : tracks.front().start;
}

bool flagged_sector(const uint8_t* c2) {
	for (int i = 0; i < kCdC2Bytes; ++i)
		if (c2[i]) return true;
	return false;
}

bool silent_sector(const uint8_t* d) { return d[0] == 0 && std::memcmp(d, d + 1, kCdSectorBytes - 1) == 0; }

// What tells the disc from the drive's memory by the clock: how much longer than a sector asked for twice in a row (the
// second then comes from the memory, or in a turn of the disc where there is none) one takes that the head has to go to.
// No head gets to another place and reads there sooner than in kSoonest; and an answer that takes longer varies by more.
constexpr double kSoonest = 0.003;
double least_jump(double again) { return std::max(kSoonest, again / 4); }

// Negative where it did not come, or came after seconds: that says nothing of the drive's memory.
double timed_read(RipDrive& drive, int32_t lsn, int count, std::vector<uint8_t>& buffer, std::map<int32_t, bool>* slow) {
	buffer.resize((size_t)count * kCdSectorBytes);
	const double began = drive.clock();
	const bool came = drive.read_audio(lsn, count, buffer.data(), nullptr, nullptr, nullptr);
	const double took = drive.clock() - began;
	if (came && took >= kReadStalls && slow) note_slow(*slow, lsn, count, buffer.data());
	return came && took < kReadStalls ? took : -1;
}

}  // namespace

bool measure_cache(RipDrive& drive, bool& caches, int& sectors, const std::function<bool()>& stop, std::map<int32_t, bool>* slow) {
	const int32_t begin = program_begin(drive.toc()), end = program_end(drive.toc());
	const int most = 16384;
	if (end - begin < 2000) return false;
	// A place with room after it for the longest test, or as much as the disc has; others where the drive has trouble there,
	// and a second before it is said to keep nothing, since then its memory is not emptied for second readings.
	const int32_t wide = std::max<int32_t>(begin, std::min<int32_t>(begin + (end - begin) / 3, end - most - 64));
	std::vector<uint8_t> buffer;
	int32_t x = -1;
	double again = 1;
	int none = 0;
	for (const int32_t at : {wide, wide + 100, wide + 700, wide + 1100}) {
		if (at + 200 > end || x >= 0 || none >= 2) break;
		if (stop && stop()) return false;
		double took[4];
		for (int i = 0; i < 4; ++i) {
			if (stop && stop()) return false;
			took[i] = timed_read(drive, i == 3 ? at + 1 : at, 1, buffer, slow);
		}
		const auto [first, second, third, next] = took;
		if (first < 0 || second < 0 || third < 0 || next < 0) continue;
		// A drive without a cache reads the sector again from the disc: a turn of it (several
		// milliseconds), while the next sector comes as it passes the head. (By how much they differ: any answer
		// may take a drive or its bridge milliseconds.)
		if (std::min(second, third) > next + kSoonest) ++none;
		else {
			x = at;
			again = std::min({again, second, third});
		}
	}
	if (none >= 2) {
		caches = false;
		sectors = 0;
		return true;
	}
	if (x < 0) return false;
	const int room = std::min<int>(most, end - x - 64);
	// How far one can read on before the first sector is gone from its memory.
	const int block = std::max(1, std::min(drive.largest_read(), 26));
	for (int n = 32; n <= room; n *= 2) {
		// (Three times, each of which must take the disc's time: an answer from its memory comes late now and then, and
		// taken for one from the disc it would make the memory smaller than it is.)
		bool gone = true;
		for (int turn = 0; turn < 3 && gone; ++turn) {
			if (stop && stop()) return false;
			timed_read(drive, x, 1, buffer, slow);
			for (int at = 1; at <= n; at += block) {
				if (stop && stop()) return false;
				timed_read(drive, x + at, std::min(block, n - at + 1), buffer, slow);
			}
			if (stop && stop()) return false;
			const double back = timed_read(drive, x, 1, buffer, slow);
			if (back < 0) return false;
			gone = back - again > least_jump(again);
		}
		if (gone) {
			caches = true;
			sectors = n;
			return true;
		}
	}
	// It kept everything read: more than can be measured on this disc.
	caches = true;
	sectors = room;
	return room >= most;
}

void examine_edges(RipDrive& drive, DriveTraits& traits, const std::function<bool()>& stop) {
	const CdToc& toc = drive.toc();
	std::vector<uint8_t> buffer(5 * kCdSectorBytes);
	const auto ask = [&](bool& reads, bool& sure, int32_t at, bool music) {
		if (sure || (stop && stop())) return;
		const double began = drive.clock();
		reads = drive.read_audio(at, 5, buffer.data(), nullptr, nullptr, nullptr);
		if (reads && drive.clock() - began >= kReadStalls) note_slow(traits.slow_gave, at, 5, buffer.data());
		sure = reads || music;
	};
	ask(traits.before_zero, traits.before_zero_sure, -5, toc.tracks.empty() || toc.tracks.front().audio);
	ask(traits.past_end, traits.past_end_sure, program_end(toc), toc.tracks.empty() || toc.tracks.back().audio);
}

void examine_drive(RipDrive& drive, DriveTraits& traits, const std::function<bool()>& stop) {
	const auto stopped = [&] { return stop && stop(); };
	if (stopped()) return;
	traits.c2 = drive.c2();
	examine_edges(drive, traits, stop);
	if (stopped()) return;
	bool caches = true;
	int sectors = 0;
	if (measure_cache(drive, caches, sectors, stop, &traits.slow_gave)) {
		traits.caches = caches;
		traits.cache_sectors = sectors;
	}
	traits.examined = !stopped();
}

namespace {

constexpr double kMostForAPause = 20;   // seconds a drive may take over finding where one track's pause begins

// The Q of the sector at `target`. Some drives give the Q of a sector a few places away; the Q says
// its own place, so the request is moved by what it was off (and that is remembered for the next).
// `answered` becomes true where the drive gave any Q at all, readable or not.
bool q_at(RipDrive& drive, int32_t target, int32_t& moved, SubQ& out, const std::function<bool()>& go_on, bool& answered) {
	for (int attempt = 0; attempt < 6; ++attempt) {
		uint8_t q[12];
		if (!go_on()) return false;
		if (!drive.read_q(target + moved, q)) return false;
		answered = true;
		SubQ got = parse_subq(q);
		if (!got.ok) continue;
		if (got.absolute == target) {
			out = got;
			return true;
		}
		const int32_t off = got.absolute - target;
		if (off > 75 || off < -75) return false;
		moved -= off;
	}
	return false;
}

}  // namespace

std::vector<int32_t> find_pauses(RipDrive& drive, bool* found, std::vector<int>* unknown, const std::function<bool()>& wanted) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	std::vector<int32_t> out;
	bool any = false, none = false, answered = false;
	int32_t moved = 0;
	// Asked before every command, each of which may take a drive seconds; and no track's pause is worth more than some of them.
	bool stopped = false;
	double until = 0;
	const auto go_on = [&] {
		stopped = stopped || (wanted && !wanted());
		return !stopped && drive.clock() < until;
	};
	// The Q of a sector, or of one of the next few where a scratch has spoilt its own (each
	// says its own place, so nothing is assumed of where it lies).
	auto q_near = [&](int32_t at, int32_t low, int32_t high, SubQ& q) {
		for (int32_t x = at, tries = 0; x >= low && x <= high && tries < 4; ++tries, x = at + (tries % 2 ? (tries + 1) / 2 : -(tries / 2)))
			if (q_at(drive, x, moved, q, go_on, answered)) return true;
		return false;
	};
	for (size_t i = 0; i < tracks.size(); ++i) {
		const CdAudioTrack& t = tracks[i];
		if (i == 0) {
			out.push_back(t.start == 0 ? -150 : program_begin(drive.toc()));   // (after data: its own start, no pause)
			continue;
		}
		out.push_back(t.start);
		const int32_t low = tracks[i - 1].start + 1;
		int32_t high = t.start - 1;
		if (high < low || none || stopped) continue;
		until = drive.clock() + kMostForAPause;
		SubQ q;
		// The sector before the track: in its pause, or in the track before (no pause). Where
		// its Q cannot be read, one of the three before it tells (a pause shorter than that is
		// not met on discs).
		bool read = false;
		for (int32_t x = high; x >= std::max(low, high - 3) && !read; --x) read = q_at(drive, x, moved, q, go_on, answered);
		if (!read) {
			// A drive that gives no sub-channel at all is told by the first track; a damaged
			// place costs this track's pause only.
			// (One command more, somewhere else, and that also where these took all of the track's time: to ask such a
			// drive again before every track would take longer.)
			uint8_t raw[12];
			stopped = stopped || (wanted && !wanted());
			if (stopped) continue;
			if (!any && !answered && !drive.read_q(low + (high - low) / 2, raw)) none = true;
			else if (unknown) unknown->push_back(t.number);
			continue;
		}
		any = true;
		if (q.track != t.number || q.index != 0) continue;
		high = std::min(high, q.absolute);
		// The first sector whose Q says it is this track's pause.
		int32_t lo = low, hi = high;
		SubQ first = q;
		bool sure = true;
		while (lo < hi) {
			const int32_t mid = lo + (hi - lo) / 2;
			SubQ m;
			if (!q_near(mid, lo, hi, m)) {
				sure = false;
				break;
			}
			const int32_t was_lo = lo, was_hi = hi;
			if (m.track == t.number && m.index == 0) {
				hi = std::min(hi, m.absolute);
				if (m.absolute <= first.absolute) first = m;
			} else lo = std::max(lo, m.absolute + 1);
			if (lo == was_lo && hi == was_hi) {
				sure = false;
				break;
			}
		}
		if (!sure && unknown) unknown->push_back(t.number);
		out.back() = std::clamp(first.absolute, low, t.start);
	}
	if (found) *found = !none;
	return out;
}

SecureReader::SecureReader(RipDrive& drive, const DriveTraits& traits, int64_t from, int64_t to, const ReadOptions& options)
    : drive_(drive), traits_(traits), options_(options), from_(from), to_(std::max(from, to)) {
	// The way it is read was tried before the rip (drive_audition.h). Where no measure was found for that, nothing is known
	// of its pointers and its Q: it is read plainly, as every program reads a disc.
	if (!traits_.tried && traits_.proven.empty()) {
		traits_.way = ReadWay{ReadWay::By::ReadCd, 0, 16, false};
		traits_.q = false;
	}
	drive_.set_way(traits_.way);
	use_q_ = traits_.q && traits_.way.by == ReadWay::By::ReadCd && drive_.q_with_audio(q_skew_);
	if (traits_.proven.empty())
		for (const bool q : {false, true}) traits_.proven.push_back(form(traits_.way, traits_.c2 && traits_.way.c2, q, traits_.way.sectors == 1));
	if (traits_.pace > 0) usual_ = 1 / (75 * traits_.pace);
	first_lsn_ = (int32_t)floor_div(from_ + traits_.offset, kCdSectorFrames);
	const int32_t last = (int32_t)floor_div(to_ + traits_.offset + kCdSectorFrames - 1, kCdSectorFrames);
	sectors_.resize((size_t)std::max<int32_t>(0, last - first_lsn_));
	const int32_t lowest = traits_.before_zero ? -150 : 0;
	const int32_t end = program_end(drive_.toc()) + (traits_.past_end ? 16 : 0);
	for (size_t i = 0; i < sectors_.size(); ++i) {
		const int32_t lsn = first_lsn_ + (int32_t)i;
		if (lsn >= lowest && lsn < end) continue;
		sectors_[i].readable = false;
		// The frames of the stretch that fall on it.
		const int64_t a = std::max<int64_t>((int64_t)lsn * kCdSectorFrames - traits_.offset, from_);
		const int64_t b = std::min<int64_t>((int64_t)(lsn + 1) * kCdSectorFrames - traits_.offset, to_);
		if (b > a) silent_frames_ += b - a;
	}
}

int32_t SecureReader::lsn_of(int64_t frame) const {
	return (int32_t)floor_div(frame + traits_.offset, kCdSectorFrames);
}

bool SecureReader::step(int64_t done, int64_t total) {
	done_ = done;
	total_ = total;
	stopping_ = stopping_ || (options_.progress && !options_.progress(done, total));
	return !stopping_;
}

namespace {

constexpr int kWords = kCdSectorBytes / 2;   // samples of one channel in a sector
constexpr int kMuteFrames = 32;              // a run of zeros this long can be the drive's silence
constexpr int kDeadFrames = 4;               // this long where the music stops dead into it
constexpr int64_t kMostDeadFrames = 22050;   // and no longer, read alike (half a second: a pause in music, or before a hidden song, is longer)

uint16_t word_at(const std::vector<uint8_t>& data, int w) {
	return (uint16_t)(data[(size_t)2 * w] | data[(size_t)2 * w + 1] << 8);
}

bool frame_silent(const std::vector<uint8_t>& data, int f) {
	return word_at(data, 2 * f) == 0 && word_at(data, 2 * f + 1) == 0;
}

// Music does not fall silent from this loud in one sample (it gets there by ever smaller values).
constexpr int kLoud = 512;
constexpr double kStall = kReadStalls;
constexpr int kWatched = 160;                // sectors: the pace is looked at so often
constexpr int kTrial = 48;                   // sectors a slow drive is tried another way with
constexpr int kKnown = 32;                   // sectors another way must give as they are known
constexpr int kMostTrials = 3;               // in a rip, or more while they take a tenth of its time: a damaged disc is slow every way
constexpr double kWatchedSeconds = 60;       // or so long, where it hardly gets on
constexpr int kEmptySectors = 4;             // whole sectors of nothing in a row, where a drive stalled
constexpr int kKnownAlone = 8;               // sectors a form of asking must give as they are known (one by one)
constexpr int kMostFormTrials = 4;           // of a form for which no measure was found, or that failed
constexpr double kSurely = 0.015;            // seconds: a jump over the disc takes longer, and no answer comes so late from the drive's memory
constexpr size_t kMarks = 4;                 // sectors that show whether the drive's memory was emptied, of which so many must
constexpr int kMarksNeeded = 3;
constexpr int kMarksApart = 25;              // sectors: more than a drive reads of what lies before the one asked for
constexpr int kReadAhead = 128;              // sectors of a second reading that may come from what the drive read ahead, and push out nothing
constexpr int kReadOn = 1000;                // sectors a drive may have read on by itself behind what it was asked for
constexpr double kNoDisc = 1 / (75 * 200.0);  // seconds a sector: no disc turns so fast
constexpr double kSlowest = 6.0;             // seconds: longer over a read is a stall however slowly the drive reads
constexpr double kMostFlush = 20;            // seconds spent on emptying the drive's memory once
constexpr int32_t kBefore = 200;             // sectors before LSN 0 that are counted with (the pause before the program, and more)
constexpr int kShunned = 100;                // sectors: a stretch that gave trouble is passed over whole
constexpr int kLeastFlush = 100;             // sectors that will do for it, where a drive stalls over that too
constexpr double kVainSector = 45;           // seconds settle() asks for a sector that never comes in time
constexpr double kVainInAll = 1200;          // and in a whole rip; from then on each such sector is asked for once more, and after as long again not at all

bool frame_loud(const uint8_t* frame) {
	const int16_t l = (int16_t)(frame[0] | frame[1] << 8), r = (int16_t)(frame[2] | frame[3] << 8);
	return std::abs((int)l) >= kLoud || std::abs((int)r) >= kLoud;
}

// Which of the `n` sectors a read from `lsn` gave are the ones asked for, by the Q that came with
// each: 1 where its Q names its own place, -1 where it names another, and where it could not be
// read, what the nearest readable ones of the same read say: right only where every side that has
// one is right (the leftovers a drive gives come in runs, some of them with spoilt Qs); 0 where no
// Q of the read could be read, so that nothing says where it came from.
std::vector<int> placed(const uint8_t* q, int n, int32_t lsn, int skew) {
	std::vector<int> out((size_t)n, 0);
	for (int i = 0; i < n; ++i) {
		const SubQ sq = parse_subq(q + (size_t)i * 12);
		if (sq.ok) out[(size_t)i] = sq.absolute == lsn + i + skew ? 1 : -1;
	}
	std::vector<int> known = out;
	for (int i = 0; i < n; ++i) {
		if (known[(size_t)i] != 0) continue;
		int before = 0, after = 0;
		for (int j = i - 1; j >= 0 && !before; --j) before = known[(size_t)j];
		for (int j = i + 1; j < n && !after; ++j) after = known[(size_t)j];
		out[(size_t)i] = before < 0 || after < 0 ? -1 : before == 0 && after == 0 ? 0 : 1;
	}
	return out;
}

}  // namespace

void SecureReader::add(Sector& s, const uint8_t* data, const uint8_t* c2, bool sure, bool remembered) {
	// What may be its memory's is the same reading as before, not another that agrees with it.
	if (remembered)
		for (const Version& v : s.versions)
			if (std::memcmp(v.data.data(), data, kCdSectorBytes) == 0) {
				++s.reads;
				return;
			}
	++s.reads;
	s.proofs += sure;
	const bool flagged = c2 && flagged_sector(c2);
	if (flagged) {
		s.flagged = true;
		if (s.c2_seen.empty()) s.c2_seen.assign(kCdC2Bytes, 0);
		for (int i = 0; i < kCdC2Bytes; ++i) s.c2_seen[(size_t)i] |= c2[i];
	}
	// A reading nothing says the place of counts as one the drive flagged all over: it adds to a
	// value, and never settles one by itself.
	auto note_flags = [&](Version& v) {
		if (!flagged && sure) return;
		if (v.flagged.empty()) v.flagged.assign(kWords, 0);
		for (int b = 0; b < kCdSectorBytes; b += 2) {
			const bool hit = !sure || (c2[b / 8] & (0x80 >> (b % 8))) || (c2[(b + 1) / 8] & (0x80 >> ((b + 1) % 8)));
			if (hit && v.flagged[(size_t)b / 2] < 255) ++v.flagged[(size_t)b / 2];
		}
	};
	for (Version& v : s.versions)
		if (std::memcmp(v.data.data(), data, kCdSectorBytes) == 0) {
			++v.count;
			// The same bytes the drive's pointers told of are no better for being given without them.
			const bool untold = !c2 && !s.c2_seen.empty() && !v.flagged.empty();
			if (!flagged && sure && !untold) ++v.clean;
			if (untold && sure) {
				for (int w = 0; w < kWords; ++w)
					if (v.flagged[(size_t)w] > 0 && v.flagged[(size_t)w] < 255 && ((s.c2_seen[(size_t)w / 4] >> (6 - 2 * (w % 4))) & 3)) ++v.flagged[(size_t)w];
			} else note_flags(v);
			choose(s);
			return;
		}
	Version v;
	v.data.assign(data, data + kCdSectorBytes);
	v.count = 1;
	v.clean = flagged || !sure ? 0 : 1;
	note_flags(v);
	s.versions.push_back(std::move(v));
	if (s.versions.size() > 1) s.differs = true;
	choose(s);
}

const uint8_t* SecureReader::neighbour(size_t index, int side) const {
	// (Where the drive gave its silence for a place that lies in two sectors, or in more, the one beside is as silent:
	// what counts is where the music goes on.)
	for (int64_t passed = 0, i = (int64_t)index + side; i >= 0 && i < (int64_t)sectors_.size() && passed <= kMostDeadFrames; i += side) {
		const Sector& n = sectors_[(size_t)i];
		const uint8_t* data = !n.blend.empty() ? n.blend.data() : n.kept >= 0 ? n.versions[(size_t)n.kept].data.data() : nullptr;
		if (!data) return nullptr;
		for (int f = 0; f < kCdSectorFrames && passed <= kMostDeadFrames; ++f, ++passed) {
			const uint8_t* frame = data + (size_t)(side < 0 ? kCdSectorFrames - 1 - f : f) * 4;
			if (frame[0] || frame[1] || frame[2] || frame[3]) return frame;
		}
	}
	return nullptr;
}

void SecureReader::choose(Sector& s) {
	s.blend.clear();
	s.unsure.clear();
	if (s.versions.empty()) {
		s.kept = -1;
		s.settled = !s.readable;
		return;
	}
	int top = 0;
	for (int i = 1; i < (int)s.versions.size(); ++i) {
		const Version& a = s.versions[i];
		const Version& b = s.versions[top];
		if (a.count > b.count || (a.count == b.count && a.clean > b.clean)) top = i;
	}
	s.kept = top;
	if (s.versions.size() == 1 && !s.failed && !s.misplaced) {
		// The same every time: sure where some read did not flag it (and where the music broke off
		// into silence in it, once it came so `agree` times).
		const Version& v = s.versions[0];
		if (s.dead && v.count < options_.agree) {
			s.settled = false;
			s.unsure.assign(kWords, 1);
			return;
		}
		// (Read again, it is sure where both readings count: what a drive may have given from its memory is no second.)
		const int needed = s.again && !s.proven && !s.unconfirmed ? 2 : 1;
		if (v.clean >= needed || v.flagged.empty()) {
			s.settled = v.clean >= needed;
			if (!s.settled) s.unsure.assign(kWords, 1);
			return;
		}
		bool all = true;
		for (int w = 0; w < kWords; ++w)
			if (v.count - v.flagged[(size_t)w] < needed) {
				if (s.unsure.empty()) s.unsure.assign(kWords, 0);
				s.unsure[(size_t)w] = 1;
				all = false;
			}
		s.settled = all;
		return;
	}
	// The drive's silence: a run of zeros in one reading where another reading has sound (most of
	// its frames not silent: silence read wrongly has a few odd samples).
	int total = 0;
	for (const Version& v : s.versions) total += v.count;
	const size_t index = (size_t)(&s - sectors_.data());
	auto sound_reads = [&](int f, int e, const Version& v) {
		int sound = 0;
		for (const Version& u : s.versions) {
			if (&u == &v) continue;
			int loud = 0;
			for (int g = f; g < e; ++g) loud += !frame_silent(u.data, g);
			if (loud * 2 > e - f) sound += u.count;
		}
		return sound;
	};
	auto others_sound = [&](int f, int e, const Version& v) { return sound_reads(f, e, v) > 0; };
	for (Version& v : s.versions) {
		v.muted.clear();
		for (int f = 0; f < kCdSectorFrames;) {
			if (!frame_silent(v.data, f)) {
				++f;
				continue;
			}
			int e = f;
			while (e < kCdSectorFrames && frame_silent(v.data, e)) ++e;
			if (e - f >= kDeadFrames && others_sound(f, e, v)) {
				// The music stops dead into it and starts again out of it (the frames on both sides,
				// in this reading or the sector next to it as it stands, are loud), or most readings
				// have sound there.
				const uint8_t* before = f > 0 ? v.data.data() + (size_t)(f - 1) * 4 : neighbour(index, -1);
				const uint8_t* after = e < kCdSectorFrames ? v.data.data() + (size_t)e * 4 : neighbour(index, +1);
				const bool dead = before && after && frame_loud(before) && frame_loud(after);
				if (dead || (e - f >= kMuteFrames && sound_reads(f, e, v) * 2 > total)) {
					if (v.muted.empty()) v.muted.assign(kWords, 0);
					std::fill(v.muted.begin() + 2 * f, v.muted.begin() + 2 * e, 1);
				}
			}
			f = e;
		}
	}
	// Each sample by itself: the value most readings gave, settled where it came `agree` times,
	// more often than any other, and once unflagged.
	s.blend.assign(kCdSectorBytes, 0);
	bool all = true;
	struct Vote {
		uint16_t value;
		int count, clean;
	};
	std::vector<Vote> votes;
	for (int w = 0; w < kWords; ++w) {
		votes.clear();
		for (int pass = 0; pass < 2 && votes.empty(); ++pass)
			for (const Version& v : s.versions) {
				if (pass == 0 && !v.muted.empty() && v.muted[(size_t)w]) continue;
				const uint16_t value = word_at(v.data, w);
				const int clean = v.count - (v.flagged.empty() ? 0 : std::min<int>(v.count, v.flagged[(size_t)w]));
				auto it = std::find_if(votes.begin(), votes.end(), [&](const Vote& x) { return x.value == value; });
				if (it == votes.end()) votes.push_back({value, v.count, clean});
				else {
					it->count += v.count;
					it->clean += clean;
				}
			}
		size_t best = 0;
		int second = 0;
		for (size_t i = 1; i < votes.size(); ++i)
			if (votes[i].count > votes[best].count || (votes[i].count == votes[best].count && votes[i].clean > votes[best].clean)) best = i;
		for (size_t i = 0; i < votes.size(); ++i)
			if (i != best) second = std::max(second, votes[i].count);
		const Vote& b = votes[best];
		s.blend[(size_t)2 * w] = (uint8_t)b.value;
		s.blend[(size_t)2 * w + 1] = (uint8_t)(b.value >> 8);
		if (!(b.count >= options_.agree && b.clean >= 1 && b.count > second)) {
			if (s.unsure.empty()) s.unsure.assign(kWords, 0);
			s.unsure[(size_t)w] = 1;
			all = false;
		}
	}
	s.settled = all;
}

bool SecureReader::ask(int32_t lsn, int n, uint8_t* audio, uint8_t* c2, uint8_t* q, double* took) {
	if (took) *took = 0;
	if (!go_on()) return false;
	const double began = drive_.clock();
	const bool came = drive_.read_audio(lsn, n, audio, c2, q, nullptr);
	const double seconds = drive_.clock() - began;
	if (took) *took = seconds;
	if (came) traits_.asked += n;                  // (what does not come pushes nothing out)
	traits_.failed = !came;
	const size_t place = (size_t)(lsn + kBefore), behind = place + (size_t)n;
	if (traits_.asked_at.size() < behind) traits_.asked_at.resize(behind, -1);
	for (size_t i = place; i < behind; ++i) traits_.asked_at[i] = traits_.asked;
	// (Of a read that takes the disc's time the last sector came from there, the first may have been read ahead.)
	if (came && traits_.from_memory < 1 && seconds > traits_.from_memory + n * kNoDisc * 2) {
		if (traits_.read_at.size() < behind) traits_.read_at.resize(behind, -1);
		traits_.read_at[behind - 1] = traits_.asked;
	}
	if (came && seconds >= kStall) note_slow(traits_.slow_gave, lsn, n, audio);
	return came;
}

int64_t SecureReader::asked_at(int32_t lsn) const {
	const size_t place = (size_t)(lsn + kBefore);
	return place < traits_.asked_at.size() ? traits_.asked_at[place] : -1;
}

bool SecureReader::slow_place(int32_t lsn, int n) const {
	const auto it = traits_.slow_gave.lower_bound(lsn);
	return it != traits_.slow_gave.end() && it->first < lsn + n;
}

bool SecureReader::given_again(int32_t lsn, const uint8_t* data) const {
	const auto it = traits_.slow_gave.find(lsn);
	return it != traits_.slow_gave.end() && (it->second || silent_sector(data));
}

bool SecureReader::quick(const ReadWay& way, int32_t lsn, int n) {
	const ReadWay now = drive_.way();
	drive_.set_way(way);
	const int piece = std::clamp(way.sectors, 1, n);
	std::vector<uint8_t> audio((size_t)piece * kCdSectorBytes), c2((size_t)piece * kCdC2Bytes);
	const double began = drive_.clock();
	int silent = 0;
	bool good = true;
	for (int at = 0; at < n && good; at += piece) {
		const int count = std::min(piece, n - at);
		++reads_;
		good = ask(lsn + at, count, audio.data(), way.c2 ? c2.data() : nullptr, nullptr) && drive_.clock() - began < kStall / 2;
		for (int i = 0; i < count && good; ++i) {
			const uint8_t* const d = audio.data() + (size_t)i * kCdSectorBytes;
			silent = std::all_of(d, d + kCdSectorBytes, [](uint8_t b) { return b == 0; }) ? silent + 1 : 0;
			good = silent < std::min(kEmptySectors, n);
		}
	}
	drive_.set_way(now);
	return good;
}

std::vector<uint8_t> SecureReader::known_near(int32_t lsn, int n, int count, int32_t& from) const {
	std::vector<uint8_t> known;
	const auto good = [&](int64_t i) {
		const Sector& s = sectors_[(size_t)i];
		return s.readable && s.settled && s.versions.size() == 1 && s.versions[0].clean > 0 && !s.flagged && !s.failed && !s.misplaced && !s.dead && !silent_sector(s.versions[0].data.data());
	};
	const int64_t here = lsn - first_lsn_, size = (int64_t)sectors_.size();
	const auto look = [&](int64_t start, int step) {
		int run = 0;
		for (int64_t i = start, looked = 0; i >= 0 && i < size && looked < 4000 && known.empty(); i += step, ++looked) {
			run = good(i) ? run + 1 : 0;
			if (run < count) continue;
			const int64_t first = step < 0 ? i : i - count + 1;
			from = first_lsn_ + (int32_t)first;
			for (int64_t k = first; k < first + count; ++k) known.insert(known.end(), sectors_[(size_t)k].versions[0].data.begin(), sectors_[(size_t)k].versions[0].data.end());
		}
	};
	// Before it, else after it (a second pass).
	look(here - 1, -1);
	look(here + n, 1);
	return known;
}

uint32_t SecureReader::form(const ReadWay& way, bool c2, bool q, bool alone) {
	return (uint32_t)way.by | (uint32_t)(c2 ? way.c2 : 0) << 4 | (q ? way.q_first ? 2u : 1u : 0u) << 16 | (uint32_t)alone << 20;
}

bool SecureReader::trusted(int32_t lsn, int n, bool c2, bool q) {
	const ReadWay& way = traits_.way;
	const uint32_t as = form(way, c2, q, n == 1);
	const auto in = [&](const std::vector<uint32_t>& list) { return std::find(list.begin(), list.end(), as) != list.end(); };
	if (in(traits_.proven)) return true;
	if (in(traits_.disproved) || form_trials_ >= kMostFormTrials) return false;
	int32_t from = 0;
	const int count = n == 1 ? kKnownAlone : std::max(kKnownAlone, way.sectors);
	const std::vector<uint8_t> known = known_near(lsn, n, count, from);
	if (known.empty()) return false;               // (nothing to measure it by yet)
	++form_trials_;
	if (!flush(from, true)) return false;
	drive_.set_way(way);
	std::vector<uint8_t> audio((size_t)count * kCdSectorBytes), flags((size_t)count * kCdC2Bytes), places((size_t)count * 12);
	const int piece = n == 1 ? 1 : count;
	int otherwise = 0, elsewhere = 0;
	for (int i = 0; i < count; i += piece) {
		const double began = drive_.clock();
		++reads_;
		if (!ask(from + i, piece, audio.data() + (size_t)i * kCdSectorBytes, c2 ? flags.data() + (size_t)i * kCdC2Bytes : nullptr, q ? places.data() + (size_t)i * 12 : nullptr) ||
		    drive_.clock() - began >= kStall)
			return false;                          // (tried again at the next need)
	}
	for (int i = 0; i < count; ++i) {
		otherwise += std::memcmp(audio.data() + (size_t)i * kCdSectorBytes, known.data() + (size_t)i * kCdSectorBytes, kCdSectorBytes) != 0 || (c2 && flagged_sector(flags.data() + (size_t)i * kCdC2Bytes));
		if (!q) continue;
		const SubQ s = parse_subq(places.data() + (size_t)i * 12);
		elsewhere += !s.ok || s.absolute != from + i + q_skew_;
	}
	if (otherwise == 0 && elsewhere * 2 <= count) {
		traits_.proven.push_back(as);
		return true;
	}
	if (form_trials_ >= 2) traits_.disproved.push_back(as);     // (a sector may come wrongly for once)
	return false;
}

bool SecureReader::proves(ReadWay& way, int32_t lsn, int n, bool& q) {
	const ReadWay now = drive_.way();
	int32_t from = 0;
	// The plain block read is the measure itself: what is known may hold a sector that came wrongly for once.
	const auto measure = [](const ReadWay& w) { return w.by == ReadWay::By::ReadCd && !w.c2 && w.sectors > 1; };
	std::vector<uint8_t> known;
	if (!measure(way)) known = known_near(lsn, n, kKnown, from);
	// The stretch in pieces the way takes; false where a read fails or takes seconds.
	const auto read = [&](const ReadWay& as, int32_t at, int count, std::vector<uint8_t>& audio, std::vector<uint8_t>* flags, std::vector<uint8_t>* places) {
		drive_.set_way(as);
		const int piece = std::clamp(as.sectors, 1, std::max(1, drive_.largest_read()));
		audio.assign((size_t)count * kCdSectorBytes, 0);
		if (flags) flags->assign((size_t)count * kCdC2Bytes, 0);
		if (places) places->assign((size_t)count * 12, 0);
		for (int i = 0; i < count; i += piece) {
			if (!go_on()) return false;
			const double began = drive_.clock();
			++reads_;
			if (!ask(at + i, std::min(piece, count - i), audio.data() + (size_t)i * kCdSectorBytes, flags ? flags->data() + (size_t)i * kCdC2Bytes : nullptr,
			                       places ? places->data() + (size_t)i * 12 : nullptr) || drive_.clock() - began >= kStall)
				return false;
		}
		return true;
	};
	std::vector<uint8_t> audio, flags, places;
	if (known.empty()) {
		// Nothing is known yet: the place itself, alike twice as every program reads a disc (plainly, several sectors
		// a read), or by a plain way further down where it cannot be read so. That one is the measure of all others, and
		// of itself; no other is of itself, nor is one asked where the first came two ways.
		from = lsn;
		const uint32_t asked = form(way, false, false, way.sectors == 1);
		for (const ReadWay& m : read_ways()) {
			if (m.c2 || (form(m, false, false, m.sectors == 1) == asked && !measure(m))) continue;
			if (!go_on()) break;
			std::vector<uint8_t> again;
			// (Silence measures nothing: then further on.)
			bool came = false;
			for (const int32_t on : {0, 100, 500, 1500}) {
				from = lsn + on;
				if (from + n > program_end(drive_.toc())) break;
				came = read(m, from, n, audio, nullptr, nullptr);
				if (!came || !std::all_of(audio.begin(), audio.end(), [](uint8_t b) { return b == 0; })) break;
				came = false;
			}
			if (!came) continue;
			if (!flush(from, true)) {
				if (stopping_) break;
				// Its memory cannot be emptied here (a disc too short for it). To be read as every program reads a disc is
				// taken all the same, over a way it stalls at: what comes is judged by a second reading and the sums anyway.
				if (!measure(way) || !measure(m)) continue;
				known = std::move(audio);
				break;
			}
			if (!read(m, from, n, again, nullptr, nullptr)) continue;
			if (audio == again) known = std::move(audio);
			break;
		}
		if (known.empty()) {
			drive_.set_way(now);
			return false;
		}
	}
	const int count = (int)(known.size() / kCdSectorBytes);
	const auto alike = [&](const ReadWay& as, bool with_q) {
		if (!read(as, from, count, audio, as.c2 ? &flags : nullptr, with_q ? &places : nullptr) || audio != known) return false;
		int flagged = 0;
		for (int i = 0; as.c2 && i < count; ++i) flagged += flagged_sector(flags.data() + (size_t)i * kCdC2Bytes);
		return flagged * 10 <= count;
	};
	// (Twice, since a sector may come wrongly for once; a way that spoils the audio does it each time.)
	const bool same = alike(way, false) || alike(way, false);
	if (same) traits_.proven.push_back(form(way, way.c2 > 0, false, way.sectors == 1));
	q = false;
	if (same && use_q_ && way.by == ReadWay::By::ReadCd)
		for (const bool first : {way.q_first, !way.q_first}) {
			ReadWay as = way;
			as.q_first = first;
			if (!alike(as, true)) continue;
			int right = 0, wrong = 0;
			for (int i = 0; i < count; ++i) {
				const SubQ s = parse_subq(places.data() + (size_t)i * 12);
				if (s.ok) ++(s.absolute == from + i + q_skew_ ? right : wrong);
			}
			if (right * 2 < count || wrong * 10 > right) continue;
			way.q_first = first;
			traits_.proven.push_back(form(way, way.c2 > 0, true, way.sectors == 1));
			q = true;
			break;
		}
	drive_.set_way(now);
	return same;
}

void SecureReader::change_to(const ReadWay& way, bool q, int32_t lsn, const std::string& why) {
	traits_.changes.push_back("from sector " + std::to_string(lsn) + " on " + way.words() + ": " + why);
	traits_.way = way;
	if (use_q_ && !q && way.by == ReadWay::By::ReadCd) {
		traits_.changes.back() += "; it has no Q that way";
		use_q_ = traits_.q = false;
	}
	traits_.pace = 0;          // (measured for another way)
	drive_.set_way(way);
	usual_ = 0;
	// What the way before left in the drive's memory is not this one's.
	if (flush(lsn, true)) traits_.stalled = false;
	silent_to_ = INT32_MIN;
	watched_ = best_pace_ = 0;
	watched_sectors_ = 0;
}

void SecureReader::without_q(int32_t lsn, const std::string& why) {
	traits_.changes.push_back("from sector " + std::to_string(lsn) + " on without each sector's place (Q): " + why);
	use_q_ = traits_.q = false;
	if (flush(lsn, true)) traits_.stalled = false;
	watched_ = 0;
	watched_sectors_ = watched_lost_ = 0;
}

bool SecureReader::other_way(int32_t lsn, int n, bool q) {
	// Every way tried costs seconds where the disc is damaged: looked for at the first stalls, then ever more rarely.
	if (traits_.stalls < traits_.next_search) return false;
	traits_.next_search = traits_.stalls + std::min<int64_t>(traits_.stalls, 32);
	const double began = drive_.clock();
	const auto found = [&] {
		if (q && use_q_) {
			// At once without the Q, and seconds with it, one after the other and past its memory each time.
			std::vector<uint8_t> audio((size_t)n * kCdSectorBytes), c2((size_t)n * kCdC2Bytes), places((size_t)n * 12);
			bool blame = true;
			for (int turn = 0; turn < 2 && blame; ++turn) {
				blame = flush(lsn, true) && quick(traits_.way, lsn, n);
				if (turn == 1 || !blame) break;
				double took = 0;
				blame = flush(lsn, true);
				if (blame) ask(lsn, n, audio.data(), traits_.c2 && traits_.way.c2 ? c2.data() : nullptr, places.data(), &took);
				blame = blame && took >= kStall;
			}
			if (blame && go_on()) {
				without_q(lsn, "the drive stalled where it was asked for, and gave the same sectors at once without it");
				return true;
			}
		}
		if (!traits_.c2 || !traits_.way.c2 || traits_.way.by != ReadWay::By::ReadCd) return false;
		// Only ways further down the list, so that a drive that stalls at each comes to an end.
		bool behind = false;
		for (ReadWay way : read_ways()) {
			if (!go_on()) return false;
			way.q_first = traits_.way.q_first;
			bool has_q = false;
			if (behind && way.c2 && quick(way, lsn, n) && proves(way, lsn, n, has_q)) {
				change_to(way, has_q, lsn, "the drive stalled over the way before, and gave the same sectors at once this way");
				return true;
			}
			behind = behind || (way.c2 == traits_.way.c2 && (way.sectors == 1) == (traits_.way.sectors == 1));
		}
		return false;
	}();
	traits_.trying += drive_.clock() - began;
	return found;
}

double SecureReader::pace_at(const ReadWay& way, int32_t lsn, bool with_q) {
	drive_.set_way(way);
	const int piece = std::clamp(way.sectors, 1, std::max(1, drive_.largest_read()));
	std::vector<uint8_t> audio((size_t)piece * kCdSectorBytes), c2((size_t)piece * kCdC2Bytes), places((size_t)piece * 12);
	const double began = drive_.clock();
	int read = 0;
	bool came = true;
	while (read + piece <= kTrial && came && drive_.clock() - began < 4) {
		came = ask(lsn + read, piece, audio.data(), way.c2 && traits_.c2 ? c2.data() : nullptr, with_q ? places.data() : nullptr);
		read += piece;
		++reads_;
	}
	return came ? read / 75.0 / std::max(1e-6, drive_.clock() - began) : 0;
}

void SecureReader::watch(int32_t next, int32_t end, int sectors, double seconds, int lost) {
	watched_sectors_ += sectors;
	watched_ += seconds;
	watched_lost_ += lost;
	traits_.reading += seconds;
	if (watched_sectors_ < kWatched && watched_ < kWatchedSeconds) return;
	// (A drive that refuses what it is asked for is quick about it, and gets nowhere.)
	const bool nothing = watched_lost_ * 2 >= watched_sectors_;
	const double pace = nothing ? 0 : watched_sectors_ / 75.0 / std::max(1e-6, watched_);
	if (nothing) traits_.nothing += std::max<int64_t>(watched_sectors_, (int64_t)(5 * watched_));
	watched_sectors_ = watched_lost_ = 0;
	watched_ = 0;
	best_pace_ = std::max(best_pace_, pace);
	const double can = std::max(best_pace_, traits_.pace);
	// Slower than the music, and either far below what it did before or never seen to do better.
	if (pace >= 1 || (can > pace * 1.5 && can < pace * 5) || (traits_.trials >= kMostTrials && traits_.trying > traits_.reading / 10 && traits_.nothing < traits_.next_nothing)) return;
	if (next + kTrial * 3 > end) return;
	if (traits_.nothing >= traits_.next_nothing) traits_.next_nothing = 2 * traits_.nothing;
	const ReadWay now = traits_.way;
	const bool q_now = use_q_ && now.by == ReadWay::By::ReadCd && (!traits_.q_slow || tested_);
	struct Other {
		ReadWay way;
		int kbs;                                   // the speed it is tried at
		bool drops_q = false;
	};
	std::vector<Other> others;
	const int slower = 8 * 176;
	if (q_now) others.push_back({now, traits_.kbs, true});
	bool behind = false;
	for (const ReadWay& way : read_ways()) {
		const bool same = way.by == now.by && way.c2 == now.c2 && (way.sectors == 1) == (now.sectors == 1);
		if (behind && (way.sectors > 1 || way.c2)) others.push_back({way, traits_.kbs});
		behind = behind || same;
	}
	if (traits_.kbs == 0) others.push_back({now, slower});
	++traits_.trials;
	int32_t place = next;
	bool recovered = false;                    // the way it has does well again: what was slow was the place, not the way
	const double began = drive_.clock();
	// How fast one of them reads on the sectors that come next, in turn with the way it has (other, own, other), each on
	// sectors of its own: those the one before read are in the drive's memory. 0 where it does not do better.
	const auto better = [&](const Other& o) -> double {
		ReadWay way = o.way;
		way.q_first = now.q_first;
		const auto at_other = [&](int32_t lsn) {
			if (o.kbs != traits_.kbs) drive_.set_speed(o.kbs);
			const double p = pace_at(way, lsn);
			if (o.kbs != traits_.kbs) drive_.set_speed(traits_.kbs);
			drive_.set_way(now);
			return p;
		};
		// (Near the disc's end there is no room for all of them: then on what was read long ago.)
		if (place + 3 * kTrial > end && place > next) place = std::max<int32_t>(0, next - 60 * kTrial);
		const int32_t at = place;
		if (!go_on() || at + 3 * kTrial > end) return 0;
		place += 3 * kTrial;
		const double first = at_other(at);
		if (first < 1 || first < pace * 3) return 0;
		// (What it may have in its memory still it gives at once however it is asked: that is no sign of its way.)
		const int64_t then = std::max(asked_at(at + kTrial), asked_at(at + 2 * kTrial - 1));
		const bool kept = traits_.caches && then >= 0 && traits_.asked - then <= std::max<int64_t>(traits_.cache_sectors, traits_.memory_holds);
		const double again = kept ? 0 : pace_at(now, at + kTrial, q_now);
		recovered = again >= 1 && again * 3 > first;
		const double second = again > 0 && again * 3 > first ? 0 : at_other(at + 2 * kTrial);
		return second < 1 || second < std::max(again, pace) * 3 ? 0 : second;
	};
	const auto take = [&](const Other& o, double can_do) {
		char why[160];
		std::snprintf(why, sizeof why, "the drive read at %.1f times the music's pace, and at %.1f this way", pace, can_do);
		if (o.drops_q) {
			if (!traits_.q_slow && !tested_ && !nothing && traits_.c2 && now.c2) {
				// From now on only where the pointers tell of damage, and at second readings. (Not at all where nothing comes
				// with it, or there are no pointers to tell.)
				traits_.q_slow = true;
				traits_.changes.push_back("from sector " + std::to_string(next) + " on with each sector's place (Q) only where there is damage: " + why);
			} else without_q(next, why);
			return true;
		}
		ReadWay way = o.way;
		way.q_first = now.q_first;
		bool q = false;
		if (o.kbs != traits_.kbs) drive_.set_speed(o.kbs);
		const bool proved = proves(way, next, kKnown, q);
		if (o.kbs != traits_.kbs) drive_.set_speed(traits_.kbs);
		if (!proved) return false;
		if (o.kbs != traits_.kbs) {
			traits_.kbs = o.kbs;
			drive_.set_speed(o.kbs);
			change_to(way, q, next, std::string(why) + " (held to 8x)");
		} else change_to(way, q, next, why);
		return true;
	};
	const auto changed = [&] {
		for (size_t i = 0; i < others.size() && !recovered && go_on(); ++i) {
			const double can_do = better(others[i]);
			if (can_do == 0) continue;
			// Those before it are to be preferred, and may only have been tried where the disc is damaged: once more each.
			for (size_t k = 0; k < i; ++k)
				if (const double p = better(others[k]); p > 0 && take(others[k], p)) return true;
			if (take(others[i], can_do)) return true;
		}
		return false;
	}();
	traits_.trying += drive_.clock() - began;
	if (!changed) drive_.set_way(now);
}

bool SecureReader::took_seconds(double seconds, int n) {
	const double limit = n > 1 ? std::clamp(3 * n * usual_, kStall, kSlowest) : kStall;
	const double each = seconds / n;
	// (What came from its memory says nothing of how it reads the disc.)
	if (each >= kNoDisc || usual_ <= kNoDisc) usual_ = usual_ <= 0 ? each : 0.9 * usual_ + 0.1 * std::min(each, 3 * usual_);
	usual_ = std::min(usual_, 0.2);
	return seconds >= limit;
}

bool SecureReader::read_checked(int32_t lsn, int n, uint8_t* audio, uint8_t* c2, uint8_t* q, std::vector<uint8_t>& empty) {
	const auto nothing = [&](int i) { return silent_sector(audio + (size_t)i * kCdSectorBytes); };
	empty.clear();
	bool fresh = false;                        // the drive's memory was emptied right before
	for (int again = 0;; ++again) {
		if (!go_on()) return false;
		double took = 0;
		const bool came = ask(lsn, n, audio, c2, q, &took);
		slow_ = took_seconds(took, n);
		if (slow_) {
			++traits_.stalls;
			silent_to_ = INT32_MIN;
		}
		// The longest stretch of whole sectors of silence; and whether there is any of it (a stall may
		// leave less than a sector).
		int first = 0, length = 0;
		for (int i = 0, run = 0; came && i < n; ++i) {
			run = nothing(i) ? run + 1 : 0;
			if (run > length) {
				length = run;
				first = i + 1 - run;
			}
		}
		const bool silence = length >= std::min(kEmptySectors, n);
		if (slow_ && (!came || length > 0)) traits_.stalled = true;
		if (slow_ && again == 0 && (!came || silence)) {
			++stalls_;
			// Some drives stall over error pointers asked for in one way or another, and then refuse the
			// read or give silence: from here on another way. (The caller then reads the sectors one by one.)
			if ((n > 1 || traits_.way.sectors == 1) && other_way(lsn, n, q != nullptr)) return false;
		}
		if (!came) return false;
		++reads_;
		if (!silence) return true;
		if (!slow_) {
			// Quickly given: the disc's own silence, unless this drive has stalled. Then it is asked
			// again past its memory, but a silence that goes on from one found so is not (a hidden
			// song lies behind minutes of it).
			if (!traits_.stalled || fresh || (again == 0 && first == 0 && lsn == silent_to_)) {
				if (first + length == n) silent_to_ = lsn + n;
				return true;
			}
		}
		// Silence after seconds: a block is asked for again, twice, since a drive that stalls gives it the
		// next time (first at once: music then is no answer from its memory); a sector by itself is
		// settle()'s, which comes to it again and again.
		const bool more = slow_ ? n > 1 && !settling_ && again < 2 : again < 3;
		if (more && slow_ && again == 0) continue;
		if (!more || !(fresh = flush(lsn, true))) {
			empty.assign((size_t)n, 0);
			for (int i = 0; i < n; ++i) empty[(size_t)i] = nothing(i);
			return true;
		}
	}
}

bool SecureReader::read_into(int32_t first, int count, int64_t& done, int64_t total, bool alone, bool ends_with) {
	const int block = std::max(1, drive_.largest_read());
	std::vector<uint8_t> audio((size_t)block * kCdSectorBytes), c2((size_t)block * kCdC2Bytes), q((size_t)block * 12);
	uint8_t* pointers = nullptr;
	uint8_t* places = nullptr;
	std::vector<uint8_t> empty;
	// What is asked for with the audio, from what is known of the drive at that moment: any read may
	// change the way it is asked, or show that it has no Q. A drive that is slow with the Q is asked for it at the
	// first reading only where the pointers flag something (`all`): what comes from another place comes
	// behind a sector it could not read. True where the Q was left out for that.
	const auto aim = [&](bool all) {
		pointers = traits_.c2 && traits_.way.c2 ? c2.data() : nullptr;
		const bool has = use_q_ && traits_.way.by == ReadWay::By::ReadCd, spare = traits_.q_slow && pointers && !settling_ && !tested_;
		places = has && (all || !spare) ? q.data() : nullptr;
		return has && !places;
	};
	// What a read gave, sector by sector: counted where it is the sector asked for.
	bool believed = true;
	const auto take = [&](int32_t lsn, int n, int32_t want, int wanted) {
		const std::vector<int> right = places ? placed(places, n, lsn, q_skew_) : std::vector<int>((size_t)n, 1);
		for (int i = want - lsn; i < want - lsn + wanted; ++i) {
			Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
			s.slow += slow_;
			if (!empty.empty() && empty[(size_t)i]) {
				s.failed = true;
				++s.reads;
				choose(s);
			} else if (right[(size_t)i] >= 0) {
				const uint8_t* const data = audio.data() + (size_t)i * kCdSectorBytes;
				const bool stale = stale_ || late_.count(lsn + i) > 0;
				add(s, data, pointers ? pointers + (size_t)i * kCdC2Bytes : nullptr, right[(size_t)i] > 0 && believed && !slow_ && !stale && !given_again(lsn + i, data), stale);
			} else {
				++s.reads;
				++s.misplaced;
				choose(s);
			}
		}
	};
	const auto read = [&](int32_t lsn, int n, bool all) {
		const bool left_out = aim(all);
		believed = trusted(lsn, n, pointers, places);
		const bool came = read_checked(lsn, n, audio.data(), pointers, places, empty);
		return std::pair{came, left_out};
	};
	for (int at = 0; at < count;) {
		const int whole = alone ? 1 : std::clamp(traits_.way.sectors, 1, block);
		const int n = std::min(whole, count - at);
		const int32_t lsn = first + at;
		// Always asked for as many sectors as the way was tried with: a drive may do otherwise with a few. What is more
		// than wanted is read and left.
		int32_t from = lsn;
		int len = n;
		if (n < whole) {
			const int32_t lowest = traits_.before_zero ? -150 : 0, highest = program_end(drive_.toc()) + (traits_.past_end ? 16 : 0);
			from = std::max(lowest, std::min(ends_with ? lsn + n - whole : lsn, highest - whole));
			len = std::min(whole, highest - from);
		}
		const double asked = drive_.clock();
		const size_t changed_before = traits_.changes.size();
		int before = 0, proofs = 0;
		for (int i = 0; i < n; ++i) before += sectors_[(size_t)(lsn + i - first_lsn_)].proofs;
		auto [came, left_out] = read(from, len, false);
		if (came && left_out && std::any_of(c2.begin(), c2.begin() + (ptrdiff_t)len * kCdC2Bytes, [](uint8_t b) { return b != 0; })) came = read(from, len, true).first;
		if (came) {
			take(from, len, lsn, n);
		} else {
			// One by one, each three times at most: the block failed for one sector of it, or for all.
			// One that takes seconds, or that lies behind several that came to nothing, once: settle()
			// asks for them again.
			int hopeless = 0;
			for (int i = 0; i < n && !stopping_; ++i) {
				bool got = false;
				for (int attempt = 0; attempt < (hopeless >= 3 ? 1 : 3) && !got && !stopping_; ++attempt) {
					got = read(lsn + i, 1, true).first;
					if (slow_) break;
				}
				hopeless = got && empty.empty() ? 0 : hopeless + 1;
				if (got) {
					take(lsn + i, 1, lsn + i, 1);
					continue;
				}
				Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
				s.failed = true;
				s.slow += slow_;
				++s.reads;
				choose(s);
			}
		}
		if (stopping_) return false;
		int lost = 0;
		for (int i = 0; i < n; ++i) {
			const Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
			proofs += s.proofs;
			lost += s.versions.empty();
		}
		if (settling_) {
			const double took = drive_.clock() - asked;
			traits_.reading += took;
			for (int i = 0; i < n; ++i) {
				Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
				++s.settling;
				if (proofs == before) s.vain += took;
			}
			if (proofs == before) traits_.vain += took;
		}
		at += n;
		done += n;
		if (!settling_ && traits_.changes.size() == changed_before) watch(first + at, program_end(drive_.toc()), n, drive_.clock() - asked, lost);
		if (!step(done, total)) return false;
	}
	return true;
}

bool SecureReader::comes(int32_t lsn, int n, double* took) {
	double seconds = 0;
	if (spare_.size() < (size_t)n * kCdSectorBytes) spare_.resize((size_t)n * kCdSectorBytes);
	const bool came = ask(lsn, n, spare_.data(), nullptr, nullptr, &seconds) && seconds < kStall;
	if (took) *took = seconds;
	return came;
}

// Where the head is sent before a sector is timed: far from it, and there what was asked for longest ago, so that it goes;
// of the stretches in `spared` none, or (`all_the_same`) the end of the last where there is nothing else.
std::vector<int32_t> SecureReader::far_from(int32_t lsn, int n, const std::set<int32_t>& spared, bool all_the_same) const {
	const int32_t first = program_begin(drive_.toc()), last = program_end(drive_.toc());
	std::vector<std::tuple<bool, int64_t, int32_t>> places;
	int32_t most = 0;
	for (int32_t at = first / kShunned; at <= (last - 1) / kShunned; ++at) {
		const bool spare = spared.count(at) > 0;
		const int32_t to = std::max(std::max(first, at * kShunned), spare ? std::min(last, (at + 1) * kShunned) - 2 * n : 0);
		if (traits_.shunned.count(at) || (spare && !all_the_same) || std::abs(to - lsn) < 4 * kMarksApart) continue;
		most = std::max(most, std::abs(to - lsn));
		places.emplace_back(spare, spare ? -(int64_t)to : std::max(asked_at(to), asked_at(std::min(last - 1, (at + 1) * kShunned - 1))), to);
	}
	std::erase_if(places, [&](const auto& p) { return std::abs(std::get<2>(p) - lsn) < most / 2; });
	constexpr size_t kTries = 3;
	std::partial_sort(places.begin(), places.begin() + (ptrdiff_t)std::min(kTries, places.size()), places.end());
	std::vector<int32_t> out;
	for (size_t i = 0; i < std::min(kTries, places.size()) && (i == 0 || !std::get<0>(places[i])); ++i) out.push_back(std::get<2>(places[i]));
	return out;
}

// What lies just ahead of the head comes at once from any drive, and what lies just behind it nearly so: before a sector is
// timed the head goes elsewhere. How long that took, and how quickly what follows there comes: from the memory, or as it
// passes the head.
SecureReader::Turned SecureReader::turn_away(const std::vector<int32_t>& to, int n) {
	Turned out;
	bool lost = traits_.failed;                    // (from where the head is after a read that failed it may take any time)
	for (const int32_t at : to) {
		double took = 0, next = 0;
		if (!comes(at, n, &took) || (at + 2 * n <= program_end(drive_.toc()) && !comes(at + n, n, &next))) {
			if (stopping_) break;
			lost = true;
			continue;
		}
		if (next > 0) {
			out.quick = std::min(out.quick, next);
			traits_.from_memory = std::min(traits_.from_memory, next);
		}
		if (!lost && out.quick < 1 && took - out.quick > least_jump(out.quick)) {
			out.took = took;
			break;
		}
		lost = false;
	}
	return out;
}

// Whether an answer took longer than one from the drive's memory takes, by as much as a jump of the head does. (One may
// come late from the memory too, though never by so much.) `turned`: how long it took the head to go elsewhere before.
bool SecureReader::longer(double took, double quick, double turned) {
	const double least = least_jump(quick);
	// (What it took to come from there the head needs to go back again.)
	const double jump = turned - quick > least ? turned - quick : traits_.jump;
	const bool is = took - quick > (jump > 0 ? std::clamp(jump / 2, least, std::max(least, kSurely)) : std::max(least, kSurely));
	if (is || turned - quick > least) traits_.jump = std::max(took, turned) - quick;
	// (Late by chance is some milliseconds; this is that much, or as long as the head was seen to take just before.)
	surely_ = took - quick > kSurely || (turned - quick > least && took - quick >= 0.8 * (turned - quick));
	return is;
}

bool SecureReader::from_the_disc(int32_t lsn, int n, double took, const Turned& turned) {
	double again = 0;
	if (!comes(lsn, n, &again)) return false;
	traits_.from_memory = std::min(traits_.from_memory, again);
	// (A drive without a memory, or one that has pushed it out by reading on, takes a turn of the disc for what it has just
	// read.)
	return longer(took, std::min(again, turned.quick), turned.took);
}

SecureReader::Memory SecureReader::shown(int32_t lsn, int n, const std::vector<int32_t>& away) {
	const Turned turned = turn_away(away, n);
	double took = 0;
	if (stopping_ || !comes(lsn, n, &took)) return Memory::Unknown;
	const bool from_disc = from_the_disc(lsn, n, took, turned);
	return stopping_ ? Memory::Unknown : from_disc ? Memory::Emptied : Memory::Held;
}

// How much was read since each of the targets was asked for, by the time it is read again: before it, those before it are
// read once more, which pushes out what was read before as the readings in between did. So the one of the least age tells
// it for all of them. A few that were asked for out of turn (as a measure of another way, or to empty the memory) are left
// out of it where the others are old `enough` without them: the age of the youngest of the rest, or as it is.
int64_t SecureReader::age_of(const std::vector<int32_t>& targets, int64_t enough) const {
	std::vector<int64_t> latest;
	for (size_t k = 0; k < targets.size(); ++k)
		if (const int64_t then = asked_at(targets[k]); then >= 0) latest.push_back(then - std::max<int64_t>(0, (int64_t)k - kReadAhead));
	if (latest.empty()) return INT64_MAX;          // (none of them was ever read)
	const size_t few = std::min<size_t>(targets.size() / 10, 400);
	const auto by = [&](size_t left_out) {
		std::nth_element(latest.begin(), latest.begin() + (ptrdiff_t)left_out, latest.end(), std::greater<>());
		return traits_.asked - latest[left_out];
	};
	const int64_t of_all = by(0);
	if (of_all >= enough || latest.size() <= few) return of_all;
	const int64_t of_most = by(few);
	return of_most >= enough ? of_most : of_all;
}

bool SecureReader::gone_meanwhile(const std::vector<int32_t>& targets, bool thorough) {
	if (traits_.untimed) return false;
	// (Not worth a look where it is known to keep more.)
	const int64_t enough = std::max<int64_t>({traits_.held_after + 1, thorough ? kDefaultFlush : 0, !traits_.caches ? 0 : traits_.cache_sectors > 0 ? traits_.cache_sectors : kLeastFlush});
	const int64_t age = age_of(targets, std::max<int64_t>(enough, kNoneFlush));
	if (age == INT64_MAX) return true;
	if (age < enough) return false;
	const int64_t latest = traits_.asked - age;
	const int count = traits_.marks_in_blocks ? std::max(1, drive_.largest_read()) : 1;
	// What was read at that time shows it, or a little later, for what is asked for here itself; but only what came from the
	// disc then: one that the memory gave may have lain there for long, and is gone sooner than what was read before it.
	const auto read_at = [&](int32_t lsn) {
		const size_t place = (size_t)(lsn + kBefore);
		return place < traits_.read_at.size() ? traits_.read_at[place] : -1;
	};
	std::vector<std::pair<int64_t, int32_t>> tell;
	for (const int64_t from : {latest + (int64_t)kMarksNeeded * (2 * count + 2), latest}) {
		for (const int32_t lsn : targets)
			if (const int64_t then = read_at(lsn); then >= from) tell.emplace_back(then, lsn);
		if (!tell.empty() && traits_.asked - std::min_element(tell.begin(), tell.end())->first >= std::min<int64_t>(enough, age - 1)) break;
		if (from != latest) tell.clear();
	}
	std::sort(tell.begin(), tell.end());
	std::set<int32_t> stretches;
	for (const int32_t lsn : targets) stretches.insert(lsn / kShunned);
	std::vector<std::pair<int64_t, int32_t>> asked;
	// Two that took longer than an answer from a memory does are as good as all; one, where so much was seen to push out what
	// it keeps before. (One answer may be late by any time: the computer was busy.)
	int surely = 0;
	bool will_do = false;
	for (const auto& [then, lsn] : tell) {
		if (will_do || asked.size() >= kMarksNeeded) break;
		if (traits_.shunned.count(lsn / kShunned) || lsn + count > program_end(drive_.toc())) continue;
		// (What lies beside one that was just asked for has been read with it; and those read much later tell of less.)
		if (std::any_of(asked.begin(), asked.end(), [&, at = lsn](const auto& a) { return std::abs(a.second - at) < 4 * kMarksApart; })) continue;
		if (!asked.empty() && then - asked.front().first > kReadOn) break;
		const Memory as = shown(lsn, count, far_from(lsn, count, stretches, true));
		if (as == Memory::Held) traits_.held_after = std::max(traits_.held_after, traits_.asked - then);
		if (as != Memory::Emptied) return false;
		asked.emplace_back(then, lsn);
		surely += surely_;
		will_do = surely >= 2 || (surely_ && traits_.memory_sure > 0 && traits_.asked - then >= traits_.memory_sure);
	}
	// (One by itself may have been answered late from the memory: where there are no more to ask, what is read elsewhere shows it.)
	if (!will_do && asked.size() < kMarksNeeded) return false;
	const int64_t shown_by = asked.back().first;
	// The others may be its memory's still, or were asked for on the way: those push out nothing when they are read again.
	int64_t again = 0;
	for (const int32_t lsn : targets) {
		if (asked_at(lsn) - std::max<int64_t>(0, again - kReadAhead) > shown_by && std::none_of(asked.begin(), asked.end(), [&](const auto& a) { return lsn >= a.second && lsn < a.second + count; })) late_.insert(lsn);
		else ++again;
	}
	if (late_.size() == targets.size()) return false;
	for (const int32_t lsn : targets)
		if (!late_.count(lsn)) traits_.slow_gave.erase(lsn);
	if (const int64_t sure = traits_.asked - shown_by; sure < INT32_MAX && (traits_.memory_sure == 0 || sure < traits_.memory_sure)) traits_.memory_sure = (int)sure;
	return true;
}

// Reads elsewhere until so many sectors were asked for since the targets were.
void SecureReader::read_since(const std::vector<int32_t>& targets, int enough) {
	const int64_t age = age_of(targets, enough);
	// (Where little was read since, all is read that shows it by itself.)
	if (age >= enough || age < enough / 4) return;
	int64_t left = enough - age;
	std::set<int32_t> avoid;
	for (const int32_t lsn : targets) avoid.insert(lsn / kShunned);
	++traits_.emptyings;
	const int32_t begin = program_begin(drive_.toc()), end = program_end(drive_.toc());
	const int block = traits_.way.c2 ? std::max(1, drive_.largest_read()) : std::clamp(traits_.way.sectors, 1, std::max(1, drive_.largest_read()));
	const double began = drive_.clock();
	for (const int32_t stretch : places_elsewhere(targets.front(), (int)left, avoid)) {
		const int32_t to = std::min<int32_t>(end, (stretch + 1) * kShunned);
		for (int32_t at = std::max<int32_t>(begin, stretch * kShunned); at < to && left > 0;) {
			const int count = std::min<int32_t>(block, to - at);
			if (!comes(at, count)) {
				if (!stopping_) traits_.shunned.insert(stretch);
				return;
			}
			traits_.elsewhere += count;
			left -= count;
			at += count;
		}
		if (left <= 0 || drive_.clock() - began >= kMostFlush) return;
	}
}

bool SecureReader::forgotten(const std::vector<int32_t>& targets, bool thorough) {
	too_short_ = false;
	late_.clear();
	if (targets.empty() || drive_.image()) return true;       // (an image on a disk has no memory)
	// What it keeps less what was read since: so much is read elsewhere, and then it is seen whether that did.
	if (traits_.caches && traits_.cache_sectors > 0) read_since(targets, std::max(traits_.cache_sectors, thorough ? kDefaultFlush : 0) + 2 * kMarksApart);
	if (!stopping_ && gone_meanwhile(targets, thorough)) return true;
	late_.clear();
	if (stopping_) return false;
	const int64_t before = traits_.asked;
	if (flush(targets.front(), thorough, &targets)) return true;
	// (With what was read elsewhere now it may have forgotten them all the same.)
	if (!stopping_ && traits_.asked - before > 4 * kMarksApart && gone_meanwhile(targets, thorough)) return true;
	late_.clear();
	return false;
}

bool SecureReader::flush(int32_t near, bool thorough, const std::vector<int32_t>* targets) {
	too_short_ = false;
	if (drive_.image()) return true;
	std::set<int32_t> avoid;
	if (targets)
		for (const int32_t lsn : *targets) avoid.insert(lsn / kShunned);
	else avoid = {near / kShunned, (near + kKnown) / kShunned};
	++traits_.emptyings;
	const bool caches = traits_.caches;
	const int sectors = traits_.cache_sectors;
	for (const int keeps : {0, kDefaultFlush / 2, kDefaultFlush * 2}) {
		if (keeps > 0) {
			// It holds more than was found out.
			if (caches && keeps <= sectors) continue;
			traits_.caches = true;
			traits_.cache_sectors = keeps;
			traits_.memory_sure = 0;
		}
		int got = 0;
		const Memory after = read_elsewhere(near, thorough || keeps > 0, avoid, targets != nullptr, got);
		traits_.elsewhere += got;
		if (stopping_) return false;
		if (after == Memory::Emptied) return true;
		if (too_short_) return false;
		if (after == Memory::Unknown) return false;
		if (keeps == kDefaultFlush * 2 && got >= 2 * keeps) {
			// No drive keeps so much (half of it may have lain there before, and pushed nothing out): this one is as quick
			// as that, and its clock says nothing here.
			traits_.untimed = true;
			traits_.caches = caches;
			traits_.cache_sectors = sectors;
			return true;
		}
	}
	return false;
}

std::vector<int32_t> SecureReader::places_elsewhere(int32_t near, int n, const std::set<int32_t>& avoid) const {
	const int32_t first = program_begin(drive_.toc()), last = program_end(drive_.toc());
	const int32_t begin = first / kShunned, end = (last - 1) / kShunned + 1;
	const int all = std::max<int32_t>(0, end - begin);
	// How many sectors were asked for since each stretch was.
	const int64_t enough = (int64_t)n + kReadOn;
	std::vector<int64_t> age((size_t)all, enough);
	for (int32_t lsn = first; lsn < last; ++lsn)
		if (const int64_t then = asked_at(lsn); then >= 0) age[(size_t)(lsn / kShunned - begin)] = std::min(age[(size_t)(lsn / kShunned - begin)], traits_.asked - then);
	// (Not those that are to be forgotten, nor what lies about them: asked for once more they may stay as if they had just
	// been read.)
	const auto usable = [&](int i) { return !traits_.shunned.count(begin + i) && !avoid.count(begin + i); };
	int best = -1;
	std::tuple<int64_t, bool, int64_t> best_of;
	const int need = n / kShunned + 2;
	for (int i = 0; i < all; ++i) {
		if (!usable(i)) continue;
		int64_t least = enough;
		for (int k = 0; k <= kReadOn / kShunned && k <= i; ++k) least = std::min(least, age[(size_t)(i - k)]);
		int found = 0, last_one = i;
		for (int k = i; k < all && found < need; ++k) {
			if (!usable(k)) continue;
			least = std::min(least, age[(size_t)k] + (int64_t)(k - i) * kShunned);
			last_one = k;
			++found;
		}
		const int64_t middle = ((int64_t)begin + (i + last_one) / 2) * kShunned;
		const std::tuple<int64_t, bool, int64_t> of{std::min(least, enough), found == need, std::abs(middle - near)};
		if (best < 0 || of > best_of) {
			best = i;
			best_of = of;
		}
	}
	std::vector<int32_t> out;
	// (Round the disc's end not up to the first again, which the drive would come to by reading on.)
	const int apart = std::min(kReadOn / kShunned, all / 10 + 1);
	for (int k = 0; best >= 0 && k < all - apart; ++k)
		if (const int i = (best + k) % all; usable(i)) out.push_back(begin + i);
	return out;
}

SecureReader::Memory SecureReader::read_elsewhere(int32_t near, bool thorough, const std::set<int32_t>& avoid, bool targets, int& got) {
	const int32_t begin = program_begin(drive_.toc()), end = program_end(drive_.toc());
	// (A drive that was measured to keep nothing has something read as well: hardly any keeps nothing, and one that gives a
	// block partly from a small memory does not show it by its clock.)
	const int keeps = traits_.cache_sectors > 0 ? traits_.cache_sectors * 2 + 27 : traits_.caches ? kDefaultFlush : kNoneFlush;
	const int n = std::max(keeps, thorough ? kDefaultFlush : 2 * (int)kMarks * kMarksApart);
	const int most = std::max(1, drive_.largest_read());
	int block = traits_.way.c2 ? most : std::clamp(traits_.way.sectors, 1, most);
	got = 0;
	std::vector<int32_t> places;
	if (!targets) {
		// In the middle of a first reading: the track's own sectors are to be read again after it, and what is asked for
		// now and out of turn would have to be forgotten for longer. Those only where there is nothing else.
		std::set<int32_t> own = avoid;
		for (size_t i = 0; i < sectors_.size(); i += kShunned) own.insert((first_lsn_ + (int32_t)i) / kShunned);
		own.insert((first_lsn_ + (int32_t)sectors_.size() - 1) / kShunned);
		places = places_elsewhere(near, n, own);
	}
	if (places.size() * kShunned < (size_t)n) places = places_elsewhere(near, n, avoid);
	// Where the disc is so short that all there is to read is no more than what did not do before, nothing is read for it.
	const bool all_there_is = (int64_t)places.size() * kShunned < n && end - begin < 8 * kDefaultFlush;
	if (all_there_is && (int64_t)places.size() * kShunned <= traits_.too_little) {
		too_short_ = true;
		return Memory::Held;
	}
	const auto not_enough = [&](Memory as) {
		if (all_there_is) {
			too_short_ = true;
			traits_.too_little = std::max<int64_t>(traits_.too_little, (int64_t)places.size() * kShunned);
		}
		return as;
	};
	// (What it gives after seconds here is noted anew.)
	std::map<int32_t, bool> before;
	before.swap(traits_.slow_gave);
	const auto otherwise = [&](Memory as) {
		for (const auto& [lsn, gave] : before) traits_.slow_gave[lsn] |= gave;
		return as;
	};
	// What was the first to be read here must be gone from its memory when the last was: then so is all that was read before
	// it. (A drive that has been quicker than any disc for longer than any memory lasts has a clock that tells nothing. One
	// that was so for a while may have the whole of a short disc in its memory.)
	const bool timed = !traits_.untimed;
	struct Mark {
		int32_t lsn;
		int n, by_then;                    // and how much had come from the disc when it was read
	};
	std::vector<Mark> marks;
	bool in_blocks = false;
	int from_disc = 0;                     // of what came: on a short disc some of it lies in the memory, and pushes nothing out
	int had = 0;                           // places it gave at once, as if it had them in its memory
	int before_it = 0;                     // and what was read before the first that it had not
	const double began = drive_.clock();
	// What came after seconds on the way is itself pushed out by as much as the drive keeps read behind it.
	std::vector<std::pair<int32_t, int>> on_the_way;       // the first sector, and how much had come by then
	double took = 0;
	for (const int32_t stretch : places) {
		if (got >= n + before_it || drive_.clock() - began >= kMostFlush) break;
		const int32_t to = std::min<int32_t>(end, (stretch + 1) * kShunned);
		for (int32_t at = std::max<int32_t>(begin, stretch * kShunned); at < to && drive_.clock() - began < kMostFlush;) {
			if (!go_on()) return otherwise(Memory::Unknown);
			int count = std::min<int32_t>(block, to - at);
			// (Where it has given several places at once it may have most of a short disc: tried again ever further on.)
			const bool first = timed && marks.empty() && (had < 4 || (had < 12 && got >= (200 << (had - 3))));
			const Turned turned = first ? turn_away(far_from(at, traits_.marks_in_blocks ? most : 1, avoid, false), traits_.marks_in_blocks ? most : 1) : Turned{};
			if (first && !traits_.marks_in_blocks) {
				// By itself, so that its time is that of one sector.
				if (comes(at, 1, &took)) count = 1;
				else if (count > 1 && !stopping_ && comes(at, count, &took)) traits_.marks_in_blocks = true;
				else count = 0;
			} else if (!comes(at, count, &took)) {
				if (count > 1 && traits_.way.sectors == 1 && !in_blocks && took < kStall && !stopping_) {
					block = 1;                             // (a drive that takes one sector a command)
					continue;
				}
				count = 0;
			}
			if (stopping_) return otherwise(Memory::Unknown);
			if (count == 0) {
				on_the_way.emplace_back(at, got);
				traits_.shunned.insert(stretch);
				break;
			}
			if (first) {
				// (Where all depends on this one, only what no memory answers so late is believed, as long as there are others.)
				if (!from_the_disc(at, traits_.marks_in_blocks ? count : 1, took, turned) || (!surely_ && had < 8)) {
					if (stopping_) return otherwise(Memory::Unknown);
					++had;                                 // (this one it had: another)
					break;
				}
			}
			if (first) before_it = got;
			if (timed && (first || (!marks.empty() && marks.size() < kMarks && got - before_it >= (int)marks.size() * kMarksApart))) marks.push_back({at, traits_.marks_in_blocks ? count : 1, from_disc});
			in_blocks = in_blocks || count > 1;
			got += count;
			// (No disc turns so fast: what comes sooner lay in the memory, and pushed nothing out.)
			if (first || took > traits_.from_memory + count * kNoDisc * 2) from_disc += count;
			at += count;
		}
	}
	const auto emptied = [&] {
		for (const auto& [lsn, by_then] : on_the_way)
			if (got - by_then >= std::max(keeps, kDefaultFlush)) traits_.slow_gave.erase(traits_.slow_gave.lower_bound(lsn), traits_.slow_gave.lower_bound(lsn + block));
		return Memory::Emptied;
	};
	if (!timed) {
		// (Of all that was to be read: a short disc may lie in its memory whole, and then nothing empties it.) A drive that has
		// trouble all over: what came counts where it is as much as the drive keeps; one that was measured to keep nothing is
		// believed where the disc is too short for more.
		if (got * 4 >= n * 3 || got >= std::max(traits_.caches ? keeps : 0, kLeastFlush) || (!traits_.caches && !thorough)) return emptied();
		return otherwise(not_enough(Memory::Unknown));
	}
	if (marks.empty()) return otherwise(not_enough(had > 0 ? Memory::Held : Memory::Unknown));
	// What it was once seen to keep in this rip it keeps.
	if (got <= traits_.memory_holds) return otherwise(not_enough(Memory::Held));
	// The last of them first, since the drive reads on behind what it is asked for. Three of them, until they have shown it
	// for as little as was read here, then one each time; but on a disc so short that part of it lay there before, always.
	const bool sure = traits_.memory_sure > 0 && traits_.memory_sure <= got && (int64_t)places.size() * kShunned >= 4 * (int64_t)n;
	int gone = 0;
	// (The first, which alone was seen to come from the disc by itself, is always among them.)
	std::vector<size_t> order;
	for (size_t i = marks.size(); i-- > 0;)
		if (i == 0 || (!sure && (marks.size() < kMarks || i > 1))) order.push_back(i);
	for (size_t i = 1; i < marks.size(); ++i)
		if (std::find(order.begin(), order.end(), i) == order.end()) order.push_back(i);
	for (size_t o = 0; o < order.size() && gone < kMarksNeeded; ++o) {
		const size_t i = order[o];
		const Memory as = shown(marks[i].lsn, marks[i].n, far_from(marks[i].lsn, marks[i].n, avoid, false));
		if (stopping_) return otherwise(Memory::Unknown);
		if (as == Memory::Unknown) continue;
		if (as == Memory::Held) {
			traits_.memory_holds = std::max(traits_.memory_holds, from_disc - marks[i].by_then);
			if (traits_.memory_sure <= traits_.memory_holds) traits_.memory_sure = 0;
			return otherwise(not_enough(Memory::Held));
		}
		gone += sure && surely_ ? kMarksNeeded : 1;
	}
	if (gone < kMarksNeeded) return otherwise(not_enough(Memory::Unknown));
	if (!sure) traits_.memory_sure = got;
	return emptied();
}

bool SecureReader::copy() {
	int64_t total = 0, done = 0;
	for (const Sector& s : sectors_) total += s.readable;
	if (!step(0, total)) return false;
	// What was read before the rip (the drive's trial, a disc played) may have come after seconds, and would come at once
	// now. On a disc so short that this costs more than reading it, and may not even do, that is left: what is to confirm
	// a reading is read after the drive has forgotten it all the same.
	if (!traits_.begun) {
		traits_.begun = true;
		if (program_end(drive_.toc()) - program_begin(drive_.toc()) > 2 * kDefaultFlush) flush(first_lsn_, true);
		else if (!drive_.image()) turn_away(far_from(first_lsn_, 1, {}, false), 1);       // (how quickly its memory answers)
		if (stopping_) return false;
	}
	for (size_t i = 0; i < sectors_.size();) {
		if (!sectors_[i].readable) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < sectors_.size() && sectors_[j].readable) ++j;
		if (!read_into(first_lsn_ + (int32_t)i, (int)(j - i), done, total)) return false;
		i = j;
	}
	return true;
}

bool SecureReader::test(int64_t keep_from, int64_t keep_to) {
	std::vector<bool> wanted(sectors_.size(), false);
	int64_t total = 0, done = 0;
	for (size_t i = 0; i < sectors_.size(); ++i) {
		if (!sectors_[i].readable) continue;
		const int32_t lsn = first_lsn_ + (int32_t)i;
		const int64_t a = (int64_t)lsn * kCdSectorFrames - traits_.offset, b = a + kCdSectorFrames;
		const bool proven = keep_to > keep_from && a >= keep_from && b <= keep_to;
		// (What never came is settle()'s: asking for it here as well costs as much again.)
		wanted[i] = !proven && !(sectors_[i].versions.empty() && sectors_[i].reads > 0);
		total += wanted[i];
		// What another proved is right as it came, whatever the drive's pointers said of it.
		sectors_[i].proven = proven;
		if (proven && !sectors_[i].versions.empty()) sectors_[i].settled = true;
	}
	tested_ = true;
	for (size_t i = 0; i < sectors_.size(); ++i)
		if (wanted[i]) {
			sectors_[i].again = true;
			choose(sectors_[i]);
		}
	tested_sectors_ += total;
	if (total == 0) return true;
	size_t first = 0;
	while (!wanted[first]) ++first;
	if (!step(0, total)) return false;
	std::vector<int32_t> targets;
	for (size_t i = first; i < sectors_.size(); ++i)
		if (wanted[i]) targets.push_back(first_lsn_ + (int32_t)i);
	// (A drive that took seconds over some of them is not believed about how much it keeps.)
	stale_ = !forgotten(targets, (traits_.stalled && !traits_.memory_sure) || slow_place(first_lsn_, (int)sectors_.size()));
	const bool too_short = stale_ && too_short_;
	if (stopping_) return false;
	for (size_t i = first; i < sectors_.size();) {
		if (!wanted[i]) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < sectors_.size() && wanted[j]) ++j;
		if (!read_into(first_lsn_ + (int32_t)i, (int)(j - i), done, total)) return false;
		i = j;
	}
	stale_ = false;
	late_.clear();
	// Nothing on this disc empties the drive's memory, and reading them on and on would show no more: what came one way
	// and without a word stands as read once, and is said to be.
	if (too_short)
		for (size_t i = first; i < sectors_.size(); ++i) {
			Sector& s = sectors_[i];
			if (!wanted[i] || s.settled || s.versions.size() != 1 || s.versions[0].clean == 0 || s.flagged || s.failed || s.misplaced || s.slow) continue;
			s.unconfirmed = true;
			choose(s);
		}
	return true;
}

std::vector<int32_t> SecureReader::unconfirmed() const {
	std::vector<int32_t> out;
	for (size_t i = 0; i < sectors_.size(); ++i)
		if (const Sector& s = sectors_[i]; s.unconfirmed && s.settled && s.versions.size() == 1 && s.versions[0].clean < 2) out.push_back(first_lsn_ + (int32_t)i);
	return out;
}

int SecureReader::doubt_dead_silence() {
	// The frames as they stand now, across the sectors: a run of silence may go on over several.
	auto data_of = [&](size_t i) -> const uint8_t* {
		const Sector& n = sectors_[i];
		return !n.blend.empty() ? n.blend.data() : n.kept >= 0 ? n.versions[(size_t)n.kept].data.data() : nullptr;
	};
	auto silent = [](const uint8_t* frame) { return frame[0] == 0 && frame[1] == 0 && frame[2] == 0 && frame[3] == 0; };
	const int64_t frames = (int64_t)sectors_.size() * kCdSectorFrames;
	const int64_t origin = (int64_t)first_lsn_ * kCdSectorFrames - traits_.offset;   // the disc frame of frame 0
	// Only the stretch's own frames: the silence between two tracks ends at a track's end, and the
	// music of the next is not this stretch's.
	auto frame = [&](int64_t at) -> const uint8_t* {
		if (at < 0 || at >= frames || origin + at < from_ || origin + at >= to_) return nullptr;
		const uint8_t* d = data_of((size_t)(at / kCdSectorFrames));
		return d ? d + (size_t)(at % kCdSectorFrames) * 4 : nullptr;
	};
	int doubted = 0;
	for (int64_t f = 0; f < frames;) {
		const uint8_t* here = frame(f);
		if (!here || !silent(here)) {
			++f;
			continue;
		}
		int64_t e = f;
		for (const uint8_t* x = here; x && silent(x); x = frame(++e)) {}
		const uint8_t* before = frame(f - 1);
		const uint8_t* after = frame(e);
		if (e - f >= kDeadFrames && e - f <= kMostDeadFrames && before && after && frame_loud(before) && frame_loud(after))
			for (int64_t i = f / kCdSectorFrames; i <= (e - 1) / kCdSectorFrames; ++i) {
				Sector& s = sectors_[(size_t)i];
				if (!s.readable || !s.settled || s.proven || s.versions.size() != 1 || s.failed || s.misplaced || s.dead) continue;
				s.dead = true;
				choose(s);
				++doubted;
			}
		f = e;
	}
	return doubted;
}

bool SecureReader::settle() {
	const auto open = [&] {
		std::vector<size_t> out;
		for (size_t i = 0; i < sectors_.size(); ++i) {
			const Sector& s = sectors_[i];
			if (!s.readable || s.settled) continue;
			// What takes the drive seconds each time and never comes is given up in the end.
			if (s.vain >= kVainSector || (s.vain > 0 && traits_.vain >= kVainInAll) || (s.slow > 0 && traits_.vain >= 2 * kVainInAll)) continue;
			out.push_back(i);
		}
		return out;
	};
	std::vector<size_t> left = open();
	if (left.empty()) return true;
	if (options_.slow_kbs > 0) drive_.set_speed(options_.slow_kbs);
	settling_ = true;
	const int64_t total = (int64_t)left.size() * options_.most_rereads;
	int64_t done = 0;
	bool going = step(0, total);
	for (int round = 0; round < options_.most_rereads && !left.empty() && going; ++round) {
		std::vector<int32_t> targets;
		for (const size_t i : left) targets.push_back(first_lsn_ + (int32_t)i);
		stale_ = !forgotten(targets, (traits_.stalled && !traits_.memory_sure) || slow_place(targets.front(), targets.back() - targets.front() + 1));
		going = !stopping_;
		for (size_t k = 0; k < left.size() && going;) {
			// Neighbours that are both suspects go in one read, but one that came from another
			// place begins a read of its own: what a drive gives after a sector it cannot read is
			// what came from elsewhere, so behind such a sector it would come so every time.
			size_t m = k + 1;
			// (Nor do those that came at least once go with those that never did, which may keep them from coming.)
			while (m < left.size() && left[m] == left[m - 1] + 1 && (int)(m - k) < drive_.largest_read() &&
			       sectors_[left[m]].versions.empty() == sectors_[left[m - 1]].versions.empty() &&
			       !(sectors_[left[m]].misplaced > 0 && sectors_[left[m - 1]].misplaced == 0))
				++m;
			const size_t at = left[k], n = m - k;
			// By itself only where the drive gives single sectors rightly; else in a block, which begins with it or, every
			// other time, ends with it: what lies beside it may be worse.
			const bool alone = n == 1 && trusted(first_lsn_ + (int32_t)at, 1, traits_.c2 && traits_.way.c2, use_q_ && traits_.way.by == ReadWay::By::ReadCd);
			going = !stopping_ && read_into(first_lsn_ + (int32_t)at, (int)n, done, total, alone, round % 2 == 1);
			k = m;
		}
		left = open();
	}
	settling_ = stale_ = false;
	late_.clear();
	if (options_.slow_kbs > 0) drive_.set_speed(traits_.kbs);
	return going;
}

std::vector<uint8_t> SecureReader::audio() const {
	std::vector<uint8_t> all(sectors_.size() * kCdSectorBytes, 0);
	for (size_t i = 0; i < sectors_.size(); ++i) {
		const Sector& s = sectors_[i];
		const uint8_t* from = nullptr;
		if (!s.blend.empty()) from = s.blend.data();
		else if (s.kept >= 0) from = s.versions[(size_t)s.kept].data.data();
		if (from) std::memcpy(all.data() + i * kCdSectorBytes, from, kCdSectorBytes);
	}
	const int64_t skip = from_ + traits_.offset - (int64_t)first_lsn_ * kCdSectorFrames;
	const auto begin = all.begin() + skip * 4;
	return std::vector<uint8_t>(begin, begin + (to_ - from_) * 4);
}

std::vector<Suspect> SecureReader::suspects() const {
	std::vector<Suspect> out;
	for (size_t i = 0; i < sectors_.size(); ++i) {
		const Sector& s = sectors_[i];
		if (!s.readable || (s.settled && !s.differs && !s.flagged && !s.failed && !s.misplaced && !s.dead)) continue;
		Suspect x;
		x.lsn = first_lsn_ + (int32_t)i;
		x.reads = s.reads;
		x.agreed = s.kept >= 0 ? s.versions[(size_t)s.kept].count : 0;
		x.flagged = s.flagged;
		x.failed = s.failed;
		x.misplaced = s.misplaced;
		x.slow = s.slow;
		x.dead = s.dead;
		x.settled = s.settled;
		x.ways = (int)s.versions.size();
		for (const Version& v : s.versions) {
			x.clean = x.clean || v.clean > 0;
			if (!v.muted.empty() && std::find(v.muted.begin(), v.muted.end(), 1) != v.muted.end()) x.muted += v.count;
		}
		x.pieced = s.settled && !s.blend.empty() &&
		           (s.versions[(size_t)s.kept].count < options_.agree || std::memcmp(s.blend.data(), s.versions[(size_t)s.kept].data.data(), kCdSectorBytes) != 0);
		if (s.versions.empty()) x.unsure = kWords;
		else
			for (uint8_t u : s.unsure) x.unsure += u;
		out.push_back(x);
	}
	return out;
}

std::vector<CtdbDoubt> SecureReader::doubtful_words() const {
	std::vector<CtdbDoubt> out;
	std::vector<uint8_t> flagged((size_t)kWords), differs((size_t)kWords);
	for (size_t i = 0; i < sectors_.size(); ++i) {
		const Sector& s = sectors_[i];
		const int64_t base = (int64_t)(first_lsn_ + (int32_t)i) * kCdSectorFrames - traits_.offset;
		if (s.readable && s.settled && s.dead && s.versions.size() == 1 && !s.proven) {
			// The music broke off into silence at every read: its silence is the drive's, as little
			// to be trusted as what it never gave.
			const std::vector<uint8_t>& d = s.versions[0].data;
			for (int f = 0; f < kCdSectorFrames; ++f) {
				const int64_t frame = base + f;
				if (frame_silent(d, f) && frame >= from_ && frame < to_) {
					out.push_back({frame * 2, 0});
					out.push_back({frame * 2 + 1, 0});
				}
			}
			continue;
		}
		if (!s.readable || s.settled) continue;
		std::fill(flagged.begin(), flagged.end(), 0);
		std::fill(differs.begin(), differs.end(), 0);
		if (!s.c2_seen.empty())
			for (int b = 0; b < kCdSectorBytes; ++b)
				if (s.c2_seen[(size_t)b / 8] & (0x80 >> (b % 8))) flagged[(size_t)b / 2] = 1;
		for (size_t v = 1; v < s.versions.size(); ++v)
			for (int w = 0; w < kWords; ++w)
				if (std::memcmp(s.versions[v].data.data() + 2 * w, s.versions[0].data.data() + 2 * w, 2) != 0) differs[(size_t)w] = 1;
		for (int w = 0; w < kWords; ++w) {
			int rank;
			if (!s.versions.empty() && !s.unsure.empty() && !s.unsure[(size_t)w]) continue;
			if (s.versions.empty()) rank = 0;
			else if (differs[(size_t)w] && flagged[(size_t)w]) rank = 1;
			else if (differs[(size_t)w]) rank = 2;
			else if (flagged[(size_t)w] || !s.unsure.empty()) rank = 3;    // (or none of its readings proves anything)
			else continue;
			const int64_t frame = base + w / 2;
			if (frame >= from_ && frame < to_) out.push_back({frame * 2 + w % 2, rank});
		}
	}
	return out;
}

}  // namespace arietta
