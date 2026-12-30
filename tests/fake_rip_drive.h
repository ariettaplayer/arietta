// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A CD drive for the ripper's tests, with what real drives do wrong: a read offset, a cache that
// gives a sector again as it gave it before (errors and all), error pointers that tell of some
// errors, sectors that come wrongly now and then, always the same wrong way, or not at all, the
// sectors before the program and after it read or refused, the rest of a read after a sector that
// came wrongly given as what its memory last held there (another place's audio, unflagged, with
// that place's Q), and a clock of its own that a read from the disc moves on by a seek and the
// sectors' time, and one from the cache by next to nothing.
//
// The disc: `program` holds the samples of LSN 0 up to the lead-out; before and after it is
// silence. A fault belongs to a sector of the disc (by its own place): whatever request touches
// its samples gets them as the fault says.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <random>
#include <string>
#include <vector>

#include "engine/rip_drive.h"

namespace fake {

using Bytes = std::vector<uint8_t>;

struct RipDisc {
	arietta::CdToc toc;
	Bytes program;                         // LSN 0 to the lead-out, 2352 bytes a sector
	std::vector<int32_t> index0;           // per track: where its pause (INDEX 00) begins; its start if none
	std::vector<std::string> isrc;         // per track
	std::string mcn;
};

// A disc of noise at a level music has: `sectors` per track, `pauses` sectors of silence at
// the end of each track before the next (the next track's INDEX 00), track 1 at `first`.
inline RipDisc make_disc(const std::vector<int>& sectors, const std::vector<int>& pauses = {}, int32_t first = 0, unsigned seed = 7) {
	RipDisc d;
	std::mt19937 noise(seed);
	std::normal_distribution<double> level(0, 3000);
	int32_t at = 0;
	auto put_noise = [&](int n) {
		for (int i = 0; i < n * 588 * 2; ++i) {
			const int16_t v = (int16_t)std::clamp(level(noise), -32768.0, 32767.0);
			d.program.push_back((uint8_t)v);
			d.program.push_back((uint8_t)((uint16_t)v >> 8));
		}
	};
	if (first > 0) put_noise(first);   // music hidden before track 1 (in its pause)
	at = first;
	for (size_t t = 0; t < sectors.size(); ++t) {
		const int pause = t < pauses.size() ? pauses[t] : 0;
		d.toc.tracks.push_back({(int)t + 1, at, true, false});
		d.index0.push_back(t == 0 ? -150 : at - (t - 1 < pauses.size() ? pauses[t - 1] : 0));
		d.isrc.push_back("");
		put_noise(sectors[t] - pause);
		d.program.resize(d.program.size() + (size_t)pause * 2352, 0);
		at += sectors[t];
	}
	d.toc.leadout = at;
	return d;
}

struct Fault {
	// Alarmed: comes rightly every time, with error pointers over all of it every time.
	enum Kind { Flaky, Wrong, Unreadable, Alarmed } kind = Flaky;
	double chance = 0.5;                   // Flaky: that a read from the disc comes wrongly
	bool flagged = true;                   // the error pointers tell of it (where the drive gives them)
	double mute = 0;                       // of the reads that come wrongly, the share the drive gives as silence
	bool mute_flagged = true;              // the error pointers tell of that silence
	int only_frame = -1;                   // where not -1: only the left sample of this frame of the sector comes wrongly
	int wrong_first = 0;                   // comes wrongly at its first so many reads from the disc, then as `kind` says
};

class RipDrive final : public arietta::RipDrive {
public:
	explicit RipDrive(RipDisc disc) : disc_(std::move(disc)) {}

	// What it is like.
	int offset = 0;                        // AccurateRip's sign: disc sample N is the drive's N + offset
	bool gives_c2 = false;
	int cache = 0;                         // sectors it keeps (0: none)
	int readahead = 32;                    // read on from the disc beyond each request, into the cache
	bool reads_before_zero = false, reads_past_end = false;
	int largest = 24;
	std::map<int32_t, Fault> faults;       // by the disc's own sector
	arietta::DriveIdentity who{"TEST", "FAKE DRIVE", "1.0"};
	double q_takes = 0.003;                 // seconds a command for the sub-channel alone takes
	int q_shift = 0;                       // gives the Q of a sector this far away
	int own_control = 0;                   // a control of its own in the Q's first four bits (from own_control_from on)
	int own_control_from = 1;              // the first track it does that for
	std::map<int32_t, int32_t> alone_gives; // a sector read by itself comes as another's audio, with no Q that can be read
	std::set<int32_t> q_spoilt;            // sectors whose Q comes with its index spoilt (a scratch), another way at each read
	bool gives_q = true;                   // gives each sector's Q with its audio
	int q_audio_shift = 0;                 // that Q names a place this far from the sector it came with
	int speed_now = 0, speed_top = 0;      // what its capabilities page says of its speed (kB/s; 0: nothing)
	// After so many sectors read in a row it takes ten seconds and gives the next eight as silence
	// (sixteen where they begin a read), unflagged, saying that all went well. 0: never. `stall_keeps`:
	// asked for the same again at once it gives the same nothing, until it has read elsewhere.
	int stall_every = 0;
	bool stall_keeps = false;
	bool stall_c2 = false;                 // only where error pointers are asked for with several sectors
	std::set<int32_t> hollow_alone;        // read alone, these come as silence after 6.4 s
	int32_t asked_at = 0;                  // where the read it is asked for now begins
	bool stall_refuses = false;            // refuses the read after the stall instead of giving silence
	int64_t stalled = 0;
	// What drives do with the way they are asked (ReadWay). `minds`: the ways that give it the trouble
	// named after it; none: no trouble.
	using Minds = std::function<bool(const arietta::ReadWay& way, int count, bool c2, bool q)>;
	Minds refuses;                         // says no at once
	Minds stalls;                          // takes six seconds and says no
	Minds crawls;                          // reads at a fifth of the music's pace
	Minds drags;                           // reads at six times the music's pace, no more
	Minds flags_all;                       // its pointers flag every byte
	Minds spoils;                          // gives other audio
	bool q_in_front = false;               // gives the Q before the pointers
	bool byte_behind = false;              // the byte over the pointers of 296 behind them
	int crawls_above = 0;                  // set faster than this (kB/s) it reads at a fifth of the music's pace
	int64_t crawl_from = 0;                // `crawls` begins once so many sectors came from the disc
	int leftovers = 0;                     // after a sector read from the disc comes wrongly, so many of the
	                                       // read's next sectors are what the read before gave at their places

	// What it did.
	int64_t disc_sectors = 0;              // read from the disc (requests and reading on)
	int64_t cache_hits = 0;
	int64_t commands = 0;
	std::vector<int> speeds_set;           // what it was told to read at, in order

	arietta::DriveIdentity identity() const override { return who; }
	const arietta::CdToc& toc() const override { return disc_.toc; }
	std::string device() const override { return "fake"; }
	bool c2() override { return gives_c2; }
	bool q_with_audio(int& skew) override {
		if (!q_asked_) {
			q_asked_ = true;
			q_ = gives_q && arietta::q_skew_of(*this, q_skew_);
		}
		skew = q_skew_;
		return q_;
	}
	int largest_read() const override { return largest; }
	void set_speed(int kbs) override {
		speeds_set.push_back(kbs);
		if (speed_top > 0) speed_now = kbs > 0 ? std::min(kbs, speed_top) : speed_top;
	}
	Speeds speeds() override { return {speed_now, speed_top}; }
	double clock() override { return now_; }
	double isrc_takes = 0;                 // seconds it looks for each track's code
	std::string isrc(int track) override { now_ += isrc_takes; return track >= 1 && track <= (int)disc_.isrc.size() ? disc_.isrc[(size_t)track - 1] : ""; }
	std::string mcn() override { return disc_.mcn; }

	bool read_audio(int32_t lsn, int count, uint8_t* audio, uint8_t* c2, uint8_t* q, std::string* why) override {
		++commands;
		if (count <= 0) return true;
		asked_at = lsn;
		if (count == 1 && hollow_alone.count(lsn)) {
			now_ += 6.4;
			std::memset(audio, 0, 2352);
			if (c2) std::memset(c2, 0, 294);
			if (q) make_q(lsn, q);
			return true;
		}
		if (refuses && refuses(way_, count, c2, q)) {
			if (why) *why = "refused";
			now_ += 0.002;
			return false;
		}
		if (stalls && stalls(way_, count, c2, q)) {
			now_ += 6.4;
			return false;
		}
		if ((crawls && disc_sectors >= crawl_from && crawls(way_, count, c2, q)) || (crawls_above > 0 && speed_now > crawls_above)) now_ += count / 75.0 * 5;
		if (drags && drags(way_, count, c2, q)) now_ += count / 75.0 / 6;
		if (count > largest || (c2 && !gives_c2) || (q && !gives_q) || !reachable(lsn, count)) {
			if (why) *why = "refused";
			now_ += 0.002;
			return false;
		}
		for (int i = 0; i < count; ++i)
			if (touches_unreadable(lsn + i)) {
				if (why) *why = "unreadable";
				now_ += 0.5;
				head_ = -100000;
				return false;
			}
		bool all_cached = cache > 0;
		for (int i = 0; i < count && all_cached; ++i) all_cached = cached_.count(lsn + i) > 0;
		if (all_cached) {
			++cache_hits;
			now_ += 0.00005;
		} else {
			from_disc(lsn, count);
			// Reading on, into the cache only.
			const int32_t end = disc_.toc.leadout + (reads_past_end ? 100 : 0);
			const int on = cache > 0 ? std::min<int32_t>(readahead, std::max<int32_t>(0, end - (lsn + count))) : 0;
			if (on > 0) store_from_disc(lsn + count, on);
		}
		std::vector<Sector> gave;
		int left = 0;
		for (int i = 0; i < count; ++i) {
			Sector s = cached_or_last(lsn + i);
			if (left > 0 && i < (int)memory_.size()) {
				s = memory_[(size_t)i];
				--left;
			} else if (s.wrong && !all_cached)
				left = leftovers;
			const auto alone = count == 1 ? alone_gives.find(lsn) : alone_gives.end();
			if (alone != alone_gives.end()) s = read_one(alone->second);
			std::memcpy(audio + (size_t)i * 2352, s.audio.data(), 2352);
			if (c2) std::memcpy(c2 + (size_t)i * 294, s.c2.data(), 294);
			if (q && (alone != alone_gives.end() || !make_q(s.at + q_audio_shift, q + (size_t)i * 12))) std::memset(q + (size_t)i * 12, 0, 12);
			gave.push_back(std::move(s));
		}
		memory_ = std::move(gave);
		if (c2 && flags_all && flags_all(way_, count, c2, q)) std::memset(c2, 0xff, (size_t)count * 294);
		if (spoils && spoils(way_, count, c2, q)) audio[100] ^= 0x55;
		if (c2 && (way_.c2 == 296 || (q && q_in_front != way_.q_first))) {
			// The answer as this drive lays it out, taken apart as the ripper believes it to be.
			const int each = arietta::answer_bytes(way_, true, q != nullptr);
			Bytes raw((size_t)count * each, 0);
			for (int i = 0; i < count; ++i) {
				uint8_t* at = raw.data() + (size_t)i * each;
				std::memcpy(at, audio + (size_t)i * 2352, 2352);
				at += 2352;
				if (q && q_in_front) {
					std::memcpy(at, q + (size_t)i * 12, 12);
					at += 16;
				}
				const uint8_t* bits = c2 + (size_t)i * 294;
				if (way_.c2 == 296) {
					uint8_t any = 0;
					for (int b = 0; b < 294; ++b) any |= bits[b];
					at[byte_behind ? 294 : 0] = any;
					std::memcpy(at + (byte_behind ? 0 : 2), bits, 294);
				} else std::memcpy(at, bits, 294);
				if (q && !q_in_front) std::memcpy(at + way_.c2, q + (size_t)i * 12, 12);
			}
			arietta::take_apart(raw.data(), count, way_, audio, c2, q);
		}
		if (stall_every > 0 && (!stall_c2 || (c2 && count > 1))) {
			if (stall_keeps && lsn == hollow_at_ && count == hollow_count_) {
				std::memset(audio + (size_t)hollow_from_ * 2352, 0, (size_t)hollow_n_ * 2352);
				return true;
			}
			if (lsn != in_a_row_at_) in_a_row_ = 0;
			hollow_at_ = INT32_MIN;
			if (in_a_row_ + count > stall_every && count >= 8) {
				hollow_from_ = std::min(count - 8, std::max(0, stall_every - in_a_row_));
				hollow_n_ = std::min(count - hollow_from_, hollow_from_ == 0 ? 16 : 8);
				std::memset(audio + (size_t)hollow_from_ * 2352, 0, (size_t)hollow_n_ * 2352);
				if (c2) std::memset(c2 + (size_t)hollow_from_ * 294, 0, (size_t)hollow_n_ * 294);
				hollow_at_ = lsn;
				hollow_count_ = count;
				now_ += 10;
				++stalled;
				if (stall_refuses) {
					in_a_row_ = 0;
					return false;
				}
				in_a_row_ = count - hollow_from_ - hollow_n_;
			} else in_a_row_ += count;
			in_a_row_at_ = lsn + count;
		}
		return true;
	}

	bool read_q(int32_t lsn, uint8_t q[12]) override {
		++commands;
		now_ += q_takes;
		return make_q(lsn + q_shift, q);
	}

	// The Q of the disc's sector `at`, as the disc carries it.
	bool make_q(int32_t at, uint8_t q[12]) const {
		int track = 0, index = 1;
		int32_t rel = 0;
		if (at >= disc_.toc.leadout) {
			track = 0xaa;
			rel = at - disc_.toc.leadout;
		} else {
			for (size_t t = 0; t < disc_.toc.tracks.size(); ++t)
				if (at >= disc_.index0[t]) track = (int)t + 1;
			if (track == 0) return false;
			const int32_t start = disc_.toc.tracks[(size_t)track - 1].start;
			index = at < start ? 0 : 1;
			rel = at < start ? start - at : at - start;
		}
		auto bcd = [](int v) { return (uint8_t)((v / 10) << 4 | v % 10); };
		const int32_t abs = at + 150;
		q[0] = 0x01;
		q[1] = track == 0xaa ? 0xaa : bcd(track);
		q[2] = bcd(index);
		q[3] = bcd(rel / 75 / 60);
		q[4] = bcd(rel / 75 % 60);
		q[5] = bcd(rel % 75);
		q[6] = 0;
		q[7] = bcd(abs / 75 / 60);
		q[8] = bcd(abs / 75 % 60);
		q[9] = bcd(abs % 75);
		uint16_t crc = 0;
		for (int i = 0; i < 10; ++i) {
			crc ^= (uint16_t)(q[i] << 8);
			for (int b = 0; b < 8; ++b) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
		}
		crc = (uint16_t)~crc;
		q[10] = (uint8_t)(crc >> 8);
		q[11] = (uint8_t)crc;
		if (own_control && track != 0xaa && track >= own_control_from) q[0] = (uint8_t)(own_control << 4 | 1);
		if (q_spoilt.count(at)) q[2] ^= (uint8_t)(1 + commands % 199);
		return true;
	}

	// The disc's own samples of frames [from, to) (from LSN 0), as a good drive gives them.
	Bytes truth(int64_t from, int64_t to) const {
		Bytes out((size_t)(to - from) * 4, 0);
		for (int64_t f = from; f < to; ++f) {
			if (f < 0 || f >= (int64_t)disc_.program.size() / 4) continue;
			std::memcpy(out.data() + (size_t)(f - from) * 4, disc_.program.data() + (size_t)f * 4, 4);
		}
		return out;
	}
	const RipDisc& disc() const { return disc_; }

	// Other luck than the usual.
	void seed(unsigned with) { chance_.seed(with); }

private:
	int in_a_row_ = 0, hollow_from_ = 0, hollow_n_ = 0, hollow_count_ = 0;
	int32_t in_a_row_at_ = INT32_MIN, hollow_at_ = INT32_MIN;
	struct Sector {
		Bytes audio, c2;
		int32_t at = 0;                    // the drive's sector it was read as
		bool wrong = false;                // came otherwise than the disc has it
	};

	bool reachable(int32_t lsn, int count) const {
		const int32_t low = reads_before_zero ? -150 : 0;
		const int32_t high = disc_.toc.leadout + (reads_past_end ? 100 : 0);
		return lsn >= low && lsn + count <= high;
	}

	// The disc's sectors whose samples a request for the drive's sector `lsn` gets.
	std::pair<int32_t, int32_t> disc_sectors_of(int32_t lsn) const {
		const int64_t first = (int64_t)lsn * 588 - offset;
		const int64_t a = first >= 0 ? first / 588 : -((-first + 587) / 588);
		const int64_t b = (first + 587) >= 0 ? (first + 587) / 588 : -((-(first + 587) + 587) / 588);
		return {(int32_t)a, (int32_t)b};
	}

	bool touches_unreadable(int32_t lsn) const {
		const auto [a, b] = disc_sectors_of(lsn);
		for (int32_t p = a; p <= b; ++p) {
			auto f = faults.find(p);
			if (f != faults.end() && f->second.kind == Fault::Unreadable) return true;
		}
		return false;
	}

	// One read of the drive's sector from the disc, faults and all.
	Sector read_one(int32_t lsn) {
		Sector s;
		s.audio.assign(2352, 0);
		s.c2.assign(294, 0);
		const int64_t first = (int64_t)lsn * 588 - offset;
		const Bytes good = truth(first, first + 588);
		s.audio = good;
		s.at = lsn;
		// Each disc sector touched decides once per read whether it comes wrongly.
		const auto [a, b] = disc_sectors_of(lsn);
		for (int32_t p = a; p <= b; ++p) {
			auto f = faults.find(p);
			if (f == faults.end()) continue;
			if (f->second.kind == Fault::Alarmed) {
				for (int64_t frame = (int64_t)p * 588; frame < (int64_t)p * 588 + 588; ++frame) {
					const int64_t i = frame - first;
					if (i >= 0 && i < 588 && gives_c2) s.c2[(size_t)i / 2] = 0xff;
				}
				continue;
			}
			bool wrong = false;
			unsigned seed = (unsigned)p * 2654435761u;
			if (reads_of_[p]++ < f->second.wrong_first) wrong = true;
			else if (f->second.kind == Fault::Wrong) wrong = true;
			else if (f->second.kind == Fault::Flaky) {
				std::uniform_real_distribution<double> u(0, 1);
				wrong = u(chance_) < f->second.chance;
				seed ^= (unsigned)chance_();
			}
			if (!wrong) continue;
			s.wrong = true;
			if (f->second.mute > 0 && std::uniform_real_distribution<double>(0, 1)(chance_) < f->second.mute) {
				// The drive's own concealment: the disc sector's samples as silence, the same every time.
				for (int64_t frame = (int64_t)p * 588; frame < (int64_t)p * 588 + 588; ++frame) {
					const int64_t i = frame - first;
					if (i < 0 || i >= 588) continue;
					std::memset(s.audio.data() + i * 4, 0, 4);
					if (f->second.mute_flagged && gives_c2)
						for (int b = 0; b < 4; ++b) s.c2[(size_t)(i * 4 + b) / 8] |= (uint8_t)(0x80 >> ((i * 4 + b) % 8));
				}
				continue;
			}
			if (f->second.only_frame >= 0) {
				const int64_t i = (int64_t)p * 588 + f->second.only_frame - first;
				if (i < 0 || i >= 588) continue;
				s.audio[(size_t)i * 4] ^= (uint8_t)(1 + p % 251);
				if (f->second.flagged && gives_c2) s.c2[(size_t)i * 4 / 8] |= (uint8_t)(0x80 >> (i * 4 % 8));
				continue;
			}
			// Ten samples of that disc sector, changed.
			std::mt19937 spoil(seed);
			for (int k = 0; k < 10; ++k) {
				const int64_t frame = (int64_t)p * 588 + (int64_t)(spoil() % 588);
				const int64_t i = frame - first;
				if (i < 0 || i >= 588) continue;
				const size_t byte = (size_t)i * 4 + (spoil() % 4);
				s.audio[byte] ^= (uint8_t)(1 + spoil() % 255);
				if (f->second.flagged && gives_c2) s.c2[byte / 8] |= (uint8_t)(0x80 >> (byte % 8));
			}
		}
		return s;
	}

	void move_head(int32_t lsn, int count) {
		if (lsn != head_) now_ += 0.005 + std::min(0.12, std::abs((double)lsn - head_) * 0.00001);
		now_ += count * 0.0002;
		head_ = lsn + count;
	}

	void from_disc(int32_t lsn, int count) {
		move_head(lsn, count);
		for (int i = 0; i < count; ++i) {
			last_[lsn + i] = read_one(lsn + i);
			if (cache > 0) remember(lsn + i, last_[lsn + i]);
		}
		disc_sectors += count;
	}

	void store_from_disc(int32_t lsn, int count) {
		move_head(lsn, count);
		for (int i = 0; i < count; ++i) remember(lsn + i, read_one(lsn + i));
		disc_sectors += count;
	}

	void remember(int32_t lsn, const Sector& s) {
		if (!cached_.count(lsn)) order_.push_back(lsn);
		cached_[lsn] = s;
		while ((int)order_.size() > cache) {
			cached_.erase(order_.front());
			order_.pop_front();
		}
	}

	const Sector& cached_or_last(int32_t lsn) {
		auto c = cached_.find(lsn);
		if (c != cached_.end()) return c->second;
		return last_[lsn];
	}

	RipDisc disc_;
	double now_ = 0;
	int32_t head_ = -100000;
	std::map<int32_t, Sector> cached_, last_;
	std::deque<int32_t> order_;
	std::vector<Sector> memory_;           // what the last read gave, by its place in that read
	bool q_asked_ = false, q_ = false;
	int q_skew_ = 0;
	std::mt19937 chance_{12345};
	std::map<int32_t, int> reads_of_;      // how often each disc sector with a fault was read from the disc
};

}  // namespace fake
