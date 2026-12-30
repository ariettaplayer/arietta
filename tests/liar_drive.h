// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A CD drive that lies as it is told to by rules made up at random, for the test that rips discs
// through hundreds of such drives and compares every file with the disc (RipTorture in
// test_rip.cpp). fake_rip_drive.h has the faults of drives that were met, one at a time; here any of
// them come together, at places and times nobody thought of.
//
// What it does wrong always leaves something a careful reader can go by: the read took seconds, or
// the error pointers tell of it, or the Q names another place, or it comes otherwise when read again
// from the disc, or the way of asking gives other audio everywhere. A lie without any of these (the
// same wrong audio, at once, unflagged, every time) nothing can tell, so it is never told.
//
// What it gave it may give again from its memory, lies and all, at once.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "fake_rip_drive.h"

namespace fake {

struct Lie {
	enum What {
		Refuse,                 // says no at once
		StallRefuse,            // says no after seconds
		StallSilence,           // gives silence after seconds
		StallHalf,              // gives half of the sector as silence after seconds
		StallNoise,             // gives the same wrong samples after seconds
		StallRight,             // gives the disc's own after seconds
		FlaggedSilence,         // silence, its pointers telling of it
		FlaggedNoise,           // some samples wrong, its pointers telling which
		Noise,                  // some samples wrong, others at each read
		Elsewhere,              // another place's audio, with that place's Q
		Crawl,                  // the disc's own, at a fifth of the music's pace
		Spoil                   // a byte of each read's first sector wrong, the same way always
	} what = Refuse;
	enum Form { Any, Pointers, In294, In296, WithQ, Blocks, Singles, BlocksWithPointers, OfLength } form = Any;
	int32_t from = 0, to = 0;       // the drive's sectors it is told of
	int64_t after = 0;              // once so many sectors were read from the disc
	int times = 0;                  // of each sector, at its first so many reads from the disc (0: at every one)
	double chance = 1;
	int length = 0;                 // OfLength: reads of so many sectors, with pointers
	std::string words() const {
		static const char* const whats[] = {"refuses", "refuses after seconds", "silence after seconds", "half silence after seconds", "wrong after seconds", "right after seconds",
		                                    "flagged silence", "flagged noise", "noise", "another place", "crawls", "spoils"};
		static const char* const forms[] = {"", " with pointers", " in 294", " in 296", " with the Q", " in blocks", " alone", " in blocks with pointers", " in reads of one length"};
		return std::string(whats[what]) + forms[form] + (length ? " (" + std::to_string(length) + ")" : "") + " [" + std::to_string(from) + ", " + std::to_string(to) + ")" + (after ? " after " + std::to_string(after) : "") +
		       (times ? " at the first " + std::to_string(times) : "") + (chance < 1 ? " by chance " + std::to_string(chance) : "");
	}
};

// As make_disc (fake_rip_drive.h), its noise made quickly: these discs are long enough that no drive's
// memory holds much of one.
inline RipDisc long_disc(const std::vector<int>& sectors, const std::vector<int>& pauses, int32_t first, unsigned seed) {
	RipDisc d;
	int32_t at = first;
	for (size_t t = 0; t < sectors.size(); ++t) {
		d.toc.tracks.push_back({(int)t + 1, at, true, false});
		d.index0.push_back(t == 0 ? -150 : at - pauses[t - 1]);
		d.isrc.push_back("");
		at += sectors[t];
	}
	d.toc.leadout = at;
	d.program.resize((size_t)at * 2352);
	uint64_t x = 0x9e3779b97f4a7c15ull * (seed + 1);
	for (size_t i = 0; i + 8 <= d.program.size(); i += 8) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		int16_t v[4];
		std::memcpy(v, &x, 8);
		for (int16_t& s : v) s = (int16_t)(s / 4);
		std::memcpy(d.program.data() + i, v, 8);
	}
	for (size_t t = 0; t < sectors.size(); ++t) {
		const size_t end = (size_t)(d.toc.tracks[t].start + sectors[t]) * 2352;
		std::fill(d.program.begin() + (ptrdiff_t)(end - (size_t)pauses[t] * 2352), d.program.begin() + (ptrdiff_t)end, 0);
	}
	return d;
}

class LiarDrive final : public arietta::RipDrive {
public:
	LiarDrive(RipDisc disc, unsigned seed) : disc_(std::move(disc)), chance_(seed) {}

	int offset = 0;
	bool gives_c2 = true, gives_q = true, q_in_front = false, reads_before_zero = false, reads_past_end = true;
	int cache = 0, readahead = 32;
	bool repeats = false;                   // gives its last answer again at once where asked for the very same
	bool partly = false;                    // gives of a read what it keeps from its memory, and reads the rest
	bool q_of_now = false;                  // the Q of what comes from its memory names the place asked for, whatever the audio is
	bool refreshes = false;                 // what is given from its memory is kept as if it had just been read
	int behind = 0;                         // sectors before the one asked for that it takes in as well, having gone there
	double answers = 0.0005;                // seconds any answer takes, one from its memory too
	double late = 0;                        // chance of an answer coming some milliseconds later than the drive had it
	std::function<double(int32_t lsn, int count)> dawdles;   // seconds more that a read takes, whatever it gives
	std::vector<Lie> lies;

	int64_t commands = 0, disc_sectors = 0;
	int32_t watch_sector = INT32_MIN;       // each read of it is printed, of every one at INT32_MAX (for looking into a drive that got the better of the ripper)

	std::string words() const {
		std::string out = "offset " + std::to_string(offset) + ", " + (gives_c2 ? "pointers" : "no pointers") + ", " + (gives_q ? q_in_front ? "Q in front" : "Q" : "no Q") + ", keeps " + std::to_string(cache) +
		                  (repeats ? ", repeats" : "") + (partly ? ", gives what it keeps of a read" : "") + (q_of_now ? ", its memory's Q the one asked for" : "") +
		                  (refreshes ? ", keeps longer what is asked for again" : "") + (behind ? ", reads from " + std::to_string(behind) + " before" : "") + (late > 0 ? ", late by chance " + std::to_string(late) : "") +
		                  (answers > 0.001 ? ", answers in " + std::to_string(answers * 1000) + " ms" : "");
		for (const Lie& l : lies) out += "\n  " + l.words();
		return out;
	}

	arietta::DriveIdentity identity() const override { return {"TEST", "LIAR", "1.0"}; }
	const arietta::CdToc& toc() const override { return disc_.toc; }
	std::string device() const override { return "liar"; }
	bool c2() override { return gives_c2; }
	bool q_with_audio(int& skew) override {
		if (!q_asked_) {
			q_asked_ = true;
			q_ = gives_q && arietta::q_skew_of(*this, q_skew_);
		}
		skew = q_skew_;
		return q_;
	}
	int largest_read() const override { return 16; }
	void set_speed(int) override {}
	std::string isrc(int) override { return {}; }
	std::string mcn() override { return {}; }
	double clock() override { return now_; }

	bool read_audio(int32_t lsn, int count, uint8_t* audio, uint8_t* c2, uint8_t* q, std::string* why) override {
		++commands;
		if (count <= 0) return true;
		if ((watch_sector >= lsn && watch_sector < lsn + count) || watch_sector == INT32_MAX)
			std::printf("  %.1f s: [%d, %d) in %d%s%s, sectors a read %d\n", now_, lsn, lsn + count, way_.c2, c2 ? " with pointers" : "", q ? " with Q" : "", way_.sectors);
		if (why) *why = "refused";
		now_ += answers;
		if (dawdles) now_ += dawdles(lsn, count);
		if (late > 0 && std::uniform_real_distribution<double>(0, 1)(hurry_) < late) now_ += std::uniform_real_distribution<double>(0.003, 0.015)(hurry_);
		const int32_t low = reads_before_zero ? -150 : 0, high = disc_.toc.leadout + (reads_past_end ? 100 : 0);
		if (count > 16 || lsn < low || lsn + count > high || (c2 && !gives_c2) || (q && !gives_q)) return false;
		const auto asked = [&](const Lie& l) {
			switch (l.form) {
				case Lie::OfLength: return c2 && count == l.length;
				case Lie::Any: return true;
				case Lie::Pointers: return c2 != nullptr;
				case Lie::In294: return c2 && way_.c2 == 294;
				case Lie::In296: return c2 && way_.c2 == 296;
				case Lie::WithQ: return q != nullptr;
				case Lie::Blocks: return count > 1;
				case Lie::Singles: return count == 1;
				case Lie::BlocksWithPointers: return count > 1 && c2;
			}
			return false;
		};
		const auto told = [&](const Lie& l, int32_t at) { return at >= l.from && at < l.to && disc_sectors >= l.after && asked(l); };
		std::vector<Sector> give;
		bool from_memory = true;
		for (int i = 0; i < count && from_memory; ++i) from_memory = memory_.count(lsn + i) > 0;
		if (!from_memory && repeats && lsn == last_lsn_ && count == (int)last_.size()) {
			give = last_;
			from_memory = true;
		} else if (from_memory)
			for (int i = 0; i < count; ++i) give.push_back(memory_.at(lsn + i));
		if (!from_memory) {
			const bool went = lsn != head_;
			if (went) now_ += 0.02 + std::min(0.12, std::abs((double)lsn - head_) * 0.00001);
			head_ = lsn + count;
			bool slow = false, no = false;
			for (int i = 0; i < count; ++i) {
				if (const auto kept = memory_.find(lsn + i); partly && kept != memory_.end()) {
					give.push_back(kept->second);
					if (q_of_now) give.back().at = lsn + i;
					continue;
				}
				Sector s = disc_sector(lsn + i);
				for (size_t k = 0; k < lies.size(); ++k) {
					const Lie& l = lies[k];
					if (l.what == Lie::Spoil || !told(l, lsn + i)) continue;
					if (l.times > 0 && told_[{k, lsn + i}]++ >= l.times) continue;
					if (l.chance < 1 && std::uniform_real_distribution<double>(0, 1)(chance_) >= l.chance) continue;
					switch (l.what) {
						case Lie::Refuse: no = true; break;
						case Lie::StallRefuse: no = slow = true; break;
						case Lie::StallSilence:
							slow = true;
							std::fill(s.audio.begin(), s.audio.end(), 0);
							break;
						case Lie::StallHalf:
							slow = true;
							std::fill(s.audio.begin(), s.audio.begin() + 1176, 0);
							break;
						case Lie::StallNoise: {
							slow = true;
							std::mt19937 same((unsigned)(lsn + i) * 31u + (unsigned)k);
							spoil(s, same, false);
							break;
						}
						case Lie::StallRight: slow = true; break;
						case Lie::FlaggedSilence:
							std::fill(s.audio.begin(), s.audio.end(), 0);
							std::fill(s.c2.begin(), s.c2.end(), 0xff);
							break;
						case Lie::FlaggedNoise: spoil(s, chance_, true); break;
						case Lie::Noise: spoil(s, chance_, false); break;
						case Lie::Elsewhere: s = disc_sector(std::clamp<int32_t>(lsn + i + 9, 0, disc_.toc.leadout - 1)); break;
						case Lie::Crawl: now_ += 5.0 / 75; break;
						case Lie::Spoil: break;
					}
				}
				give.push_back(std::move(s));
			}
			if (slow) now_ += 6.4;
			now_ += count / 75.0 / 24;
			disc_sectors += count;
			if (no) {
				head_ = -1000;
				return false;
			}
			const auto told_of = [&](int32_t at) { return std::any_of(lies.begin(), lies.end(), [&](const Lie& l) { return l.what != Lie::Spoil && at >= l.from && at < l.to; }); };
			for (int i = went ? behind : 0; i > 0; --i)
				if (lsn - i >= low && !memory_.count(lsn - i) && !told_of(lsn - i)) keep(lsn - i, disc_sector(lsn - i));
			for (int i = 0; i < count; ++i) keep(lsn + i, give[(size_t)i]);
			// Reading on, as far as nothing is told of (a drive that stalls does not do so unasked).
			for (int i = 0; i < (cache > 0 ? readahead : 0); ++i) {
				const int32_t at = lsn + count + i;
				if (at >= disc_.toc.leadout || told_of(at)) break;
				keep(at, disc_sector(at));
				head_ = at + 1;
			}
		} else {
			now_ += 0.0001;
			for (int i = 0; refreshes && i < count; ++i)
				if (memory_.count(lsn + i)) keep(lsn + i, Sector(memory_.at(lsn + i)));
			for (int i = 0; q_of_now && i < count; ++i) give[(size_t)i].at = lsn + i;
		}
		last_ = give;
		last_lsn_ = lsn;
		for (int i = 0; i < count; ++i) {
			const Sector& s = give[(size_t)i];
			std::memcpy(audio + (size_t)i * 2352, s.audio.data(), 2352);
			if (c2) std::memcpy(c2 + (size_t)i * 294, s.c2.data(), 294);
			if (q) make_q(s.at, q + (size_t)i * 12);
			if (q && c2 && way_.q_first != q_in_front) {        // read as laid out otherwise: neither makes sense
				std::memset(q + (size_t)i * 12, 0x5a, 12);
				std::memset(c2 + (size_t)i * 294, 0x5a, 16);
			}
		}
		for (size_t k = 0; k < lies.size(); ++k)        // (each in a place of its own: two would undo each other)
			if (lies[k].what == Lie::Spoil && asked(lies[k])) audio[100 + 4 * k] ^= 0x55;
		return true;
	}

	bool read_q(int32_t lsn, uint8_t q[12]) override {
		++commands;
		now_ += 0.003;
		if (!gives_q) return false;
		make_q(lsn, q);
		return true;
	}

	Bytes truth(int64_t from, int64_t to) const {
		Bytes out((size_t)(to - from) * 4, 0);
		const int64_t frames = (int64_t)disc_.program.size() / 4, a = std::clamp<int64_t>(from, 0, frames), b = std::clamp<int64_t>(to, a, frames);
		if (b > a) std::memcpy(out.data() + (size_t)(a - from) * 4, disc_.program.data() + (size_t)a * 4, (size_t)(b - a) * 4);
		return out;
	}

private:
	struct Sector {
		Bytes audio, c2;
		int32_t at = 0;
	};
	Sector disc_sector(int32_t lsn) const {
		const int64_t first = (int64_t)lsn * 588 - offset;
		return {truth(first, first + 588), Bytes(294, 0), lsn};
	}
	static void spoil(Sector& s, std::mt19937& by, bool flagged) {
		for (int k = 0; k < 10; ++k) {
			const size_t byte = by() % 2352;
			s.audio[byte] ^= (uint8_t)(1 + by() % 255);
			if (flagged) s.c2[byte / 8] |= (uint8_t)(0x80 >> (byte % 8));
		}
	}
	void keep(int32_t lsn, const Sector& s) {
		if (cache <= 0) return;
		if (!memory_.count(lsn)) order_.push_back(lsn);
		else if (refreshes) {
			order_.erase(std::find(order_.begin(), order_.end(), lsn));
			order_.push_back(lsn);
		}
		memory_[lsn] = s;
		while ((int)order_.size() > cache) {
			memory_.erase(order_.front());
			order_.pop_front();
		}
	}
	void make_q(int32_t at, uint8_t q[12]) const {
		int track = 1, index = 1;
		int32_t rel = at;
		if (at >= disc_.toc.leadout) {
			track = 0xaa;
			rel = at - disc_.toc.leadout;
		} else {
			for (size_t t = 0; t < disc_.toc.tracks.size(); ++t)
				if (at >= disc_.index0[t]) track = (int)t + 1;
			const int32_t start = disc_.toc.tracks[(size_t)track - 1].start;
			index = at < start ? 0 : 1;
			rel = at < start ? start - at : at - start;
		}
		const auto bcd = [](int v) { return (uint8_t)((v / 10) << 4 | v % 10); };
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
	}

	RipDisc disc_;
	std::mt19937 chance_, hurry_{chance_};
	double now_ = 0;
	int32_t head_ = -1000, last_lsn_ = INT32_MIN;
	std::map<int32_t, Sector> memory_;
	std::deque<int32_t> order_;
	std::vector<Sector> last_;
	std::map<std::pair<size_t, int32_t>, int> told_;
	bool q_asked_ = false, q_ = false;
	int q_skew_ = 0;
};

}  // namespace fake
