// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/drive_audition.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace arietta {

namespace {

constexpr double kMostOnce = 20, kMostInAll = 120;   // seconds: of one reading, and of looking for a measure
constexpr double kFastEnough = 4;      // times the music's pace: a way is not given up for speed above it
constexpr double kQSlows = 1.4;        // so many times slower with the Q, a drive is read without it first
constexpr int kStretch = 288;          // sectors: more than two of the 128 after which a drive was seen to stall

struct Heard {
	bool whole = false;
	std::string why;
	double seconds = 0;                    // from the end of the first read on: the way there is not the way's
	int timed = 0;                         // the sectors that took
	double took = 0;                       // all of it
	std::vector<uint8_t> audio, q;
	int flagged = 0;
};

// The stretch read one way, given up at the first read that fails or takes seconds, and once it
// has taken `most` seconds.
Heard hear(RipDrive& drive, const ReadWay& way, int32_t from, bool with_q, double most, const std::function<bool()>& stop, std::map<int32_t, bool>& slow) {
	Heard h;
	drive.set_way(way);
	const int piece = std::clamp(way.sectors, 1, std::max(1, drive.largest_read()));
	h.audio.resize((size_t)kStretch * kCdSectorBytes);
	if (with_q) h.q.assign((size_t)kStretch * 12, 0);
	std::vector<uint8_t> c2((size_t)piece * kCdC2Bytes);
	const double began = drive.clock();
	double first_came = began;
	for (int at = 0; at < kStretch; at += piece) {
		if (stop && stop()) {
			h.why = "stopped";
			return h;
		}
		const int n = std::min(piece, kStretch - at);
		const double asked = drive.clock();
		const bool came = drive.read_audio(from + at, n, h.audio.data() + (size_t)at * kCdSectorBytes, way.c2 ? c2.data() : nullptr,
		                                   with_q ? h.q.data() + (size_t)at * 12 : nullptr, nullptr);
		if (drive.clock() - asked >= kReadStalls) {
			if (came) note_slow(slow, from + at, n, h.audio.data() + (size_t)at * kCdSectorBytes);
			h.why = "stalled";
			return h;
		}
		if (!came) {
			h.why = "refused";
			return h;
		}
		if (drive.clock() - began > most) {
			h.why = "slow";
			return h;
		}
		if (at == 0) {
			first_came = drive.clock();
			h.timed = kStretch - n;
		}
		if (way.c2)
			for (int i = 0; i < n; ++i) {
				const auto first = c2.begin() + (ptrdiff_t)i * kCdC2Bytes;
				h.flagged += std::any_of(first, first + kCdC2Bytes, [](uint8_t b) { return b != 0; });
			}
	}
	h.took = drive.clock() - began;
	h.seconds = std::max(1e-6, drive.clock() - first_came);
	h.whole = true;
	return h;
}

double pace_of(const Heard& h) { return h.whole ? h.timed / 75.0 / h.seconds : 0; }

int silent_sectors(const std::vector<uint8_t>& audio) {
	int n = 0;
	for (size_t at = 0; at + kCdSectorBytes <= audio.size(); at += kCdSectorBytes)
		n += std::all_of(audio.begin() + (ptrdiff_t)at, audio.begin() + (ptrdiff_t)(at + kCdSectorBytes), [](uint8_t b) { return b == 0; });
	return n;
}

// Whether the Qs that came with the stretch can be read, and agree on where they lie.
bool places_agree(const std::vector<uint8_t>& q, int32_t from) {
	std::map<int32_t, int> seen;
	int ok = 0, most = 0;
	for (int i = 0; i < kStretch; ++i) {
		const SubQ s = parse_subq(q.data() + (size_t)i * 12);
		if (!s.ok) continue;
		++ok;
		most = std::max(most, ++seen[s.absolute - (from + i)]);
	}
	return ok * 2 >= kStretch && most * 10 >= ok * 9;
}

std::string times(double pace) {
	char text[32];
	std::snprintf(text, sizeof text, "%.1fx", pace);
	return text;
}

}  // namespace

std::string Audition::words() const {
	std::string out;
	for (const WayTried& t : tried) out += (out.empty() ? "" : "; ") + t.way.words() + ": " + (t.pace > 0 ? times(t.pace) : std::string()) + (t.pace > 0 && !t.why.empty() ? ", " : "") + t.why;
	if (q_pace > 0) out += "; with each sector's place (Q): " + times(q_pace) + (q_slow ? ", where it read at " + times(pace) + " without" : "");
	return out;
}

Audition audition(RipDrive& drive, const std::function<bool()>& stop) {
	Audition a;
	const ReadWay before = drive.way();
	drive.set_speed(0);                    // tried at the speed a rip reads at
	const auto give_up = [&] {
		drive.set_way(before);
		return a;
	};
	// Stopped with a measure but not all tried: nothing of it is kept.
	const auto give_up_unsure = [&] {
		a.sure = false;
		return give_up();
	};
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive.toc());
	if (tracks.empty()) return a;
	const int32_t first = tracks.front().start, end = tracks.back().end;
	if (end - first < 3 * kStretch) return a;
	// What the drive keeps of a stretch is pushed out by reading elsewhere before it is read again, round the
	// places that give it trouble.
	std::set<int32_t> trouble;
	int most_kept = 1200;
	const auto elsewhere = [&](int32_t from, const ReadWay& plain) {
		drive.set_way(plain);
		const int piece = std::clamp(plain.sectors, 1, std::max(1, drive.largest_read()));
		std::vector<uint8_t> audio((size_t)piece * kCdSectorBytes);
		const double left = drive.clock();
		int got = 0;
		int32_t at = from - first > end - from ? first : std::max<int32_t>(first, std::max(from + 2 * kStretch, end - 2 * most_kept));
		while (at + piece <= end && got < most_kept) {
			if ((stop && stop()) || drive.clock() - left > kMostOnce) return;
			if (trouble.count(at / 100)) {
				at = (at / 100 + 1) * 100;
				continue;
			}
			const double asked = drive.clock();
			const bool came = drive.read_audio(at, piece, audio.data(), nullptr, nullptr, nullptr);
			if (came && drive.clock() - asked < kReadStalls) {
				got += piece;
				at += piece;
				continue;
			}
			if (came) note_slow(a.slow, at, piece, audio.data());
			trouble.insert(at / 100);
		}
	};
	// The stretch read past the drive's memory. No disc turns fast enough for what comes at a hundred times the music's
	// pace: then the memory was not emptied, and more is read to do it.
	const auto fresh = [&](const ReadWay& way, int32_t from, bool with_q, double most, const ReadWay& plain) {
		for (;;) {
			elsewhere(from, plain);
			Heard h = hear(drive, way, from, with_q, most, stop, a.slow);
			if (pace_of(h) < 100) return h;
			if (most_kept > 5000) {                    // (a disc that fits into it whole)
				h.whole = false;
				h.why = "from the drive's memory";
				return h;
			}
			most_kept *= 2;
		}
	};
	const std::vector<ReadWay> ways = read_ways();
	// The measure: a stretch of music that comes alike twice, read plainly, as every program reads a disc. A plain
	// way further down is the measure only where those before it cannot be read by at all: that a way
	// spoils its audio alike each time shows only against another.
	const double began = drive.clock();
	Heard measure;
	ReadWay plain;
	int32_t from = 0;
	for (const ReadWay& way : ways) {
		if (way.c2 || measure.whole) continue;
		bool reads = false;
		for (const int part : {8, 4, 12, 2, 14, 6, 10, 3, 13, 5, 11, 7, 9, 1, 15}) {
			const int32_t at = std::clamp<int32_t>(first + (int32_t)((int64_t)(end - first) * part / 16), first, end - kStretch);
			if ((stop && stop()) || drive.clock() - began > kMostInAll) return give_up();
			const Heard once = hear(drive, way, at, false, kMostOnce, stop, a.slow);
			if (!once.whole) continue;
			reads = true;
			if (silent_sectors(once.audio) > kStretch * 3 / 4) continue;
			Heard twice = fresh(way, at, false, kMostOnce, way);
			if (!twice.whole || twice.audio != once.audio) continue;
			measure = std::move(twice);
			plain = way;
			from = at;
			break;
		}
		if (!measure.whole && reads) return give_up();     // it reads, but nowhere alike: the next disc may do
	}
	if (!measure.whole || (stop && stop())) return give_up();
	a.sure = true;
	const double most = measure.took * 3 + 1;       // slower is no use
	a.plain_pace = a.pace = pace_of(measure);
	a.way = plain;
	a.tried.push_back({plain, true, a.plain_pace, {}});
	const auto wrong_with = [&](const Heard& h) -> std::string {
		if (!h.whole) return h.why;
		// (A sector or two that come otherwise now and then are the disc's; a way that spoils the
		// audio does it all the way through.)
		int otherwise = 0;
		for (int i = 0; i < kStretch; ++i) otherwise += std::memcmp(h.audio.data() + (size_t)i * kCdSectorBytes, measure.audio.data() + (size_t)i * kCdSectorBytes, kCdSectorBytes) != 0;
		if (otherwise > kStretch / 50) return "other audio than read plainly";
		if (h.flagged * 10 > kStretch) return "flags sectors that came rightly";
		if (pace_of(h) < kFastEnough && pace_of(h) * 3 < a.plain_pace) return "slow";
		return {};
	};
	for (const ReadWay& way : ways) {
		if (!way.c2) continue;
		const Heard h = fresh(way, from, false, most, plain);
		if (stop && stop()) return give_up_unsure();
		const std::string why = wrong_with(h);
		a.tried.push_back({way, why.empty(), pace_of(h), why});
		if (!why.empty()) continue;
		a.way = way;
		a.pace = pace_of(h);
		break;
	}
	// The Q with it, behind the pointers or in front of them: its own check tells which.
	for (const bool in_front : {false, true}) {
		if (in_front && !a.way.c2) break;
		if (a.way.by == ReadWay::By::System || (stop && stop())) break;
		ReadWay way = a.way;
		way.q_first = in_front;
		const Heard h = fresh(way, from, true, most, plain);
		if (!h.whole) break;
		if (!wrong_with(h).empty() || !places_agree(h.q, from)) continue;
		a.way = way;
		a.q = true;
		a.q_pace = pace_of(h);
		if (a.q_pace * kQSlows < a.pace) {
			// Once more, each, before it is said to slow the drive.
			const Heard with = fresh(way, from, true, most, plain);
			const Heard without = fresh(way, from, false, most, plain);
			a.q_pace = std::max(a.q_pace, pace_of(with));
			if (without.whole) a.pace = std::min(a.pace, pace_of(without));
			a.q_slow = a.q_pace * kQSlows < a.pace;
		}
		break;
	}
	if (stop && stop()) return give_up_unsure();
	drive.set_way(a.way);
	return a;
}

}  // namespace arietta
