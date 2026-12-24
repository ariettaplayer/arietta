// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/secure_read.h"
#include "engine/drive_audition.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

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

// Negative where it did not come, or came after seconds: that says nothing of the drive's memory.
double timed_read(RipDrive& drive, int32_t lsn, int count, std::vector<uint8_t>& buffer) {
	buffer.resize((size_t)count * kCdSectorBytes);
	const double began = drive.clock();
	const bool came = drive.read_audio(lsn, count, buffer.data(), nullptr, nullptr, nullptr);
	const double took = drive.clock() - began;
	return came && took < kReadStalls ? took : -1;
}

}  // namespace

bool measure_cache(RipDrive& drive, bool& caches, int& sectors, const std::function<bool()>& stop) {
	const int32_t begin = program_begin(drive.toc()), end = program_end(drive.toc());
	const int most = 16384;
	if (end - begin < 2000) return false;
	// A place with room after it for the longest test, or as much as the disc has; others where the drive has trouble there,
	// and a second before it is said to keep nothing, since then its memory is not emptied for second readings.
	const int32_t wide = std::max<int32_t>(begin, std::min<int32_t>(begin + (end - begin) / 3, end - most - 64));
	std::vector<uint8_t> buffer;
	int32_t x = -1;
	double again = 0;
	int none = 0;
	for (const int32_t at : {wide, wide + 100, wide + 700, wide + 1100}) {
		if (at + 200 > end || x >= 0 || none >= 2) break;
		if (stop && stop()) return false;
		double took[4];
		for (int i = 0; i < 4; ++i) {
			if (stop && stop()) return false;
			took[i] = timed_read(drive, i == 3 ? at + 1 : at, 1, buffer);
		}
		const auto [first, second, third, next] = took;
		if (first < 0 || second < 0 || third < 0 || next < 0) continue;
		again = std::min(second, third);
		// A drive without a cache reads the sector again from the disc: a turn of it (several
		// milliseconds), while the next sector comes as it passes the head.
		if (again > 3 * next && again > 0.003) ++none;
		else x = at;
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
		if (stop && stop()) return false;
		timed_read(drive, x, 1, buffer);
		for (int at = 1; at <= n; at += block) {
			if (stop && stop()) return false;
			timed_read(drive, x + at, std::min(block, n - at + 1), buffer);
		}
		if (stop && stop()) return false;
		const double back = timed_read(drive, x, 1, buffer);
		if (back < 0) return false;
		if (back > 0.003 && back > 4 * std::max(again, 0.0002)) {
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
		reads = drive.read_audio(at, 5, buffer.data(), nullptr, nullptr, nullptr);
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
	if (measure_cache(drive, caches, sectors, stop)) {
		traits.caches = caches;
		traits.cache_sectors = sectors;
	}
	traits.examined = !stopped();
}

namespace {

// The Q of the sector at `target`. Some drives give the Q of a sector a few places away; the Q says
// its own place, so the request is moved by what it was off (and that is remembered for the next).
bool q_at(RipDrive& drive, int32_t target, int32_t& moved, SubQ& out) {
	for (int attempt = 0; attempt < 6; ++attempt) {
		uint8_t q[12];
		if (!drive.read_q(target + moved, q)) return false;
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

std::vector<int32_t> find_pauses(RipDrive& drive, bool* found, std::vector<int>* unknown) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	std::vector<int32_t> out;
	bool any = false, none = false;
	int32_t moved = 0;
	// The Q of a sector, or of one of the next few where a scratch has spoilt its own (each
	// says its own place, so nothing is assumed of where it lies).
	auto q_near = [&](int32_t at, int32_t low, int32_t high, SubQ& q) {
		for (int32_t x = at, tries = 0; x >= low && x <= high && tries < 4; ++tries, x = at + (tries % 2 ? (tries + 1) / 2 : -(tries / 2)))
			if (q_at(drive, x, moved, q)) return true;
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
		if (high < low || none) continue;
		SubQ q;
		// The sector before the track: in its pause, or in the track before (no pause). Where
		// its Q cannot be read, one of the three before it tells (a pause shorter than that is
		// not met on discs).
		bool read = false;
		for (int32_t x = high; x >= std::max(low, high - 3) && !read; --x) read = q_at(drive, x, moved, q);
		if (!read) {
			// A drive that gives no sub-channel at all is told by the first track; a damaged
			// place costs this track's pause only.
			uint8_t raw[12];
			if (!any && !drive.read_q(high, raw) && !drive.read_q(low + (high - low) / 2, raw)) none = true;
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
constexpr double kSoonest = 0.002;           // seconds: no head gets to another place and reads there sooner
constexpr int kAhead = 300;                  // sectors a drive may have read on by itself
constexpr double kNoDisc = 1 / (75 * 200.0);  // seconds a sector: no disc turns so fast
constexpr double kSlowest = 6.0;             // seconds: longer over a read is a stall however slowly the drive reads
constexpr double kMostFlush = 20;            // seconds spent on emptying the drive's memory once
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
	if ((side < 0 && index == 0) || (side > 0 && index + 1 >= sectors_.size())) return nullptr;
	const Sector& n = sectors_[index + (size_t)side];
	const uint8_t* data = !n.blend.empty() ? n.blend.data() : n.kept >= 0 ? n.versions[(size_t)n.kept].data.data() : nullptr;
	if (!data) return nullptr;
	return side < 0 ? data + kCdSectorBytes - 4 : data;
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
		const int needed = s.again && !s.proven ? 2 : 1;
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
	const double began = drive_.clock();
	const bool came = drive_.read_audio(lsn, n, audio, c2, q, nullptr);
	const double seconds = drive_.clock() - began;
	if (took) *took = seconds;
	if (!read_since_.empty() && read_since_.back().second == lsn) read_since_.back().second = lsn + n;
	else read_since_.emplace_back(lsn, lsn + n);
	for (int i = 0; came && seconds >= kStall && i < n; ++i) traits_.slow_gave[lsn + i] |= !silent_sector(audio + (size_t)i * kCdSectorBytes);
	return came;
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
			if (!came || !flush(from, true) || !read(m, from, n, again, nullptr, nullptr)) continue;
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
		const double again = pace_at(now, at + kTrial, q_now);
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
				add(s, data, pointers ? pointers + (size_t)i * kCdC2Bytes : nullptr, right[(size_t)i] > 0 && believed && !slow_ && !stale_ && !given_again(lsn + i, data), stale_);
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
		const bool due = due_;
		// What was read since the memory was emptied, or lies just ahead of it, may well come at once: the blocks round the
		// places of a scratch lie over one another. It may as well come from before that.
		const bool beside = std::any_of(read_since_.begin(), read_since_.end(), [&](const auto& r) { return lsn < r.second + kAhead && lsn + n > r.first; });
		due_ = false;
		double asked = drive_.clock();
		bool came = read_checked(lsn, n, audio.data(), pointers, places, empty);
		// The head was elsewhere, so what comes sooner than it can get here comes from the drive's memory: that holds more
		// than was found out, and more is read to empty it. Where that changes nothing the drive is as quick as that, and
		// its clock says nothing here. (So with a disc image, too.)
		const auto too_soon = [&] { return came && !stopping_ && drive_.clock() - asked < kSoonest && usual_ > kNoDisc; };
		bool larger = due && !traits_.untimed && !(beside && traits_.memory_sure) && too_soon();
		if (larger && beside) {
			// Which of the two is found out once: emptied, it is asked for the same with nothing read beside it. Twice, since
			// what lay in its memory for long may go sooner than what has just come from the disc.
			larger = false;
			for (int i = 0; i < 2 && !larger; ++i) {
				if (!flush(lsn)) {
					stale_ = true;
					break;
				}
				asked = drive_.clock();
				came = read_checked(lsn, n, audio.data(), pointers, places, empty);
				if (!came) break;
				larger = too_soon();
				traits_.memory_sure = i == 1 && !larger;
			}
		}
		if (larger) {
			const bool caches = traits_.caches;
			const int sectors = traits_.cache_sectors;
			for (const int keeps : {kDefaultFlush / 2, kDefaultFlush * 2}) {
				if (caches && keeps <= sectors) continue;
				traits_.caches = true;
				traits_.cache_sectors = keeps;
				traits_.memory_sure = false;
				if (!flush(lsn, true)) {
					stale_ = true;
					break;
				}
				asked = drive_.clock();
				came = read_checked(lsn, n, audio.data(), pointers, places, empty);
				if (!too_soon()) break;
			}
			if (!stale_ && too_soon()) {
				traits_.untimed = true;
				traits_.caches = caches;
				traits_.cache_sectors = sectors;
			}
		}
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

bool SecureReader::flush(int32_t near, bool thorough) {
	if (!traits_.caches && !thorough) {
		read_since_.clear();
		return true;
	}
	const int32_t begin = program_begin(drive_.toc()), end = program_end(drive_.toc());
	const int keeps = traits_.cache_sectors > 0 ? traits_.cache_sectors * 2 + 27 : traits_.caches ? kDefaultFlush : 0;
	const int n = thorough ? std::max(keeps, kDefaultFlush) : keeps;
	int block = traits_.way.c2 ? std::max(1, drive_.largest_read()) : std::clamp(traits_.way.sectors, 1, std::max(1, drive_.largest_read()));
	std::vector<uint8_t> buffer((size_t)block * kCdSectorBytes);
	// (What it gives after seconds here is noted anew.)
	std::map<int32_t, bool> before;
	before.swap(traits_.slow_gave);
	const auto forget_nothing = [&] {
		for (const auto& [lsn, gave] : before) traits_.slow_gave[lsn] |= gave;
	};
	// As far from where the next reads go as the disc allows, round the places in which the drive had trouble.
	std::vector<int32_t> places{std::max<int32_t>(begin, end - n), begin};
	if (std::abs(places[1] + n / 2 - near) > std::abs(places[0] + n / 2 - near)) std::swap(places[0], places[1]);
	if (places[0] == places[1]) places.pop_back();
	int got = 0;
	const double began = drive_.clock();
	// What came after seconds on the way is itself pushed out by as much as the drive keeps read behind it.
	std::vector<std::pair<int32_t, int>> on_the_way;       // the first sector, and how much had come by then
	const auto pushed_out = [&] {
		read_since_.clear();
		for (const auto& [lsn, by_then] : on_the_way)
			if (got - by_then >= std::max(keeps, kDefaultFlush)) traits_.slow_gave.erase(traits_.slow_gave.lower_bound(lsn), traits_.slow_gave.lower_bound(lsn + block));
		return true;
	};
	for (const int32_t from : places) {
		int here = 0;
		const double since = drive_.clock();
		const int32_t to = std::min<int32_t>(end, from + n);
		for (int32_t at = from; at < to && drive_.clock() - began < kMostFlush;) {
			if (!go_on()) {
				forget_nothing();
				return false;
			}
			const int32_t stretch = at / kShunned, next = (stretch + 1) * kShunned;
			if (traits_.shunned.count(stretch)) {
				at = next;
				continue;
			}
			const int count = std::min<int32_t>(block, to - at);
			double took = 0;
			if (ask(at, count, buffer.data(), nullptr, nullptr, &took) && took < kStall) {
				here += count;
				got += count;
				at += count;
			} else if (count > 1 && traits_.way.sectors == 1 && got == 0 && took < kStall) {
				block = 1;                             // (a drive that takes one sector a command)
			} else {
				on_the_way.emplace_back(at, got);
				traits_.shunned.insert(stretch);
				at = next;
			}
		}
		// (What comes faster than any disc turns came from its memory, and pushed nothing out of it.)
		if (here > 0 && usual_ > kNoDisc && drive_.clock() - since < here * kNoDisc) {
			got -= here;
			continue;
		}
		// (Of all that was to be read: a short disc may lie in its memory whole, and then nothing empties it.)
		if (here * 4 >= n * 3) return pushed_out();
	}
	// A drive that has trouble all over: what came counts where it is as much as the drive keeps.
	if (got >= std::max(keeps, kLeastFlush)) return pushed_out();
	forget_nothing();
	return false;
}

bool SecureReader::copy() {
	int64_t total = 0, done = 0;
	for (const Sector& s : sectors_) total += s.readable;
	if (!step(0, total)) return false;
	// What was read before the rip (the drive's trial, a disc played) is none of its readings.
	if (!traits_.emptied) {
		stale_ = !flush(first_lsn_, true) && traits_.caches;
		traits_.emptied = !stale_;
		due_ = true;
	}
	if (stopping_) return false;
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
	// (A drive that took seconds over some of them is not believed about how much it keeps.)
	stale_ = !flush(first_lsn_ + (int32_t)first, (traits_.stalled && !traits_.memory_sure) || slow_place(first_lsn_, (int)sectors_.size()));
	for (size_t i = first; i < sectors_.size();) {
		if (!wanted[i]) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < sectors_.size() && wanted[j]) ++j;
		due_ = true;
		if (!read_into(first_lsn_ + (int32_t)i, (int)(j - i), done, total)) return false;
		i = j;
	}
	return true;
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
		stale_ = !flush(first_lsn_ + (int32_t)left.front(), (traits_.stalled && !traits_.memory_sure) || slow_place(first_lsn_ + (int32_t)left.front(), (int)(left.back() - left.front()) + 1));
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
			due_ = true;
			going = !stopping_ && read_into(first_lsn_ + (int32_t)at, (int)n, done, total, alone, round % 2 == 1);
			k = m;
		}
		left = open();
	}
	settling_ = stale_ = false;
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
