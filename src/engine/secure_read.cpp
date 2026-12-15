// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/secure_read.h"

#include <algorithm>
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

bool flagged_sector(const uint8_t* c2) {
	for (int i = 0; i < kCdC2Bytes; ++i)
		if (c2[i]) return true;
	return false;
}

double timed_read(RipDrive& drive, int32_t lsn, int count, std::vector<uint8_t>& buffer) {
	buffer.resize((size_t)count * kCdSectorBytes);
	const double began = drive.clock();
	drive.read_audio(lsn, count, buffer.data(), nullptr, nullptr, nullptr);
	return drive.clock() - began;
}

}  // namespace

bool measure_cache(RipDrive& drive, bool& caches, int& sectors) {
	const int32_t end = program_end(drive.toc());
	const int most = 16384;
	if (end < 2000) return false;
	// A place with room after it for the longest test, or as much as the disc has.
	const int32_t x = std::max<int32_t>(0, std::min<int32_t>(end / 3, end - most - 64));
	const int room = std::min<int>(most, end - x - 64);
	std::vector<uint8_t> buffer;
	timed_read(drive, x, 1, buffer);
	const double again = std::min(timed_read(drive, x, 1, buffer), timed_read(drive, x, 1, buffer));
	const double next = timed_read(drive, x + 1, 1, buffer);
	// A drive without a cache reads the sector again from the disc: a turn of it (several
	// milliseconds), while the next sector comes as it passes the head.
	if (again > 3 * next && again > 0.003) {
		caches = false;
		sectors = 0;
		return true;
	}
	// How far one can read on before the first sector is gone from its memory.
	const int block = std::max(1, std::min(drive.largest_read(), 26));
	for (int n = 32; n <= room; n *= 2) {
		timed_read(drive, x, 1, buffer);
		for (int at = 1; at <= n; at += block) timed_read(drive, x + at, std::min(block, n - at + 1), buffer);
		const double back = timed_read(drive, x, 1, buffer);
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

void examine_drive(RipDrive& drive, DriveTraits& traits) {
	traits.c2 = drive.c2();
	std::vector<uint8_t> buffer(5 * kCdSectorBytes);
	traits.before_zero = drive.read_audio(-5, 5, buffer.data(), nullptr, nullptr, nullptr);
	traits.past_end = drive.read_audio(program_end(drive.toc()), 5, buffer.data(), nullptr, nullptr, nullptr);
	bool caches = true;
	int sectors = 0;
	if (measure_cache(drive, caches, sectors)) {
		traits.caches = caches;
		traits.cache_sectors = sectors;
	}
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
			out.push_back(t.start > 0 ? 0 : -150);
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
	use_q_ = drive_.q_with_audio(q_skew_);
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
	return !options_.progress || options_.progress(done, total);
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

void SecureReader::add(Sector& s, const uint8_t* data, const uint8_t* c2, bool sure) {
	++s.reads;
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
			if (!flagged && sure) ++v.clean;
			note_flags(v);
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
		if (v.clean >= 1 || v.flagged.empty()) {
			s.settled = v.clean >= 1;
			if (!s.settled) s.unsure.assign(kWords, 1);
			return;
		}
		bool all = true;
		for (int w = 0; w < kWords; ++w)
			if (v.flagged[(size_t)w] >= v.count) {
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

bool SecureReader::read_into(int32_t first, int count, bool fresh_pass, int64_t& done, int64_t total) {
	(void)fresh_pass;
	const int block = std::max(1, drive_.largest_read());
	std::vector<uint8_t> audio((size_t)block * kCdSectorBytes), c2((size_t)block * kCdC2Bytes), q((size_t)block * 12);
	uint8_t* pointers = traits_.c2 ? c2.data() : nullptr;
	uint8_t* places = use_q_ ? q.data() : nullptr;
	// What a read gave, sector by sector: counted where it is the sector asked for.
	auto take = [&](int32_t lsn, int n) {
		const std::vector<int> right = places ? placed(places, n, lsn, q_skew_) : std::vector<int>((size_t)n, 1);
		for (int i = 0; i < n; ++i) {
			Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
			if (right[(size_t)i] >= 0) add(s, audio.data() + (size_t)i * kCdSectorBytes, pointers ? pointers + (size_t)i * kCdC2Bytes : nullptr, right[(size_t)i] > 0);
			else {
				++s.reads;
				++s.misplaced;
				choose(s);
			}
		}
	};
	for (int at = 0; at < count;) {
		const int n = std::min(block, count - at);
		const int32_t lsn = first + at;
		if (drive_.read_audio(lsn, n, audio.data(), pointers, places, nullptr)) {
			++reads_;
			take(lsn, n);
		} else {
			// One by one, each three times at most: the block failed for one sector of it, or for all.
			for (int i = 0; i < n; ++i) {
				Sector& s = sectors_[(size_t)(lsn + i - first_lsn_)];
				bool got = false;
				for (int attempt = 0; attempt < 3 && !got; ++attempt) {
					got = drive_.read_audio(lsn + i, 1, audio.data(), pointers, places, nullptr);
					++reads_;
				}
				if (got) take(lsn + i, 1);
				else {
					s.failed = true;
					++s.reads;
					choose(s);
				}
			}
		}
		at += n;
		done += n;
		if (!step(done, total)) return false;
	}
	return true;
}

void SecureReader::flush(int32_t near) {
	if (!traits_.caches) return;
	const int32_t end = program_end(drive_.toc());
	const int n = traits_.cache_sectors > 0 ? traits_.cache_sectors * 2 + 27 : kDefaultFlush;
	// As far from where the next reads go as the disc allows.
	int32_t at = near < end / 2 ? std::max<int32_t>(0, end - n) : 0;
	const int32_t stop = std::min<int32_t>(end, at + n);
	const int block = std::max(1, drive_.largest_read());
	std::vector<uint8_t> buffer((size_t)block * kCdSectorBytes);
	for (; at < stop; at += block) {
		const int count = std::min<int32_t>(block, stop - at);
		drive_.read_audio(at, count, buffer.data(), nullptr, nullptr, nullptr);
	}
}

bool SecureReader::copy() {
	int64_t total = 0, done = 0;
	for (const Sector& s : sectors_) total += s.readable;
	for (size_t i = 0; i < sectors_.size();) {
		if (!sectors_[i].readable) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < sectors_.size() && sectors_[j].readable) ++j;
		if (!read_into(first_lsn_ + (int32_t)i, (int)(j - i), true, done, total)) return false;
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
		wanted[i] = !proven;
		total += wanted[i];
		// What another proved is right as it came, whatever the drive's pointers said of it.
		sectors_[i].proven = proven;
		if (proven && !sectors_[i].versions.empty()) sectors_[i].settled = true;
	}
	tested_ = true;
	tested_sectors_ += total;
	if (total == 0) return true;
	size_t first = 0;
	while (!wanted[first]) ++first;
	flush(first_lsn_ + (int32_t)first);
	for (size_t i = first; i < sectors_.size();) {
		if (!wanted[i]) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < sectors_.size() && wanted[j]) ++j;
		if (!read_into(first_lsn_ + (int32_t)i, (int)(j - i), true, done, total)) return false;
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
	auto open = [&] {
		std::vector<size_t> out;
		for (size_t i = 0; i < sectors_.size(); ++i)
			if (sectors_[i].readable && !sectors_[i].settled) out.push_back(i);
		return out;
	};
	std::vector<size_t> left = open();
	if (left.empty()) return true;
	if (options_.slow_kbs > 0) drive_.set_speed(options_.slow_kbs);
	const int64_t total = (int64_t)left.size() * options_.most_rereads;
	int64_t done = 0;
	bool going = true;
	for (int round = 0; round < options_.most_rereads && !left.empty() && going; ++round) {
		flush(first_lsn_ + (int32_t)left.front());
		for (size_t k = 0; k < left.size() && going;) {
			// Neighbours that are both suspects go in one read, but one that came from another
			// place begins a read of its own: what a drive gives after a sector it cannot read is
			// what came from elsewhere, so behind such a sector it would come so every time.
			size_t m = k + 1;
			while (m < left.size() && left[m] == left[m - 1] + 1 && (int)(m - k) < drive_.largest_read() &&
			       !(sectors_[left[m]].misplaced > 0 && sectors_[left[m - 1]].misplaced == 0))
				++m;
			going = read_into(first_lsn_ + (int32_t)left[k], (int)(m - k), true, done, total);
			k = m;
		}
		left = open();
	}
	if (options_.slow_kbs > 0) drive_.set_speed(0);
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
		if (!s.readable || (!s.differs && !s.flagged && !s.failed && !s.misplaced && !s.dead)) continue;
		Suspect x;
		x.lsn = first_lsn_ + (int32_t)i;
		x.reads = s.reads;
		x.agreed = s.kept >= 0 ? s.versions[(size_t)s.kept].count : 0;
		x.flagged = s.flagged;
		x.failed = s.failed;
		x.misplaced = s.misplaced;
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
			else if (flagged[(size_t)w]) rank = 3;
			else continue;
			const int64_t frame = base + w / 2;
			if (frame >= from_ && frame < to_) out.push_back({frame * 2 + w % 2, rank});
		}
	}
	return out;
}

}  // namespace arietta
