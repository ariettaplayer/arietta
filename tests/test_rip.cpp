// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The ripper: reading a disc so that what is kept is what was pressed, through a drive that does
// everything real drives do wrong (fake_rip_drive.h).
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>

#include "engine/accuraterip.h"
#include "engine/ctdb.h"
#include "engine/ctdb_repair.h"
#include "engine/rip_drive.h"
#include "engine/processor.h"
#include "engine/drive_audition.h"
#include "engine/drive_test.h"
#include "engine/secure_read.h"
#include "fake_rip_drive.h"
#include "liar_drive.h"
#include "library/rip_drives.h"
#include "library/rip_job.h"
#include "engine/source.h"
#include "engine/version.h"
#include "library/tags.h"
#include "portable.h"
#include "test_files.h"

using namespace arietta;

namespace {

template <class Drive>
DriveTraits traits_of(const Drive& d) {
	DriveTraits t;
	t.offset = d.offset;
	t.offset_known = true;
	t.c2 = d.gives_c2;
	t.caches = d.cache > 0;
	t.cache_sectors = d.cache;
	t.before_zero = d.reads_before_zero;
	t.past_end = d.reads_past_end;
	t.tried = true;                    // as a drive whose way was found by its trial
	return t;
}

// The frames of track `i` (0-based) as cd_audio_tracks gives them.
std::pair<int64_t, int64_t> frames_of(const fake::RipDrive& d, size_t i) {
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	return {(int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588};
}

}  // namespace

// A drive's answer with CD-Text is read only as far as the room it was given and its own head
// allow, in whole packs. Until 2026-12-11 the length its head named was handed to libcdio's
// reader of packs as it was, against a buffer libcdio had sized by the drive's first answer (the
// readers' second pass of the audit of 2026-12-11).
TEST(Rip, CdTextFromADriveIsReadNoFurtherThanItsRoom) {
	std::vector<uint8_t> reply(9220);
	reply[0] = 0xFF;
	reply[1] = 0xF2;
	EXPECT_EQ(cdtext_bytes(reply.data(), reply.size()), 9216u);
	reply[0] = 0;
	reply[1] = 2;
	EXPECT_EQ(cdtext_bytes(reply.data(), reply.size()), 0u);
	reply[1] = 40;
	EXPECT_EQ(cdtext_bytes(reply.data(), 40), 36u);
	reply[1] = 2 + 18 * 3 + 5;   // a pack cut short is no pack
	EXPECT_EQ(cdtext_bytes(reply.data(), reply.size()), 54u);
	EXPECT_EQ(cdtext_bytes(reply.data(), 3), 0u);
}

TEST(Rip, TheSubChannelSaysWhereEachTrackAndIndexBegins) {
	fake::RipDrive d(fake::make_disc({300, 400, 200}, {0, 90}));
	uint8_t q[12];
	ASSERT_TRUE(d.read_q(10, q));
	SubQ s = parse_subq(q);
	EXPECT_TRUE(s.ok);
	EXPECT_EQ(s.track, 1);
	EXPECT_EQ(s.index, 1);
	EXPECT_EQ(s.absolute, 10);
	EXPECT_EQ(s.relative, 10);
	// The pause of 90 sectors before track 3 (which begins at 700) counts down to it.
	ASSERT_TRUE(d.read_q(650, q));
	s = parse_subq(q);
	EXPECT_TRUE(s.ok);
	EXPECT_EQ(s.track, 3);
	EXPECT_EQ(s.index, 0);
	EXPECT_EQ(s.relative, -50);
	EXPECT_EQ(s.absolute, 650);
	// A check that does not agree is no answer.
	q[4] ^= 1;
	EXPECT_FALSE(parse_subq(q).ok);
}

TEST(Rip, TheDrivesOffsetIsMadeGood) {
	for (int offset : {6, 667, -1164, 0, 588, -30}) {
		fake::RipDrive d(fake::make_disc({300, 400, 250}));
		d.offset = offset;
		d.reads_before_zero = d.reads_past_end = true;
		for (size_t t = 0; t < 3; ++t) {
			const auto [from, to] = frames_of(d, t);
			SecureReader r(d, traits_of(d), from, to);
			ASSERT_TRUE(r.copy());
			EXPECT_EQ(r.audio(), d.truth(from, to)) << "offset " << offset << ", track " << t + 1;
			EXPECT_EQ(r.silent_frames(), 0);
			EXPECT_TRUE(r.suspects().empty());
		}
	}
}

TEST(Rip, WhatTheDriveWillNotReadAroundTheProgramIsSilence) {
	// +667: the last 667 frames of the disc lie in the lead-out for this drive.
	fake::RipDrive late(fake::make_disc({300, 400}));
	late.offset = 667;
	auto [from, to] = frames_of(late, 1);
	SecureReader r(late, traits_of(late), from, to);
	ASSERT_TRUE(r.copy());
	EXPECT_EQ(r.silent_frames(), 667);
	std::vector<uint8_t> expected = late.truth(from, to);
	std::fill(expected.end() - 667 * 4, expected.end(), 0);
	EXPECT_EQ(r.audio(), expected);
	// -1164: the first frames of track 1 lie before LSN 0.
	fake::RipDrive early(fake::make_disc({300, 400}));
	early.offset = -1164;
	std::tie(from, to) = frames_of(early, 0);
	SecureReader e(early, traits_of(early), from, to);
	ASSERT_TRUE(e.copy());
	EXPECT_EQ(e.silent_frames(), 1164);
	expected = early.truth(from, to);
	std::fill(expected.begin(), expected.begin() + 1164 * 4, 0);
	EXPECT_EQ(e.audio(), expected);
}

TEST(Rip, ASectorThatComesWronglyNowAndThenIsReadUntilItAgrees) {
	fake::RipDrive d(fake::make_disc({300, 400}));
	d.offset = 6;
	d.reads_past_end = true;
	d.faults[350] = {fake::Fault::Flaky, 0.4, false};
	d.faults[351] = {fake::Fault::Flaky, 0.4, false};
	d.faults[500] = {fake::Fault::Flaky, 0.4, false};
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	EXPECT_EQ(r.audio(), d.truth(from, to));
	for (const Suspect& s : r.suspects()) {
		EXPECT_TRUE(s.settled) << s.lsn;
		EXPECT_TRUE(s.agreed >= 3 || s.pieced) << s.lsn;
		// Each of those disc sectors lies in two of the drive's (the offset is no whole sector).
		EXPECT_TRUE(s.lsn >= 350 && s.lsn <= 352 || s.lsn >= 500 && s.lsn <= 501) << s.lsn;
	}
}

// A scratch: every read of the sector comes wrongly, each in a few samples of its own, so no two
// reads of it agree as a whole. Each sample by itself comes right in most of them.
TEST(Rip, ASectorNoTwoReadsOfWhichAgreeIsSettledSampleBySample) {
	fake::RipDrive d(fake::make_disc({300, 400}));
	d.gives_c2 = true;
	d.faults[350] = {fake::Fault::Flaky, 1.0, true};
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	EXPECT_EQ(r.audio(), d.truth(from, to));
	const auto suspects = r.suspects();
	ASSERT_EQ(suspects.size(), 1u);
	EXPECT_EQ(suspects[0].lsn, 350);
	EXPECT_TRUE(suspects[0].settled);
	EXPECT_TRUE(suspects[0].pieced);
	EXPECT_EQ(suspects[0].ways, suspects[0].reads);
	EXPECT_LT(suspects[0].reads, 10);
	EXPECT_TRUE(r.doubtful_words().empty());
}

// Seen on a real drive with a scratched disc: in place of what it could not read, the drive gave
// silence (13 ms, three times in thirteen reads, once without its pointers saying so), and since
// those three reads agreed as a whole and the others each differed a little, the silence was
// kept: a drop out heard in the middle of the music.
TEST(Rip, WhatTheDriveGivesAsSilenceInPlaceOfAScratchIsNotKept) {
	// Whatever the luck, and also where the disc's sector lies in two of those asked for: the music, or said to be
	// the drive's silence where that came at every read.
	int as_meant = 0, right = 0;
	for (unsigned seed = 1; seed <= 400; ++seed) {
		fake::RipDrive d(fake::make_disc({300, 400}));
		d.seed(seed * 7919);
		d.offset = std::array{0, 6, 30, -200}[seed % 4];
		d.reads_past_end = true;
		d.reads_before_zero = true;
		d.gives_c2 = true;
		fake::Fault f{fake::Fault::Flaky, 1.0, true};
		f.mute = 0.3;
		f.mute_flagged = false;
		d.faults[350] = f;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		r.doubt_dead_silence();
		ASSERT_TRUE(r.settle());
		const bool music = r.audio() == d.truth(from, to);
		int muted = 0;
		bool said = false;
		for (const Suspect& s : r.suspects()) {
			muted += s.muted;
			said = said || (s.dead && s.ways == 1) || !s.settled;
		}
		right += music;
		as_meant += muted > 0;
		EXPECT_TRUE(music || said) << seed;
	}
	EXPECT_GT(right, 360);
	EXPECT_GT(as_meant, 100);
}

// A drive that stalls after so many sectors in a row, then says it read and gives silence without
// flagging it (a DVD writer of 2026-12-23: 0.2 s of nothing at the start of every track, and an hour
// a track for the rest). Its reads are asked for again at once, wherever they lie: at the very start,
// in quiet music, beside the disc's own silence.
// (Without error pointers: a drive whose stalls have nothing to do with them.)
TEST(Rip, WhatADriveGivesAfterAStallIsAskedForAgain) {
	for (const bool keeps : {false, true}) {
		fake::RipDrive d(fake::make_disc({600, 1000, 300}, {0, 75, 0}));
		d.offset = 6;
		d.reads_past_end = true;
		d.stall_every = 128;
		d.stall_keeps = keeps;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		// As many in a row before the track that the first stall falls on its very start.
		std::vector<uint8_t> before((size_t)24 * 2352);
		for (int32_t at = 472; at < 600; at += 24) ASSERT_TRUE(d.read_audio(at, std::min(24, 600 - at), before.data(), nullptr, nullptr, nullptr));
		ASSERT_TRUE(r.copy());
		EXPECT_GE(r.stalls(), 5) << keeps;
		EXPECT_EQ(r.audio(), d.truth(from, to)) << keeps;       // whole after the one reading
		// Of a block that came after seconds as part silence, part music, the music is not believed until it comes afresh.
		EXPECT_LE((int64_t)r.suspects().size(), 8 * r.stalls()) << keeps;
		ASSERT_TRUE(r.settle());
		for (const Suspect& s : r.suspects()) EXPECT_TRUE(s.settled) << keeps << ", sector " << s.lsn;
		EXPECT_EQ(r.audio(), d.truth(from, to)) << keeps;
	}
	// A drive that does not stall reads a disc's own silence once, however long it is; one that has
	// stalled asks for it again where it begins, not all the way through it.
	for (const int every : {0, 128}) {
		fake::RipDrive d(fake::make_disc({400, 4000, 300}, {0, 3000, 0}));
		d.stall_every = every;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		EXPECT_EQ(r.audio(), d.truth(from, to)) << every;
		if (every == 0) {
			EXPECT_LE(r.reads(), 4000 / 16 + 2);
			EXPECT_EQ(r.stalls(), 0);
		} else EXPECT_LT(r.reads(), 4000 / 16 * 3);
	}
}

// A drive that stalls over error pointers for several sectors at once (as a real one does, every
// 128 sectors) is read one sector at a time from its first stall on, its pointers kept.
TEST(Rip, ADriveThatStallsOverErrorPointersIsReadOneSectorAtATime) {
	for (const bool refuses : {false, true}) {
		fake::RipDrive d(fake::make_disc({600, 1000, 300}, {0, 75, 0}));
		d.gives_c2 = true;
		d.stall_every = 128;
		d.stall_c2 = true;
		d.stall_refuses = refuses;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		// (Its second stall is over the pointers in 296 bytes, which it does not mind for a moment.)
		EXPECT_EQ(d.stalled, 2) << refuses;
		EXPECT_EQ(r.stalls(), 2) << refuses;
		EXPECT_EQ(r.traits().way.sectors, 1) << refuses;
		EXPECT_GT(r.traits().way.c2, 0) << refuses;
		EXPECT_EQ(r.audio(), d.truth(from, to)) << refuses;
		EXPECT_TRUE(r.suspects().empty()) << refuses;
		// The next track's reader is told.
		arietta::DriveTraits known = traits_of(d);
		known.way = r.traits().way;
		const auto [a, b] = frames_of(d, 2);
		SecureReader next(d, known, a, b);
		ASSERT_TRUE(next.copy());
		EXPECT_EQ(d.stalled, 2) << refuses;
		EXPECT_EQ(next.audio(), d.truth(a, b)) << refuses;
	}
}

// Each fault known of drives and the way they are asked: the way the drive is given before its
// first rip, and a track read that way, whole.
namespace {

struct KnownDrive {
	std::string name;
	std::function<void(fake::RipDrive&)> make;
	arietta::ReadWay way;
	bool q = true, q_slow = false;
};

std::vector<KnownDrive> known_drives() {
	using Way = arietta::ReadWay;
	using By = Way::By;
	return {
		{"a good one", [](fake::RipDrive&) {}, {By::ReadCd, 294, 16, false}},
		{"stalls over pointers in 294 bytes", [](fake::RipDrive& d) { d.stalls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; }; }, {By::ReadCd, 296, 16, false}},
		{"refuses pointers in 294 bytes", [](fake::RipDrive& d) { d.refuses = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; }; }, {By::ReadCd, 296, 16, false}},
		{"stalls over pointers for several sectors", [](fake::RipDrive& d) { d.stalls = [](const Way&, int n, bool c2, bool) { return c2 && n > 1; }; }, {By::ReadCd, 294, 1, false}},
		{"stalls every 128 sectors with pointers, one sector or many in 294 bytes",
		 [](fake::RipDrive& d) {
			 d.stall_every = 128;
			 d.stall_c2 = d.stall_refuses = true;
		 },
		 {By::ReadCd, 294, 1, false}},
		{"stalls over any pointers", [](fake::RipDrive& d) { d.stalls = [](const Way&, int, bool c2, bool) { return c2; }; }, {By::ReadCd, 0, 16, false}},
		{"crawls with pointers", [](fake::RipDrive& d) { d.crawls = [](const Way&, int, bool c2, bool) { return c2; }; }, {By::ReadCd, 0, 16, false}},
		{"flags everything", [](fake::RipDrive& d) { d.flags_all = [](const Way&, int, bool, bool) { return true; }; }, {By::ReadCd, 0, 16, false}},
		{"gives other audio with pointers", [](fake::RipDrive& d) { d.spoils = [](const Way&, int, bool c2, bool) { return c2; }; }, {By::ReadCd, 0, 16, false}},
		{"gives none", [](fake::RipDrive& d) { d.gives_c2 = false; }, {By::ReadCd, 0, 16, false}},
		{"gives the Q before the pointers", [](fake::RipDrive& d) { d.q_in_front = true; }, {By::ReadCd, 294, 16, true}},
		{"the byte over 296 behind them, the Q in front",
		 [](fake::RipDrive& d) {
			 d.refuses = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
			 d.byte_behind = d.q_in_front = true;
		 },
		 {By::ReadCd, 296, 16, true}},
		{"stalls where the Q is asked for too", [](fake::RipDrive& d) { d.stalls = [](const Way&, int, bool, bool q) { return q; }; }, {By::ReadCd, 294, 16, false}, false},
		{"reads slowly where the Q is asked for", [](fake::RipDrive& d) { d.drags = [](const Way&, int, bool, bool q) { return q; }; }, {By::ReadCd, 294, 16, false}, true, true},
		{"stalls over pointers in 294 bytes, and is slow with the Q",
		 [](fake::RipDrive& d) {
			 d.stalls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
			 d.drags = [](const Way&, int, bool, bool q) { return q; };
		 },
		 {By::ReadCd, 296, 16, false}, true, true},
		{"gives no Q", [](fake::RipDrive& d) { d.gives_q = false; }, {By::ReadCd, 294, 16, false}, false},
		{"takes one sector a command", [](fake::RipDrive& d) { d.refuses = [](const Way&, int n, bool, bool) { return n > 1; }; }, {By::ReadCd, 294, 1, false}},
		{"knows only the old command", [](fake::RipDrive& d) { d.refuses = [](const Way& w, int, bool c2, bool q) { return w.by != By::ReadCdda || c2 || q; }; }, {By::ReadCdda, 0, 16, false}, false},
		{"takes no command at all", [](fake::RipDrive& d) { d.refuses = [](const Way& w, int, bool c2, bool q) { return w.by != By::System || c2 || q; }; }, {By::System, 0, 16, false}, false},
	};
}

}  // namespace

TEST(DriveAudition, EveryKnownFaultHasAWayRoundIt) {
	for (const KnownDrive& known : known_drives()) {
		SCOPED_TRACE(known.name);
		fake::RipDrive d(fake::make_disc({3000, 2000, 1500}));
		d.gives_c2 = true;
		d.cache = 400;
		known.make(d);
		int told = 0;
		std::string how;
		DriveTraits t = arietta::prepare_drive(d, "", {}, &how, [&] { ++told; });
		EXPECT_EQ(told, 1);
		ASSERT_TRUE(t.tried);
		EXPECT_EQ(t.way, known.way) << t.way.words() << "\n" << t.tried_words;
		EXPECT_EQ(t.q, known.q) << t.tried_words;
		EXPECT_EQ(t.q_slow, known.q_slow) << t.tried_words;
		EXPECT_EQ(t.c2, known.way.c2 > 0);
		EXPECT_LT(d.clock(), 60);
		// Read that way: quickly, whole, and a sector the pointers tell of found by them.
		d.faults[3500] = {.kind = fake::Fault::Flaky, .chance = 0.6};
		const double began = d.clock();
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, t, from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test(0, 0));
		ASSERT_TRUE(r.settle());
		EXPECT_EQ(r.audio(), d.truth(from, to));
		EXPECT_TRUE(r.traits().changes.empty()) << r.traits().changes.front();
		EXPECT_LT(d.clock() - began, 25);
	}
}

// A drive that is slow with the Q reads a track's first time without it, and still does not take
// another place's audio behind a damaged sector for the disc's.
TEST(DriveAudition, TheQOnlyWhereItIsNeededOnADriveItSlows) {
	double took[2] = {0, 0};
	for (const bool spare : {false, true}) {
		fake::RipDrive d(fake::make_disc({3000, 9000, 1500}));
		d.gives_c2 = true;
		d.cache = 400;
		d.drags = [](const arietta::ReadWay&, int, bool, bool q) { return q; };
		DriveTraits t = arietta::prepare_drive(d, "", {});
		ASSERT_TRUE(t.q_slow) << t.tried_words;
		t.q_slow = spare;
		d.leftovers = 6;
		d.faults[5000] = {.kind = fake::Fault::Flaky, .chance = 1, .flagged = true, .wrong_first = 0};
		d.faults[5000].chance = 0.7;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, t, from, to);
		const double began = d.clock();
		ASSERT_TRUE(r.copy());
		took[spare] = d.clock() - began;
		ASSERT_TRUE(r.settle());                  // (read once: no second reading shows what went unseen)
		EXPECT_EQ(r.audio(), d.truth(from, to)) << spare;
	}
	EXPECT_LT(took[1] * 2, took[0]);
}

// A stretch that comes otherwise each time is no measure: another is taken, and where there is
// none, nothing is said to be known.
TEST(DriveAudition, ADamagedStretchIsNoMeasure) {
	for (const bool everywhere : {false, true}) {
		fake::RipDrive d(fake::make_disc({4000, 4000}));
		d.gives_c2 = true;
		for (int32_t s = everywhere ? 0 : 3900; s < (everywhere ? 8000 : 4400); s += 40) d.faults[s] = {.kind = fake::Fault::Flaky, .chance = 0.5};
		const arietta::Audition a = arietta::audition(d);
		EXPECT_EQ(a.sure, !everywhere);
		if (a.sure) EXPECT_EQ(a.way, (arietta::ReadWay{arietta::ReadWay::By::ReadCd, 294, 16, false})) << a.words();
	}
}

// What only shows while a disc is read: a drive that begins to crawl over its pointers, one that
// crawls at its highest speed, and a damaged place, which is slow every way and changes nothing.
TEST(Rip, ADriveThatCrawlsIsReadAnotherWay) {
	using Way = arietta::ReadWay;
	for (const int kind : {0, 1, 2}) {
		SCOPED_TRACE(kind);
		fake::RipDrive d(fake::make_disc({600, 6000, 300}));
		d.gives_c2 = true;
		d.speed_now = d.speed_top = 7056;
		if (kind == 0) {
			d.crawl_from = 1500;
			d.crawls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
		} else if (kind == 1) d.crawls_above = 3000;
		else {
			d.crawl_from = 1500;
			d.crawls = [](const Way&, int, bool, bool) { return true; };
		}
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		EXPECT_EQ(r.audio(), d.truth(from, to));
		const DriveTraits& t = r.traits();
		if (kind == 2) {
			EXPECT_TRUE(t.changes.empty());
			EXPECT_LE(t.trials, 3);
			EXPECT_LT(d.clock(), 6000 / 75.0 * 5 + 150);       // the watch costs a little, not another rip
			continue;
		}
		ASSERT_EQ(t.changes.size(), 1u);
		EXPECT_GT(t.way.c2, 0);
		EXPECT_EQ(t.way.c2, kind == 0 ? 296 : 294);
		EXPECT_EQ(t.kbs > 0, kind == 1);
		EXPECT_LT(d.clock(), 90);                              // 400 seconds at that pace
		EXPECT_NE(t.changes.front().find("times the music's pace"), std::string::npos);
	}
}

// Another way is taken only where it gives the audio known to be the disc's: neither a quick
// answer nor one that is not silence says so.
TEST(Rip, AWayThatGivesOtherAudioIsNotTakenForItsSpeed) {
	using Way = arietta::ReadWay;
	for (const bool stalls : {false, true}) {
		SCOPED_TRACE(stalls);
		fake::RipDrive d(fake::make_disc({600, 6000, 300}));
		d.gives_c2 = true;
		if (stalls) d.stalls = [&d](const Way& w, int n, bool c2, bool) { return d.disc_sectors >= 1500 && c2 && w.c2 == 294 && n > 1; };
		else {
			d.crawl_from = 1500;
			d.crawls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
		}
		d.spoils = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 296; };
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		EXPECT_TRUE(r.audio() == d.truth(from, to));
		EXPECT_NE(r.traits().way.c2, 296);
	}
	// Stalling from the first read on, with nothing known yet: the audio read plainly is the measure.
	fake::RipDrive d(fake::make_disc({600, 1000, 300}));
	d.gives_c2 = true;
	d.stalls = [](const Way& w, int n, bool c2, bool) { return c2 && w.c2 == 294 && n > 1; };
	d.spoils = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 296; };
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	EXPECT_TRUE(r.audio() == d.truth(from, to));
	EXPECT_NE(r.traits().way.c2, 296);
}

// The Q of a way taken up while reading is looked for where that way gives it.
TEST(Rip, TheQIsFoundAnewWithAnotherWay) {
	using Way = arietta::ReadWay;
	fake::RipDrive d(fake::make_disc({600, 6000, 300}));
	d.gives_c2 = true;
	d.q_in_front = true;
	d.crawl_from = 1500;
	d.crawls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
	DriveTraits t = traits_of(d);
	t.way.q_first = true;
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, t, from, to);
	ASSERT_TRUE(r.copy());
	EXPECT_TRUE(r.audio() == d.truth(from, to));
	EXPECT_EQ(r.traits().way.c2, 296);
	EXPECT_TRUE(r.traits().way.q_first);
	EXPECT_TRUE(r.traits().q);
}

// A block refused and its sectors then given one by one as silence, each after seconds: not read,
// and said so.
TEST(Rip, SilenceAfterAStallIsNotBelievedOfASectorReadAlone) {
	using Way = arietta::ReadWay;
	fake::RipDrive d(fake::make_disc({1000, 300}));
	d.refuses = [&d](const Way&, int n, bool, bool) { return d.asked_at == 0 && n > 1; };
	d.hollow_alone = {0, 1, 2, 3};
	const auto [from, to] = frames_of(d, 0);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	std::set<int32_t> named;
	for (const Suspect& s : r.suspects()) {
		EXPECT_FALSE(s.settled) << s.lsn;
		named.insert(s.lsn);
	}
	EXPECT_EQ(named, (std::set<int32_t>{0, 1, 2, 3}));
	EXPECT_GT(r.stalls(), 0);
}

// A sector nothing ever said the place of never settles, and is named though no reading differed.
TEST(Rip, ASectorWhosePlaceIsNeverKnownIsNamed) {
	fake::RipDrive d(fake::make_disc({1000, 300}));
	d.gives_c2 = true;
	for (int i = 0; i < 16; ++i) d.q_spoilt.insert(i);
	d.faults[1] = {fake::Fault::Wrong, 1.0, false};
	const auto [from, to] = frames_of(d, 0);
	SecureReader r(d, traits_of(d), from, to, {.most_rereads = 4});
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	bool seen = false;
	for (const Suspect& s : r.suspects()) seen = seen || (s.lsn == 1 && !s.settled);
	EXPECT_TRUE(seen);
}

// Given up at any moment, the whole way the window goes ends with the read it is in: the drive's trial, the
// rip, and what is kept of the drive. Nothing half found out is kept, and the next rip begins anew.
TEST(DriveAudition, GivenUpAtAnyMomentNothingMoreIsAskedAndNothingKept) {
	const std::string memory = (test_files::temp_dir() / "drives-stopped.txt").generic_string();
	int64_t in_all = 0;
	for (int after = 0;; after = after < 20 ? after + 1 : after + 1 + after / 3) {
		SCOPED_TRACE(after);
		std::filesystem::remove(memory);
		fake::RipDrive d(fake::make_disc({900, 600}));
		d.gives_c2 = true;
		d.reads_before_zero = d.reads_past_end = true;
		d.cache = 200;
		const int64_t before = d.commands;
		int64_t stopped_at = -1;
		const auto stop = [&] {
			if (d.commands - before < after) return false;
			if (stopped_at < 0) stopped_at = d.commands;
			return true;
		};
		bool fetched = false;
		const RipFetch fetch = [&](const std::string&, std::string&, std::string&) { return !(fetched = true); };
		const DriveTraits t = arietta::prepare_drive(d, memory, fetch, nullptr, {}, stop);
		const bool through = stopped_at < 0;
		if (!through) EXPECT_FALSE(fetched);
		RipOptions o;
		o.folder = (test_files::temp_dir() / "rip-stopped").generic_string();
		std::filesystem::remove_all(o.folder);
		o.fetch = fetch;
		const RipReport r = rip_disc(d, t, {}, o, [&](const RipProgress&) { return !stop(); });
		remember_drive(memory, d.identity(), r.traits);
		if (stopped_at < 0) {
			EXPECT_TRUE(r.ok) << r.problem;
			in_all = d.commands - before;
			break;
		}
		EXPECT_EQ(r.problem, "stopped");
		EXPECT_LE(d.commands - stopped_at, 1);
		DriveTraits kept;
		EXPECT_EQ(recall_drive(memory, d.identity(), kept), through);
		if (through) EXPECT_TRUE(kept.before_zero && kept.past_end && kept.tried);
	}
	EXPECT_GT(in_all, 100);
}

// Given up, the trial of a drive ends with the read it is in, and nothing more is asked.
TEST(DriveAudition, GivenUpItEndsAtOnce) {
	fake::RipDrive d(fake::make_disc({3000, 2000}));
	d.gives_c2 = true;
	for (const int after : {0, 3, 30, 60}) {
		SCOPED_TRACE(after);
		const int64_t before = d.commands;
		int64_t stopped_at = -1;
		bool fetched = false;
		const auto stop = [&] {
			if (d.commands - before < after) return false;
			if (stopped_at < 0) stopped_at = d.commands;
			return true;
		};
		const DriveTraits t = arietta::prepare_drive(d, "", [&](const std::string&, std::string&, std::string&) { return !(fetched = true); }, nullptr, {}, stop);
		EXPECT_FALSE(t.tried);
		EXPECT_FALSE(fetched);
		ASSERT_GE(stopped_at, 0);
		EXPECT_LE(d.commands - stopped_at, 1);
	}
}

// The answer of a drive taken apart, with the flags it was given.
TEST(Rip, AnAnswerIsTakenApartAsTheDriveLaysItOut) {
	using arietta::ReadWay;
	std::vector<uint8_t> raw((size_t)(2352 + 296 + 16), 0);
	for (int i = 0; i < 2352; ++i) raw[(size_t)i] = (uint8_t)(i * 7);
	std::vector<uint8_t> audio(2352), c2(294), q(12);
	const ReadWay way{ReadWay::By::ReadCd, 296, 16, false};
	const auto sum = [&] { return std::count_if(c2.begin(), c2.end(), [](uint8_t b) { return b != 0; }); };
	// In front, as MMC has it.
	raw[2352] = 0x10;
	raw[2352 + 2 + 5] = 0x10;
	raw[2352 + 296] = 0xAB;
	arietta::take_apart(raw.data(), 1, way, audio.data(), c2.data(), q.data());
	EXPECT_EQ(audio, std::vector<uint8_t>(raw.begin(), raw.begin() + 2352));
	EXPECT_EQ(c2[5], 0x10);
	EXPECT_EQ(sum(), 1);
	EXPECT_EQ(q[0], 0xAB);
	// Behind them.
	raw[2352] = raw[2352 + 7] = 0;
	raw[2352 + 9] = 0x01;
	raw[2352 + 294] = 0x01;
	arietta::take_apart(raw.data(), 1, way, audio.data(), c2.data(), q.data());
	EXPECT_EQ(c2[9], 0x01);
	EXPECT_EQ(sum(), 1);
	// Behind them, but as well in front by what it says (a flag in the very first byte): both are kept.
	raw[2352 + 9] = 0;
	raw[2352] = raw[2352 + 294] = 0x80;
	arietta::take_apart(raw.data(), 1, way, audio.data(), c2.data(), q.data());
	EXPECT_EQ(c2[0], 0x80);
	raw[2352] = 0;
	raw[2352 + 9] = 0x01;
	// Neither: all of the sector is doubted.
	raw[2352 + 294] = 0;
	raw[2352 + 1] = 0x77;
	arietta::take_apart(raw.data(), 1, way, audio.data(), c2.data(), q.data());
	EXPECT_EQ(sum(), 294);
}

// The drive test says which way of reading makes a drive stall, and which gives other audio.
TEST(Rip, TheDriveTestTellsTheWaysApart) {
	fake::RipDrive d(fake::make_disc({3000, 2000}));
	d.gives_c2 = true;
	d.stall_every = 128;
	const std::vector<DriveWay> ways = drive_ways();
	int told = 0;
	const std::vector<DriveWayResult> all = test_drive(d, ways, 1000, 528, 35, [&](const DriveWayResult&) { ++told; });
	ASSERT_EQ(all.size(), ways.size());
	EXPECT_EQ(told, (int)ways.size());
	EXPECT_GT(all[0].slow.size(), 1u);
	EXPECT_GE(all[0].empty, 8);
	EXPECT_GE(all[0].otherwise, 8);
	EXPECT_LT(all[0].seconds, 50);
	for (const DriveWayResult& r : all)
		if (r.way.rest_every > 0) {
			EXPECT_TRUE(r.slow.empty());
			EXPECT_EQ(r.empty, 0);
			EXPECT_EQ(r.otherwise, 0);
			EXPECT_EQ(r.sectors, 528);
		}
	EXPECT_NE(drive_way_text(all[0]).find("stalls"), std::string::npos);
	EXPECT_EQ(all[0].way.piece, ReadWay{}.sectors);
}

// What the ways gave, in words: alike only where all of them read all of it alike.
TEST(Rip, TheDriveTestSaysAlikeOnlyWhereItWas) {
	std::vector<DriveWay> ways = drive_ways();
	ways.resize(3);
	ways[1].c2_bytes = 294;
	const auto words = [&](const std::function<void(fake::RipDrive&)>& make, size_t n) {
		fake::RipDrive d(fake::make_disc({3000, 2000}));
		d.gives_c2 = true;
		make(d);
		return arietta::drive_test_words(test_drive(d, {ways.begin(), ways.begin() + (ptrdiff_t)n}, 1000, 96, 35));
	};
	EXPECT_EQ(words([](fake::RipDrive&) {}, 3), "Every way gave the same audio.");
	// Nothing came at all, or one way alone gave anything: nothing was compared.
	const std::string none = words([](fake::RipDrive& d) { d.refuses = [](const ReadWay&, int, bool, bool) { return true; }; }, 3);
	EXPECT_NE(none.find("nothing to compare"), std::string::npos) << none;
	EXPECT_EQ(none.find("the same"), std::string::npos) << none;
	const std::string one = words([](fake::RipDrive& d) { d.refuses = [](const ReadWay&, int, bool c2, bool) { return c2; }; }, 3);
	EXPECT_NE(one.find("nothing to compare"), std::string::npos) << one;
	// One of three refused all.
	EXPECT_NE(words([](fake::RipDrive& d) { d.refuses = [](const ReadWay&, int, bool c2, bool) { return !c2; }; }, 3).find("not all of it was read"), std::string::npos);
	// Two ways, two answers: neither can be said to be the right one.
	const std::string tied = words([](fake::RipDrive& d) { d.spoils = [](const ReadWay&, int, bool c2, bool) { return !c2; }; }, 3);
	EXPECT_NE(tied.find("otherwise than in most"), std::string::npos) << tied;
	ways.erase(ways.begin());
	const std::string two = words([](fake::RipDrive& d) { d.spoils = [](const ReadWay&, int, bool c2, bool) { return !c2; }; }, 2);
	EXPECT_NE(two.find("no answer came more often"), std::string::npos) << two;
}

// Read once (no test()): what a drive gives as silence in place of a scratch is found in that one
// reading, where the music breaks off into digital silence and comes back out of it, and read
// again until it agrees; without that look it would be kept. A run of it over two sectors (an
// offset) is followed across them.
TEST(Rip, ReadOnceTheDrivesSilenceIsFoundInTheOneReading) {
	for (const int offset : {0, 6, -300}) {
		auto drive = [&] {
			auto d = std::make_unique<fake::RipDrive>(fake::make_disc({300, 400}));
			d->offset = offset;
			d->reads_past_end = true;
			d->gives_c2 = true;
			// Past the track's first three reads, which the reader makes before (for the sub-channel).
			for (const int sector : {450, 451, 600}) {
				fake::Fault f{fake::Fault::Flaky, 0.0, true};
				f.wrong_first = 1;          // silence at the first reading, rightly after
				f.mute = 1.0;
				f.mute_flagged = false;
				d->faults[sector] = f;
			}
			return d;
		};
		{
			auto d = drive();
			const auto [from, to] = frames_of(*d, 1);
			SecureReader r(*d, traits_of(*d), from, to);
			ASSERT_TRUE(r.copy());
			EXPECT_GE(r.doubt_dead_silence(), 3) << offset;
			ASSERT_TRUE(r.settle());
			EXPECT_EQ(r.audio(), d->truth(from, to)) << offset;
			int dead = 0;
			for (const Suspect& s : r.suspects()) {
				dead += s.dead;
				EXPECT_TRUE(s.settled) << offset << " " << s.lsn;
			}
			EXPECT_GE(dead, 3) << offset;
			EXPECT_FALSE(r.tested());
		}
		{
			// Without the look, one reading keeps the silence.
			auto d = drive();
			const auto [from, to] = frames_of(*d, 1);
			SecureReader r(*d, traits_of(*d), from, to);
			ASSERT_TRUE(r.copy());
			ASSERT_TRUE(r.settle());
			EXPECT_NE(r.audio(), d->truth(from, to)) << offset;
		}
	}
	// Music that only falls quiet is not doubted: a disc of noise without such a break has nothing,
	// nor has the silence at the end of a track before the next (the pause between them), nor a
	// break of more than half a second. One of less is.
	for (const int gap : {0, 80, 30}) {
		fake::RipDisc disc = fake::make_disc({300, 400, 300}, {0, 75});
		std::fill(disc.program.begin() + (ptrdiff_t)450 * 2352, disc.program.begin() + (ptrdiff_t)(450 + gap) * 2352, 0);
		fake::RipDrive d(disc);
		d.offset = 6;
		d.reads_past_end = true;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		EXPECT_EQ(r.doubt_dead_silence(), gap == 30 ? 31 : 0) << gap;
	}
}

// After a sector it cannot read, a drive gives the rest of the read as what its memory held from
// the read before: the sectors it read to empty that memory, the same ones before every read
// again, unflagged. Their Q names where they came from, so they are not counted, and they are
// read again by themselves.
TEST(Rip, WhatTheDriveGivesFromAnotherPlaceAfterAScratchIsNotKept) {
	for (const int shift : {0, 2}) {
		fake::RipDrive d(fake::make_disc({300, 400}));
		d.gives_c2 = true;
		d.cache = d.readahead = 8;
		d.leftovers = 3;
		d.q_audio_shift = shift;
		d.faults[350] = {fake::Fault::Wrong, 1, true};       // never read rightly
		d.faults[520] = {fake::Fault::Flaky, 0.7, true};
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		ASSERT_TRUE(r.settle());
		// Everything but the sector no read gives rightly is the disc's.
		std::vector<uint8_t> got = r.audio(), want = d.truth(from, to);
		const size_t a = (size_t)(350 * 588 - from) * 4, b = a + 588 * 4;
		std::fill(got.begin() + (ptrdiff_t)a, got.begin() + (ptrdiff_t)b, 0);
		std::fill(want.begin() + (ptrdiff_t)a, want.begin() + (ptrdiff_t)b, 0);
		EXPECT_EQ(got, want) << shift;
		int misplaced = 0;
		for (const Suspect& s : r.suspects()) {
			misplaced += s.misplaced;
			if (s.lsn != 350 && s.lsn != 520) EXPECT_TRUE(s.settled) << shift << " " << s.lsn;
		}
		EXPECT_GT(misplaced, 0) << shift;
	}
}

// Seen on the same disc: a sector the drive could not read, read by itself, came as another
// place's audio with no Q that could be read, the same way three times. Nothing says where such
// a reading came from: it is counted, but never settles a sample by itself.
TEST(Rip, AReadingNothingSaysThePlaceOfSettlesNothingByItself) {
	int as_meant = 0;
	for (unsigned seed = 1; seed <= 30; ++seed) {
		SCOPED_TRACE(seed);
		fake::RipDrive d(fake::make_disc({300, 400}));
		d.seed(seed * 7919);
		d.gives_c2 = true;
		d.faults[520] = {fake::Fault::Flaky, 0.8, true};
		d.alone_gives[520] = 610;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		ASSERT_TRUE(r.settle());
		bool seen = false;
		for (const Suspect& s : r.suspects())
			if (s.lsn == 520) {
				seen = true;
				EXPECT_GE(s.reads, 5);
				EXPECT_FALSE(s.settled);
			}
		if (!seen) {                                   // read rightly at once, both times
			EXPECT_TRUE(r.audio() == d.truth(from, to));
			continue;
		}
		++as_meant;
		// What it kept there is not taken as known: the repair is told to look.
		bool doubted = false;
		for (const CtdbDoubt& v : r.doubtful_words()) doubted = doubted || (v.word / 2 >= 520 * 588 && v.word / 2 < 521 * 588);
		EXPECT_TRUE(doubted);
	}
	EXPECT_GT(as_meant, 15);
}

// Real silence read wrongly now and then is still silence, not the drive's.
TEST(Rip, SilenceOnTheDiscReadWronglyIsStillSilence) {
	fake::RipDrive d(fake::make_disc({300, 400}, {40}));
	d.gives_c2 = true;
	d.faults[280] = {fake::Fault::Flaky, 0.6, false};
	d.faults[290] = {fake::Fault::Flaky, 0.4, true};
	const auto [from, to] = frames_of(d, 0);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	EXPECT_EQ(r.audio(), d.truth(from, to));
	for (const Suspect& s : r.suspects()) {
		EXPECT_TRUE(s.settled) << s.lsn;
		EXPECT_EQ(s.muted, 0) << s.lsn;
	}
}

TEST(Rip, ACacheIsEmptiedBeforeEveryReadThatMustBeFresh) {
	auto drive = [] {
		fake::RipDrive d(fake::make_disc({1500, 1500, 1500}, {}, 0, 11));
		d.cache = 1000;
		d.readahead = 64;
		// Wrong at the first read from the disc and right ever after: only a fresh read shows it.
		d.faults[2990] = {fake::Fault::Flaky, 0.5, false};
		return d;
	};
	const auto [from, to] = frames_of(drive(), 1);
	// Believed to have no cache: the second read comes from its memory and agrees with the first.
	{
		fake::RipDrive d = drive();
		DriveTraits t = traits_of(d);
		t.caches = false;
		SecureReader r(d, t, from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		EXPECT_GT(d.cache_hits, 0);
	}
	// Measured, and emptied: whatever came at first is read again from the disc.
	fake::RipDrive d = drive();
	DriveTraits t = traits_of(d);
	bool caches = false;
	int sectors = 0;
	ASSERT_TRUE(measure_cache(d, caches, sectors));
	EXPECT_TRUE(caches);
	EXPECT_GE(sectors, 1000 - 64);
	EXPECT_LE(sectors, 2000);
	t.caches = caches;
	t.cache_sectors = sectors;
	SecureReader r(d, t, from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	EXPECT_EQ(r.audio(), d.truth(from, to));
}

TEST(Rip, ADriveWithoutACacheIsToldApart) {
	fake::RipDrive d(fake::make_disc({1500, 1500, 1500}));
	bool caches = true;
	int sectors = 1;
	ASSERT_TRUE(measure_cache(d, caches, sectors));
	EXPECT_FALSE(caches);
	EXPECT_EQ(sectors, 0);
}

TEST(Rip, ErrorPointersSendASectorBackAtOnce) {
	fake::RipDrive d(fake::make_disc({300, 400}));
	d.gives_c2 = true;
	d.faults[420] = {fake::Fault::Flaky, 0.6, true};
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	// No second reading of the whole track: only what was flagged.
	ASSERT_TRUE(r.settle());
	EXPECT_EQ(r.audio(), d.truth(from, to));
	EXPECT_LT(r.reads(), 40);
}

TEST(Rip, ASectorTheDriveCannotGiveIsNamedAndSilent) {
	fake::RipDrive d(fake::make_disc({300, 400}));
	d.faults[450] = {fake::Fault::Unreadable};
	const auto [from, to] = frames_of(d, 1);
	ReadOptions o;
	o.most_rereads = 4;
	SecureReader r(d, traits_of(d), from, to, o);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	ASSERT_TRUE(r.settle());
	const std::vector<Suspect> s = r.suspects();
	ASSERT_EQ(s.size(), 1u);
	EXPECT_EQ(s[0].lsn, 450);
	EXPECT_TRUE(s[0].failed);
	EXPECT_FALSE(s[0].settled);
	std::vector<uint8_t> expected = d.truth(from, to);
	std::fill(expected.begin() + (450 - 300) * 2352, expected.begin() + (451 - 300) * 2352, 0);
	EXPECT_EQ(r.audio(), expected);
}

TEST(Rip, ASectorThatIsAlwaysWrongTheSameWayIsNotSeenByReadingAlone) {
	// Why the databases of other people's rips matter: copy and test agree on it.
	fake::RipDrive d(fake::make_disc({300, 400}));
	d.faults[420] = {fake::Fault::Wrong, 1, false};
	const auto [from, to] = frames_of(d, 1);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	ASSERT_TRUE(r.test());
	EXPECT_TRUE(r.suspects().empty());
	EXPECT_NE(r.audio(), d.truth(from, to));
}

TEST(Rip, WhatOtherRipsProvedIsNotReadAgain) {
	fake::RipDrive d(fake::make_disc({300, 400}));
	const auto [from, to] = frames_of(d, 0);
	SecureReader r(d, traits_of(d), from, to);
	ASSERT_TRUE(r.copy());
	const int64_t before = r.reads();
	// Proved all but the first five sectors (AccurateRip leaves those out of track 1).
	ASSERT_TRUE(r.test(from + 5 * 588, to));
	EXPECT_LE(r.reads() - before, 1);
	EXPECT_TRUE(r.tested());
}

TEST(Rip, WhatTheDriveDoesIsFoundOut) {
	fake::RipDrive d(fake::make_disc({1500, 1500, 1500}));
	d.gives_c2 = true;
	d.reads_past_end = true;
	d.cache = 600;
	DriveTraits t;
	examine_drive(d, t);
	EXPECT_TRUE(t.c2);
	EXPECT_FALSE(t.before_zero);
	EXPECT_TRUE(t.past_end);
	EXPECT_TRUE(t.caches);
	EXPECT_GE(t.cache_sectors, 600 - 32);
}

TEST(Rip, ThePausesBeforeTheTracksAreFoundBySubChannel) {
	for (int shift : {0, 2, -3}) {
		fake::RipDrive d(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
		d.q_shift = shift;
		bool found = false;
		const std::vector<int32_t> p = find_pauses(d, &found);
		EXPECT_TRUE(found);
		EXPECT_EQ(p, (std::vector<int32_t>{-150, 300, 610, 899})) << "shift " << shift;
	}
	// Music hidden before track 1 is its pause from LSN 0.
	fake::RipDrive hidden(fake::make_disc({300, 400}, {}, 500));
	EXPECT_EQ(find_pauses(hidden), (std::vector<int32_t>{0, 800}));
}

// Seen on a real drive: from the track whose table of contents says "copy permitted" on, it put
// that into the control bits of every Q, while the check is the disc's (with none). And a scratch
// across the sub-channel spoils the Q of a sector at every read.
TEST(Rip, TheSubChannelOfADriveThatPutsInAControlOfItsOwn) {
	fake::RipDrive d(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
	d.own_control = 2;
	d.own_control_from = 2;
	bool found = false;
	EXPECT_EQ(find_pauses(d, &found), (std::vector<int32_t>{-150, 300, 610, 899}));
	EXPECT_TRUE(found);
	uint8_t q[12];
	ASSERT_TRUE(d.read_q(650, q));
	EXPECT_EQ(q[0], 0x21);
	EXPECT_TRUE(parse_subq(q).ok);
	EXPECT_EQ(parse_subq(q).control, 0) << "the disc's, as its check says";
}

TEST(Rip, AScratchAcrossTheSubChannelCostsOnlyItsTracksPause) {
	// Where the search for a pause meets a spoilt Q, a neighbour's does.
	fake::RipDrive near(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
	near.q_spoilt = {500, 600, 650, 625};
	std::vector<int> unknown;
	bool found = false;
	EXPECT_EQ(find_pauses(near, &found, &unknown), (std::vector<int32_t>{-150, 300, 610, 899}));
	EXPECT_TRUE(found);
	EXPECT_TRUE(unknown.empty());
	// The sector before a track spoilt: one of those before it tells.
	fake::RipDrive at(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
	at.q_spoilt = {699};
	unknown.clear();
	EXPECT_EQ(find_pauses(at, &found, &unknown), (std::vector<int32_t>{-150, 300, 610, 899}));
	EXPECT_TRUE(found);
	EXPECT_TRUE(unknown.empty());
	// All of them spoilt: that track's pause is not known, the others are.
	fake::RipDrive wide(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
	wide.q_spoilt = {699, 698, 697, 696};
	unknown.clear();
	EXPECT_EQ(find_pauses(wide, &found, &unknown), (std::vector<int32_t>{-150, 300, 700, 899}));
	EXPECT_TRUE(found);
	EXPECT_EQ(unknown, std::vector<int>{3});
}

// The first byte of a Q garbled, the kind of Q in it too, while the rest and its check are the
// disc's (seen at one place of a scratched disc: 0x21 at one read, 0x39 at the next). And a Q of
// another kind whose check agrees is never taken for a position.
TEST(Rip, AQWhoseFirstByteIsGarbledIsReadByItsCheck) {
	uint8_t q[12] = {0x01, 0x05, 0x01, 0x03, 0x38, 0x14, 0x00, 0x18, 0x40, 0x29, 0x85, 0xf0};
	EXPECT_TRUE(parse_subq(q).ok);
	for (uint8_t first : {0x21, 0x39, 0x03, 0xf7}) {
		q[0] = first;
		const SubQ s = parse_subq(q);
		EXPECT_TRUE(s.ok) << (int)first;
		EXPECT_EQ(s.track, 5);
		EXPECT_EQ(s.control, 0);
	}
	q[10] = 0x85;
	q[11] = 0xf1;
	EXPECT_FALSE(parse_subq(q).ok);
	// The catalogue number's Q, as a drive gave it at one place: its check agrees as it came.
	const uint8_t mcn[12] = {0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0x24, 0x45, 0x93};
	EXPECT_FALSE(parse_subq(mcn).ok);
}

namespace {

// The checksums as the sources write them, one sample at a time, to check ours against.
AccurateRipCrc plain_accuraterip(const std::vector<uint8_t>& s, bool first, bool last) {
	const uint32_t n = (uint32_t)(s.size() / 4);
	const uint32_t from = first ? 5 * 588 : 0, to = last ? n - 5 * 588 : n;
	uint32_t lo = 0, hi = 0;
	for (uint32_t i = 0; i < n; ++i) {
		const uint32_t mul = i + 1;
		if (mul < from || mul > to) continue;
		const uint32_t word = (uint32_t)s[i * 4] | (uint32_t)s[i * 4 + 1] << 8 | (uint32_t)s[i * 4 + 2] << 16 | (uint32_t)s[i * 4 + 3] << 24;
		const uint64_t product = (uint64_t)word * mul;
		lo += (uint32_t)product;
		hi += (uint32_t)(product >> 32);
	}
	return {lo, lo + hi};
}

CdToc toc_of(std::vector<int32_t> starts, int32_t leadout, int data_at = -1) {
	CdToc t;
	for (size_t i = 0; i < starts.size(); ++i) t.tracks.push_back({(int)i + 1, starts[i], (int)i != data_at, false});
	t.leadout = leadout;
	return t;
}

void put32(std::string& s, uint32_t v) {
	for (int i = 0; i < 4; ++i) s += (char)(v >> (8 * i));
}

}  // namespace

TEST(AccurateRip, TheDiscIsNamedAsEacNamesIt) {
	// whipper's test of a disc with a data session, "verified against EAC's, using wireshark".
	const CdToc toc = toc_of({0, 15537, 31691, 50866, 66466, 81202, 99409, 115920, 133093, 149847, 161560, 177682, 207106}, 210385, 12);
	const AccurateRipId id = accuraterip_id(toc);
	EXPECT_EQ(id.text(), "012-0013bd5a-00b8d489-c60af50d");
	EXPECT_EQ(id.url(), "http://www.accuraterip.com/accuraterip/a/5/d/dBAR-012-0013bd5a-00b8d489-c60af50d.bin");
}

TEST(AccurateRip, BothChecksumsAsTheSourcesWorkThemOut) {
	fake::RipDrive d(fake::make_disc({40}, {}, 0, 3));
	const std::vector<uint8_t> s = d.truth(0, 40 * 588);
	for (bool first : {false, true})
		for (bool last : {false, true}) {
			const AccurateRipCrc want = plain_accuraterip(s, first, last);
			const AccurateRipCrc got = accuraterip_crc(s.data(), (int64_t)s.size() / 4, first, last);
			EXPECT_EQ(got.v1, want.v1);
			EXPECT_EQ(got.v2, want.v2);
			EXPECT_NE(got.v1, got.v2);
			// In pieces of any size.
			AccurateRipSum sum((int64_t)s.size() / 4, first, last);
			for (size_t at = 0; at < s.size() / 4;) {
				const size_t n = std::min<size_t>(s.size() / 4 - at, 1 + at % 977);
				sum.add(s.data() + at * 4, n);
				at += n;
			}
			EXPECT_EQ(sum.crc().v1, want.v1);
			EXPECT_EQ(sum.crc().v2, want.v2);
		}
}

TEST(AccurateRip, TheDatabasesAnswerIsReadPressingByPressing) {
	const CdToc toc = toc_of({0, 1000}, 3000);
	const AccurateRipId id = accuraterip_id(toc);
	std::string bin;
	auto chunk = [&](uint32_t id1, std::vector<std::array<uint32_t, 3>> tracks) {
		bin += (char)tracks.size();
		put32(bin, id1);
		put32(bin, id.id2);
		put32(bin, id.cddb);
		for (const auto& t : tracks) {
			bin += (char)t[0];
			put32(bin, t[1]);
			put32(bin, t[2]);
		}
	};
	chunk(id.id1, {{{12, 0x11111111, 0xaaaa}}, {{20, 0x22222222, 0xbbbb}}});
	chunk(id.id1 + 1, {{{5, 0x33333333, 0}}, {{5, 0x44444444, 0}}});      // another disc's
	chunk(id.id1, {{{7, 0x55555555, 0}}, {{7, 0x22222222, 0}}});
	const std::vector<AccurateRipPressing> p = parse_accuraterip(bin, id);
	ASSERT_EQ(p.size(), 2u);
	EXPECT_EQ(p[0][1].crc, 0x22222222u);
	EXPECT_EQ(p[0][0].crc450, 0xaaaau);
	AccurateRipMatch m = accuraterip_match(p, 1, {0x22222222, 0x99999999});
	EXPECT_TRUE(m.accurate());
	EXPECT_EQ(m.confidence, 27);
	EXPECT_EQ(m.total, 27);
	EXPECT_FALSE(m.v2);
	m = accuraterip_match(p, 0, {0x12345678, 0x55555555});
	EXPECT_EQ(m.confidence, 7);
	EXPECT_EQ(m.total, 19);
	EXPECT_TRUE(m.v2);
	EXPECT_FALSE(accuraterip_match(p, 0, {1, 2}).accurate());
	// Cut short, or nothing of the kind: nothing.
	EXPECT_EQ(parse_accuraterip(bin.substr(0, 20), id).size(), 0u);
	EXPECT_TRUE(parse_accuraterip("<html>404</html>", id).empty());
}

TEST(AccurateRip, TheDrivesOffsetIsFoundFromTheDisc) {
	for (int offset : {6, 667, -1164, 102}) {
		fake::RipDrive d(fake::make_disc({1200, 800, 600, 900}, {}, 0, 5));
		d.offset = offset;
		d.reads_before_zero = d.reads_past_end = true;
		const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
		// The database's entries, from the disc's own samples.
		AccurateRipPressing pressing;
		for (const CdAudioTrack& t : tracks) {
			const int64_t at = ((int64_t)t.start + 450) * 588;
			pressing.push_back({3, 0, accuraterip_crc450(d.truth(at, at + 588).data())});
		}
		// What the drive gives around sector 450 of each track, no offset made good.
		const int reach = 2940;
		std::vector<std::vector<uint8_t>> around;
		DriveTraits raw;
		raw.before_zero = raw.past_end = true;
		for (const CdAudioTrack& t : tracks) {
			const int64_t at = ((int64_t)t.start + 450) * 588;
			SecureReader r(d, raw, at - reach, at + 588 + reach);
			ASSERT_TRUE(r.copy());
			around.push_back(r.audio());
		}
		const std::vector<AccurateRipOffset> found = accuraterip_offsets({pressing}, around, reach);
		ASSERT_EQ(found.size(), 1u) << offset;
		EXPECT_EQ(found[0].offset, offset);
		EXPECT_EQ(found[0].tracks, 4);
		EXPECT_EQ(found[0].confidence, 12);
		// Pressings 30 samples on and 664 before it: found as often, the one most rips came to first.
		AccurateRipPressing later, earlier;
		for (const CdAudioTrack& t : tracks) {
			const int64_t at = ((int64_t)t.start + 450) * 588;
			later.push_back({9, 0, accuraterip_crc450(d.truth(at + 30, at + 30 + 588).data())});
			earlier.push_back({1, 0, accuraterip_crc450(d.truth(at - 664, at - 664 + 588).data())});
		}
		const std::vector<AccurateRipOffset> all = accuraterip_offsets({earlier, pressing, later}, around, reach);
		ASSERT_EQ(all.size(), 3u) << offset;
		EXPECT_EQ(all[0].offset, offset + 30);
		EXPECT_EQ(all[1].offset, offset);
		EXPECT_EQ(all[2].offset, offset - 664);
	}
}

TEST(Ctdb, TheDiscIsAskedForByItsTable) {
	const CdToc toc = toc_of({0, 11413, 25024, 45713}, 55220);
	EXPECT_EQ(ctdb_toc(toc), "0:11413:25024:45713:55220");
	EXPECT_EQ(ctdb_lookup_url(toc), "http://db.cuetools.net/lookup2.php?version=3&ctdb=1&fuzzy=1&metadata=none&toc=0:11413:25024:45713:55220");
	EXPECT_EQ(ctdb_toc(toc_of({0, 15537, 207106}, 210385, 2)), "0:15537:-207106:210385");
}

TEST(Ctdb, TheAnswerIsRead) {
	// The shape of a real answer (the database's own example of a public table of contents).
	const std::string xml =
	    R"(<?xml version="1.0" encoding="UTF-8"?>
<ctdb xmlns="http://db.cuetools.net/ns/mmd-1.0#" xmlns:ext="http://db.cuetools.net/ns/ext-1.0#">
 <entry confidence="8" crc32="e0a03be5" hasparity="http://p.cuetools.net/94933" id="94933" npar="8" stride="5880" syndrome="U5VQSKpJeu1+GUqT6KNUrw==" toc="0:11413:25024:45713:55220" trackcrcs="c6858467 bd788446 d479ac2e 193890d4" />
 <entry confidence="1" crc32="9b38421f" id="4700756" npar="16" stride="5880" syndrome="U5VQ" hasparity="/parity/4700756" toc="0:11413:25024:45713:55220" trackcrcs="1 2 zz 4" />
 <entry crc32="nonsense" confidence="3"/>
 <metadata />
</ctdb>)";
	const std::vector<CtdbEntry> e = parse_ctdb(xml);
	ASSERT_EQ(e.size(), 2u);
	EXPECT_EQ(e[0].confidence, 8);
	EXPECT_EQ(e[0].crc, 0xe0a03be5u);
	EXPECT_EQ(e[0].npar, 8);
	EXPECT_EQ(e[0].parity_url, "http://p.cuetools.net/94933");
	EXPECT_EQ(e[0].tracks, (std::vector<uint32_t>{0xc6858467, 0xbd788446, 0xd479ac2e, 0x193890d4}));
	EXPECT_EQ(e[1].parity_url, "http://db.cuetools.net/parity/4700756");
	EXPECT_TRUE(e[1].tracks.empty());
	EXPECT_EQ(ctdb_track_confidence(e, 2, 0xd479ac2e), 8);
	EXPECT_TRUE(parse_ctdb("Not Found").empty());
}

TEST(Ctdb, WhatTheChecksumsCover) {
	const uint8_t check[] = "123456789";
	EXPECT_EQ(crc32_of(check, 9), 0xcbf43926u);
	// Three tracks of 100, 50 and 77 sectors: 227 sectors, 133476 frames.
	fake::RipDrive d(fake::make_disc({100, 50, 77}));
	const CtdbSpan s = ctdb_span(d.toc());
	const int64_t n = 227 * 588;
	EXPECT_EQ(s.from, 5880);
	EXPECT_EQ(s.to, n - 5880 - n % 5880);
	EXPECT_EQ((s.to - s.from) % 5880, 0);
	EXPECT_EQ(s.strides, (s.to - s.from) / 5880);
	const std::vector<uint8_t> all = d.truth(0, n);
	CtdbSum sum(d.toc());
	for (int64_t at = 0; at < n; at += 1000) sum.add(at, all.data() + at * 4, (size_t)std::min<int64_t>(1000, n - at));
	EXPECT_EQ(sum.disc(), crc32_of(all.data() + s.from * 4, (size_t)(s.to - s.from) * 4));
	EXPECT_EQ(sum.track(0), crc32_of(all.data() + 5880 * 4, (size_t)(100 * 588 - 5880) * 4));
	EXPECT_EQ(sum.track(1), crc32_of(all.data() + 100 * 588 * 4, (size_t)(50 * 588) * 4));
	EXPECT_EQ(sum.track(2), crc32_of(all.data() + 150 * 588 * 4, (size_t)(s.to - 150 * 588) * 4));
}

namespace {

namespace fs = std::filesystem;

// The databases as they would answer for a disc: AccurateRip's file and the CUETools database's
// entry, made from the disc's own samples (as other drives read it).
struct Databases {
	std::string ar, ctdb, parity;
	int asked = 0;
};

std::string to_base64(const uint8_t* data, size_t n) {
	static const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	for (size_t i = 0; i < n; i += 3) {
		const uint32_t v = (uint32_t)data[i] << 16 | (i + 1 < n ? (uint32_t)data[i + 1] << 8 : 0) | (i + 2 < n ? data[i + 2] : 0);
		out += abc[v >> 18 & 63];
		out += abc[v >> 12 & 63];
		out += i + 1 < n ? abc[v >> 6 & 63] : '=';
		out += i + 2 < n ? abc[v & 63] : '=';
	}
	return out;
}

template <class Drive>
Databases databases_for(const Drive& d, bool ar = true, bool ctdb = true, int npar = 0) {
	Databases db;
	const CdToc& toc = d.toc();
	const AccurateRipId id = accuraterip_id(toc);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(toc);
	if (ar) {
		std::string v1chunk, v2chunk;
		for (std::string* c : {&v1chunk, &v2chunk}) {
			*c += (char)tracks.size();
			put32(*c, id.id1);
			put32(*c, id.id2);
			put32(*c, id.cddb);
		}
		for (size_t i = 0; i < tracks.size(); ++i) {
			const std::vector<uint8_t> s = d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588);
			const AccurateRipCrc crc = accuraterip_crc(s.data(), (int64_t)s.size() / 4, i == 0, i + 1 == tracks.size());
			const uint32_t at450 = s.size() >= 451 * 2352 ? accuraterip_crc450(s.data() + 450 * 2352) : 0;
			v1chunk += (char)9;
			put32(v1chunk, crc.v1);
			put32(v1chunk, at450);
			v2chunk += (char)4;
			put32(v2chunk, crc.v2);
			put32(v2chunk, 0);
		}
		db.ar = v1chunk + v2chunk;
	}
	if (ctdb) {
		CtdbSum sum(toc);
		const int64_t from = (int64_t)tracks.front().start * 588, to = (int64_t)tracks.back().end * 588;
		const std::vector<uint8_t> all = d.truth(from, to);
		sum.add(from, all.data(), all.size() / 4);
		char crc[16];
		std::snprintf(crc, sizeof crc, "%08x", sum.disc());
		std::string trackcrcs;
		for (size_t i = 0; i < tracks.size(); ++i) {
			char t[16];
			std::snprintf(t, sizeof t, "%s%08x", i ? " " : "", sum.track(i));
			trackcrcs += t;
		}
		std::string parity_attributes;
		if (npar > 0) {
			CtdbSyndromes syndromes(toc, npar);
			syndromes.add(from, all.data(), all.size() / 4);
			db.parity = syndromes.parity();
			std::vector<uint8_t> part0;
			for (int k = 0; k < npar; ++k) {
				part0.push_back((uint8_t)db.parity[(size_t)k * 23520]);
				part0.push_back((uint8_t)db.parity[(size_t)k * 23520 + 1]);
			}
			parity_attributes = " hasparity=\"/parity/1\" syndrome=\"" + to_base64(part0.data(), part0.size()) + "\"";
		}
		db.ctdb = "<ctdb><entry confidence=\"5\" crc32=\"" + std::string(crc) + "\" id=\"1\" npar=\"" + std::to_string(npar ? npar : 8) + "\" stride=\"5880\" toc=\"" +
		          ctdb_toc(toc) + "\" trackcrcs=\"" + trackcrcs + "\"" + parity_attributes + " /></ctdb>";
	}
	return db;
}

RipFetch fetch_from(Databases& db) {
	return [&db](const std::string& url, std::string& body, std::string& why) {
		++db.asked;
		const bool ar = url.find("accuraterip.com") != std::string::npos;
		body = url == "http://db.cuetools.net/parity/1" ? db.parity : ar ? db.ar : db.ctdb;
		if (body.empty()) {
			why = "404";
			return false;
		}
		return true;
	};
}

std::vector<uint8_t> decoded(const std::string& path) {
	TrackRef ref;
	ref.path = path;
	const std::unique_ptr<Source> source = open_source(ref);
	return test_files::read_all(*source);
}

std::string read_text(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	std::stringstream s;
	s << in.rdbuf();
	return s.str();
}

RipNames names_for(size_t tracks) {
	RipNames n;
	n.album = "Songs";
	n.album_artist = "Somebody";
	n.date = "1999";
	for (size_t i = 0; i < tracks; ++i) n.tracks.push_back({"Song " + std::to_string(i + 1), "", ""});
	return n;
}

std::string rip_folder(const std::string& name) {
	const fs::path f = test_files::temp_dir() / name;
	fs::remove_all(f);
	return f.generic_string();
}

}  // namespace

TEST(RipJob, ADiscOthersHaveRippedIsReadOnceAndProved) {
	fake::RipDisc disc = fake::make_disc({500, 300, 400}, {0, 75}, 0, 21);
	disc.isrc[1] = "GBAYE0000001";
	fake::RipDrive d(disc);
	d.offset = 6;
	d.reads_past_end = true;
	d.speed_now = 1411;   // left at 8x by whatever read it before
	d.speed_top = 4234;
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-proved");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(db.asked, 2);
	ASSERT_EQ(r.tracks.size(), 3u);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (size_t i = 0; i < 3; ++i) {
		const RipTrack& t = r.tracks[i];
		EXPECT_EQ(t.verdict, RipVerdict::Accurate) << i;
		EXPECT_TRUE(t.ar_match.accurate());
		EXPECT_EQ(t.ar_match.confidence, 13);
		EXPECT_EQ(t.ctdb_confidence, 5);
		EXPECT_EQ(decoded(t.file), d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << t.file;
	}
	EXPECT_EQ(r.ctdb.matched, 0);
	// Once, but for the ends no database covers and what empties the drive's memory before the first reading.
	EXPECT_LE(d.disc_sectors, 1200 + 200 + 4 * kNoneFlush);
	EXPECT_EQ(fs::path(r.tracks[0].file).filename().string(), "01 Song 1.flac");
	Tags tags;
	ASSERT_TRUE(read_tags(r.tracks[0].file, tags));
	EXPECT_EQ(tags.title, "Song 1");
	EXPECT_NE(std::find(tags.other.begin(), tags.other.end(), std::pair<std::string, std::string>("ENCODER", "Arietta " + arietta_release())), tags.other.end())
	    << "the file says that Arietta ripped it";
	EXPECT_EQ(r.folder, o.folder + "/Somebody/Songs");
	EXPECT_EQ(r.tracks[1].isrc, "GBAYE0000001");
	EXPECT_EQ(r.tracks[2].pause, 75);
	// The cue sheet: the pause before track 3 at the end of track 2's file.
	EXPECT_NE(r.cue.find("FILE \"02 Song 2.flac\" WAVE\n  TRACK 02 AUDIO\n    TITLE \"Song 2\"\n    ISRC GBAYE0000001\n    INDEX 01 00:00:00\n  TRACK 03 AUDIO\n    TITLE \"Song 3\"\n    INDEX 00 00:03:00\nFILE \"03 Song 3.flac\" WAVE\n    INDEX 01 00:00:00\n"), std::string::npos) << r.cue;
	EXPECT_EQ(read_text(r.folder + "/Songs.cue"), r.cue);
	EXPECT_EQ(read_text(r.folder + "/Songs.log"), r.log);
	EXPECT_NE(r.log.find("3 of 3 tracks accurate"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("No errors"), std::string::npos);
	// Every rip begins at the drive's highest speed, whatever it was left at.
	ASSERT_FALSE(d.speeds_set.empty());
	EXPECT_EQ(d.speeds_set.front(), 0);
	EXPECT_NE(r.log.find("Speed: set to the drive's highest for the rip: 24.0x (4234 kB/s), of at most 24.0x (4234 kB/s); it was at 8.0x (1411 kB/s)\n"), std::string::npos) << r.log;
}

namespace {

// AccurateRip's answer for a disc: a chunk for each pressing, {samples it lies on from the disc in the
// drive, how many rips}.
std::string accuraterip_with(const fake::RipDrive& d, const std::vector<std::pair<int, int>>& pressings) {
	std::string out;
	const AccurateRipId id = accuraterip_id(d.toc());
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (const auto& [shift, rips] : pressings) {
		out += (char)tracks.size();
		put32(out, id.id1);
		put32(out, id.id2);
		put32(out, id.cddb);
		for (size_t i = 0; i < tracks.size(); ++i) {
			const std::vector<uint8_t> s = d.truth((int64_t)tracks[i].start * 588 + shift, (int64_t)tracks[i].end * 588 + shift);
			out += (char)rips;
			put32(out, accuraterip_crc(s.data(), (int64_t)s.size() / 4, i == 0, i + 1 == tracks.size()).v2);
			put32(out, accuraterip_crc450(s.data() + 450 * 2352));
		}
	}
	return out;
}

// AccurateRip's list of drives with one record.
std::string drive_list(int offset, const std::string& name, int rips) {
	std::string r(69, '\0');
	r[0] = (char)(offset & 0xff);
	r[1] = (char)(offset >> 8 & 0xff);
	std::copy(name.begin(), name.end(), r.begin() + 2);
	r[35] = (char)rips;
	return r;
}

// The drive of the tests below: its offset is +6, or what `offset` says.
fake::RipDrive drive_with(const std::vector<int>& sectors, unsigned seed, int offset = 6) {
	fake::RipDrive d(fake::make_disc(sectors, {}, 0, seed));
	d.offset = offset;
	d.reads_before_zero = d.reads_past_end = true;
	return d;
}

// Rips a disc as the app and the command line do: the drive as it was kept or as it is found out now,
// the rip, the drive kept again. `list`: the drive list ("" where it cannot be had).
RipReport rip_as_the_app_does(fake::RipDrive& d, const std::string& memory, const std::string& list, const std::vector<std::pair<int, int>>& pressings, int* lists = nullptr) {
	const std::string ar = pressings.empty() ? "" : accuraterip_with(d, pressings);
	const RipFetch fetch = [&](const std::string& url, std::string& body, std::string& why) {
		if (lists && url == kDriveOffsetsUrl) ++*lists;
		body = url == kDriveOffsetsUrl ? list : url.find("accuraterip.com") != std::string::npos ? ar : "";
		why = "404";
		return !body.empty();
	};
	const DriveTraits t = prepare_drive(d, memory, fetch);
	RipOptions o;
	o.folder = rip_folder("rip-pressings");
	o.as = EncodeAs::Wav;
	o.fetch = fetch;
	RipReport r = rip_disc(d, t, names_for(d.toc().tracks.size()), o);
	EXPECT_TRUE(r.ok) << r.problem;
	remember_drive(memory, d.identity(), r.traits);
	return r;
}

std::string no_drives_yet() {
	const std::string memory = (test_files::temp_dir() / "pressings-drives.txt").generic_string();
	fs::remove(memory);
	return memory;
}

bool all_accurate(const RipReport& r) {
	return std::all_of(r.tracks.begin(), r.tracks.end(), [](const RipTrack& t) { return t.verdict == RipVerdict::Accurate; });
}

const std::string kListed = "TEST - FAKE DRIVE", kUnlisted = "OTHER - DRIVE";

}  // namespace

namespace {

// Four songs, behind a data track of `data` sectors where that is not 0 (a game of the 1990s), or
// before one (an enhanced CD: the data in a session of its own).
fake::RipDisc songs_and_data(int before, int behind = 0) {
	std::vector<int> sectors{900, 800, 700, 1000};
	if (before > 0) sectors.insert(sectors.begin(), before);
	if (behind > 0) {
		sectors.back() += kCdSessionGap;
		sectors.push_back(behind);
	}
	fake::RipDisc disc = fake::make_disc(sectors, {}, 0, 31);
	if (before > 0) disc.toc.tracks.front().audio = false;
	if (behind > 0) disc.toc.tracks.back().audio = false;
	return disc;
}

}  // namespace

// A CD whose first track is data (many games: the music from track 2 on) has no music hidden before
// its first song. Until 2026-12-24 the data track was taken for that: a drive refuses it as audio, so
// every one of its sectors was asked for again and again, for 20 minutes and more, and then the listener was
// told that hidden music may be missing; and a drive that hands it out gave a file of noise.
TEST(RipJob, ADataTrackBeforeTheMusicIsNoHiddenMusic) {
	double alone = 0;
	for (const int data : {0, 5000})
		for (const bool refuses : {true, false}) {
			SCOPED_TRACE(std::to_string(data) + " sectors of data, " + (refuses ? "refused as audio" : "handed out as audio"));
			fake::RipDrive d(songs_and_data(data));
			d.reads_past_end = true;
			d.cache = 400;
			d.gives_c2 = true;
			int below = 0;
			d.refuses = [&](const ReadWay&, int, bool, bool) {
				if (d.asked_at >= data) return false;
				++below;
				return refuses;
			};
			d.faults[data + 1000] = {fake::Fault::Flaky, 0.9};   // (one sector to be settled)
			RipOptions o;
			o.folder = rip_folder("rip-data-first");
			o.as = EncodeAs::Wav;
			const DriveTraits t = prepare_drive(d, "", {});
			EXPECT_TRUE(t.caches);
			EXPECT_GE(t.cache_sectors, 200) << "measured in the music";
			const RipReport r = rip_disc(d, t, names_for(4), o);
			ASSERT_TRUE(r.ok) << r.problem;
			if (data == 0) alone = d.clock();
			EXPECT_LE(below, 1) << "commands for sectors before the first song (one looks whether the drive reads before sector 0)";
			EXPECT_LT(d.clock(), alone * 1.3 + 1);
			ASSERT_EQ(r.tracks.size(), 4u);
			EXPECT_EQ(r.tracks.front().number, data > 0 ? 2 : 1);
			EXPECT_EQ(r.pregap_unread, 0);
			EXPECT_EQ(r.log.find("before track 1"), std::string::npos) << r.log;
			EXPECT_EQ(r.log.find("Pause before it"), std::string::npos) << r.log;
			EXPECT_EQ(r.cue.find("INDEX 00"), std::string::npos) << r.cue;
			for (const RipTrack& tr : r.tracks) EXPECT_TRUE(decoded(tr.file) == d.truth((int64_t)tr.start * 588, (int64_t)tr.end * 588)) << "track " << tr.number;
		}
}

// What a drive refuses beside a data track says nothing of the discs after it. (Offset -600: the first
// 600 samples of a disc come from before its sector 0, and at +600 the last from behind its end.) Asked
// again in the way the drive is read by: one that knows READ CD-DA alone refuses every other.
TEST(RipDrives, WhatIsRefusedBesideDataIsAskedAgainOnAnotherDisc) {
	for (const bool cdda_alone : {false, true})
		for (const bool behind : {false, true}) {
			SCOPED_TRACE(std::string(behind ? "data behind the music" : "data before the music") + (cdda_alone ? ", READ CD refused" : ""));
			const std::string memory = no_drives_yet();
			const auto with = [&](fake::RipDrive& d) {
				d.offset = behind ? 600 : -600;
				d.reads_before_zero = d.reads_past_end = true;
			};
			const auto unknown = [&](const ReadWay& way) { return cdda_alone && way.by == ReadWay::By::ReadCd; };
			fake::RipDrive mixed(behind ? songs_and_data(0, 3000) : songs_and_data(3000));
			with(mixed);
			const int32_t end = cd_audio_tracks(mixed.toc()).back().end;
			mixed.refuses = [&](const ReadWay& way, int, bool, bool) { return unknown(way) || (behind ? mixed.asked_at >= end : mixed.asked_at < 3000); };
			const DriveTraits found = prepare_drive(mixed, memory, {});
			EXPECT_EQ(found.way.by == ReadWay::By::ReadCd, !cdda_alone);
			EXPECT_EQ(found.before_zero, behind);
			EXPECT_EQ(found.past_end, !behind);
			remember_drive(memory, mixed.identity(), found);
			for (int disc = 0; disc < 2; ++disc) {
				SCOPED_TRACE("disc " + std::to_string(disc + 1) + " after it");
				fake::RipDrive d(fake::make_disc({1200, 900}, {}, 0, 12));
				with(d);
				d.refuses = [&](const ReadWay& way, int, bool, bool) { return unknown(way); };
				DriveTraits t = prepare_drive(d, memory, {});
				EXPECT_TRUE(t.before_zero);
				EXPECT_TRUE(t.past_end);
				t.offset = d.offset;
				t.offset_known = true;
				RipOptions o;
				o.folder = rip_folder("rip-after-data");
				o.as = EncodeAs::Wav;
				const RipReport r = rip_disc(d, t, names_for(2), o);
				ASSERT_TRUE(r.ok) << r.problem;
				EXPECT_TRUE(decoded(r.tracks[0].file) == d.truth(0, 1200 * 588));
				EXPECT_TRUE(decoded(r.tracks[1].file) == d.truth(1200 * 588, 2100 * 588));
				DriveTraits kept = r.traits;
				kept.offset_known = false;
				remember_drive(memory, d.identity(), kept);
			}
			// What a disc of music alone says is kept: asked no more.
			fake::RipDrive no(fake::make_disc({1200, 900}, {}, 0, 12));
			const std::string other = no_drives_yet();
			remember_drive(other, no.identity(), prepare_drive(no, other, {}));
			const int64_t asked = no.commands;
			const DriveTraits again = prepare_drive(no, other, {});
			EXPECT_FALSE(again.before_zero);
			EXPECT_FALSE(again.past_end);
			EXPECT_EQ(no.commands, asked);
		}
}

// A disc that AccurateRip has as several pressings says as many offsets, each of them in every one of
// its tracks, and none of them is the drive's by that alone. Until 2026-12-24 the lowest was taken and
// kept as the drive's for good, against the drive list too: every disc ripped after it lay hundreds of
// samples off and matched nothing.
TEST(RipJob, AnotherPressingDoesNotGiveTheDriveItsOffset) {
	const std::vector<std::vector<std::pair<int, int>>> firsts = {
		{{0, 200}, {-664, 2}},              // the disc's own pressing, and one that lies earlier
		{{-12, 3}, {0, 200}, {30, 90}},
		{{0, 200}, {30, 90}},
		{{0, 200}},
		{{-664, 50}},                       // another pressing alone
		{{-664, 50}, {-12, 7}},
	};
	for (size_t k = 0; k < firsts.size(); ++k)
		for (const bool listed : {true, false}) {
			SCOPED_TRACE((listed ? "listed, first disc " : "not listed, first disc ") + std::to_string(k));
			const std::string memory = no_drives_yet(), list = drive_list(listed ? 6 : 30, listed ? kListed : kUnlisted, 90);
			fake::RipDrive first = drive_with({700, 600, 800}, 50 + (unsigned)k);
			const RipReport a = rip_as_the_app_does(first, memory, list, firsts[k]);
			const bool own = std::any_of(firsts[k].begin(), firsts[k].end(), [](const auto& p) { return p.first == 0; });
			if (listed || own) EXPECT_EQ(a.traits.offset, 6) << a.traits.offset_from;
			if (own) EXPECT_TRUE(all_accurate(a));
			EXPECT_TRUE(!a.traits.offset_known || a.traits.offset == 6) << a.traits.offset_from;
			// The next disc is in the database as it is.
			fake::RipDrive second = drive_with({650, 800, 700, 500}, 70 + (unsigned)k);
			const RipReport b = rip_as_the_app_does(second, memory, list, {{0, 150}});
			EXPECT_EQ(b.traits.offset, 6) << b.traits.offset_from;
			EXPECT_TRUE(all_accurate(b)) << b.log;
			const std::vector<CdAudioTrack> tracks = cd_audio_tracks(second.toc());
			for (size_t i = 0; i < b.tracks.size(); ++i)
				EXPECT_TRUE(decoded(b.tracks[i].file) == second.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << "track " << i + 1;
		}
}

// A drive list that is wrong is overruled by the second disc that says the same, and a drive that is in
// no list has the offset of its first disc for that disc and until another says otherwise.
TEST(RipJob, TheDrivesOffsetIsSettledByTheListOrByTwoDiscs) {
	const std::string memory = no_drives_yet(), wrong = drive_list(6, kListed, 3);
	fake::RipDrive one = drive_with({800, 600, 700}, 22, 667);
	RipReport r = rip_as_the_app_does(one, memory, wrong, {{0, 9}});
	EXPECT_EQ(r.traits.offset, 6);
	EXPECT_FALSE(r.traits.offset_known);
	EXPECT_NE(r.log.find("AccurateRip has this disc only as read at +667"), std::string::npos) << r.log;
	// The same disc again says nothing new.
	r = rip_as_the_app_does(one, memory, wrong, {{0, 9}});
	EXPECT_EQ(r.traits.offset, 6);
	EXPECT_FALSE(r.traits.offset_known);
	fake::RipDrive two = drive_with({700, 900}, 23, 667);
	r = rip_as_the_app_does(two, memory, wrong, {{0, 40}, {-664, 90}});
	EXPECT_EQ(r.traits.offset, 667);
	EXPECT_TRUE(r.traits.offset_known);
	EXPECT_EQ(r.traits.offset_from, "found on two discs by AccurateRip (2 tracks); the drive list says 6");
	EXPECT_TRUE(r.offset_said.empty());
	EXPECT_TRUE(all_accurate(r)) << r.log;
	fake::RipDrive three = drive_with({600, 900}, 24, 667);
	r = rip_as_the_app_does(three, memory, wrong, {{0, 9}, {-664, 90}});
	EXPECT_EQ(r.traits.offset, 667);
	EXPECT_TRUE(all_accurate(r)) << r.log;

	// Not listed: two pressings on the first disc and another two on the second leave one offset.
	const std::string again = no_drives_yet();
	r = rip_as_the_app_does(one, again, "", {{0, 9}, {30, 200}});
	EXPECT_EQ(r.traits.offset, 697);
	EXPECT_FALSE(r.traits.offset_known);
	EXPECT_TRUE(all_accurate(r)) << "as the pressing most rips are of";
	EXPECT_FALSE(r.offset_said.empty());
	fake::RipDrive nowhere = drive_with({600, 500}, 25, 667);
	r = rip_as_the_app_does(nowhere, again, "", {});
	EXPECT_EQ(r.traits.offset, 697) << "meanwhile";
	EXPECT_EQ(r.traits.offset_from, "found on an earlier disc by AccurateRip (3 tracks)");
	r = rip_as_the_app_does(two, again, "", {{0, 40}, {-664, 90}});
	EXPECT_EQ(r.traits.offset, 667);
	EXPECT_TRUE(r.traits.offset_known);
	EXPECT_EQ(r.traits.offset_from, "found on two discs by AccurateRip (2 tracks)");
}

// A drive that is in no list, and discs known only as other pressings between those that are known as they
// are: the two discs that say the same settle it, whatever came between them. Before, the last disc alone was
// remembered, and the offset that came up again and again was never settled.
TEST(RipJob, OtherPressingsBetweenThemDoNotHideTheOffsetTwoDiscsShare) {
	using Pressings = std::vector<std::pair<int, int>>;
	struct Run {
		std::vector<Pressings> discs;
		std::vector<int> read_at;         // the drive's offset is +6
		size_t settled;                   // from which disc on
	};
	const Pressings own{{0, 50}};
	const std::vector<Run> runs = {
		{{own, {{-664, 50}}, own, {{30, 9}}, own, {{-12, 9}}, own}, {6, -658, 6, 6, 6, 6, 6}, 2},
		{{{{-664, 50}}, own, {{30, 9}}, {{-12, 9}}, own, own}, {-658, 6, 36, -6, 6, 6}, 4},
		// Two offsets both discs share: neither, until a third disc tells them apart. A disc in between that has none of the
		// two is read at the one the drive was read at.
		{{{{0, 9}, {-664, 50}}, {{-664, 60}, {0, 9}}, {{30, 9}}, own, {{30, 9}}}, {-658, -658, -658, 6, 6}, 3},
	};
	for (size_t k = 0; k < runs.size(); ++k) {
		const std::string memory = no_drives_yet();
		for (size_t i = 0; i < runs[k].discs.size(); ++i) {
			SCOPED_TRACE("run " + std::to_string(k) + ", disc " + std::to_string(i + 1));
			fake::RipDrive d = drive_with({700, 600 + (int)i * 10, 800}, 200 + (unsigned)(k * 10 + i));
			const RipReport r = rip_as_the_app_does(d, memory, drive_list(30, kUnlisted, 90), runs[k].discs[i]);
			EXPECT_EQ(r.traits.offset, runs[k].read_at[i]) << r.log;
			EXPECT_EQ(r.traits.offset_known, i >= runs[k].settled) << r.traits.offset_from;
			EXPECT_EQ(r.offset_said.empty(), i >= runs[k].settled) << r.offset_said;
			// (The wrong one is said to be no more than this disc's.)
			if (i == 2 && k == 2) EXPECT_NE(r.log.find("AccurateRip has this disc only as read at +36: most likely another pressing of it, so the offset earlier discs were found at is kept"), std::string::npos) << r.log;
		}
	}
}

// The drive list is asked for as long as a drive's offset is neither settled nor the list's: also for a drive that
// was first met without the databases, or that an Arietta before 2026-12-24 had kept what one disc said of. (Before,
// such a drive was "not in the list" for good, and read at whatever pressing a disc was known as.)
TEST(RipDrives, TheDriveListIsAskedForUntilTheOffsetIsSettled) {
	for (const bool offline : {true, false}) {
		SCOPED_TRACE(offline ? "first rip without the databases" : "kept by an older Arietta");
		const std::string memory = no_drives_yet(), list = drive_list(6, kListed, 90);
		int lists = 0;
		if (offline) {
			fake::RipDrive first = drive_with({700, 600, 800}, 50);
			RipOptions o;
			o.folder = rip_folder("rip-offline");
			o.as = EncodeAs::Wav;
			const RipReport r = rip_disc(first, prepare_drive(first, memory, {}), names_for(3), o);
			ASSERT_TRUE(r.ok) << r.problem;
			remember_drive(memory, first.identity(), r.traits);
		} else {
			std::ofstream(memory, std::ios::binary) << "test|fake drive|1.0\t-658\t1\tfound on an earlier disc by AccurateRip (4 tracks)\t0\t0\t0\t1\t1\t0\t0\t16\t0\t1\t667\tREAD CD: 66.7x\t0\n";
		}
		// No answer from the list: the best of what is known, and asked again the next time.
		fake::RipDrive one = drive_with({650, 800, 700, 500}, 70);
		RipReport r = rip_as_the_app_does(one, memory, "", {{-664, 50}}, &lists);
		EXPECT_EQ(lists, 1);
		EXPECT_FALSE(r.traits.offset_known);
		EXPECT_EQ(r.traits.offset, -658);
		// A disc AccurateRip has as other pressings alone is read at the list's.
		fake::RipDrive two = drive_with({660, 800, 700, 500}, 71);
		r = rip_as_the_app_does(two, memory, list, {{30, 200}, {-12, 9}}, &lists);
		EXPECT_EQ(lists, 2);
		EXPECT_EQ(r.traits.offset, 6) << r.traits.offset_from;
		EXPECT_FALSE(r.traits.offset_known);
		EXPECT_EQ(r.traits.offset_from, "AccurateRip's drive list (90 rips)");
		ASSERT_EQ(r.traits.met.size(), 2u) << "what the disc before showed is kept";
		EXPECT_EQ(r.traits.met[0].offsets, std::vector<int>{-658});
		// Known from the list: not asked for again. And settled by a disc that is known as it is.
		fake::RipDrive three = drive_with({670, 800, 700, 500}, 72);
		r = rip_as_the_app_does(three, memory, list, {{30, 200}, {0, 40}}, &lists);
		EXPECT_EQ(lists, 2);
		EXPECT_EQ(r.traits.offset, 6);
		EXPECT_TRUE(r.traits.offset_known);
		EXPECT_TRUE(all_accurate(r)) << r.log;
	}
}

// What an Arietta before 2026-12-24 kept of a drive: an offset one disc had given it against the drive
// list goes back to the list's, one that no list bears out is looked for again, and what the list or
// the listener said stays.
TEST(RipDrives, AnOffsetOneDiscHadGivenIsLookedForAgain) {
	const std::string memory = no_drives_yet();
	const DriveIdentity who{"TEST", "FAKE DRIVE", "1.0"};
	const auto kept = [&](const std::string& offset, const std::string& known, const std::string& from) {
		std::ofstream(memory, std::ios::binary | std::ios::trunc) << "test|fake drive|1.0\t" + offset + "\t" + known + "\t" + from + "\t1\t64\t1\t0\t1\t0\t294\t16\t0\t1\t171\t-\t0\n";
		DriveTraits t;
		EXPECT_TRUE(recall_drive(memory, who, t));
		return t;
	};
	DriveTraits t = kept("-658", "1", "found on an earlier disc by AccurateRip (4 tracks); the drive list says 6");
	EXPECT_EQ(t.offset, 6);
	EXPECT_FALSE(t.offset_known);
	EXPECT_TRUE(t.offset_listed);
	EXPECT_EQ(t.offset_from, "AccurateRip's drive list");
	t = kept("-658", "1", "found on this disc by AccurateRip (4 tracks)");
	EXPECT_EQ(t.offset, -658);
	EXPECT_FALSE(t.offset_known);
	EXPECT_FALSE(t.offset_listed);
	t = kept("6", "0", "AccurateRip's drive list (90 rips)");
	EXPECT_TRUE(t.offset_listed);
	EXPECT_FALSE(t.offset_known);
	for (const char* sure : {"found on an earlier disc by AccurateRip (4 tracks); the drive list says the same", "given", "found on two discs by AccurateRip (3 tracks); the drive list says 6"}) {
		t = kept("102", "1", sure);
		EXPECT_EQ(t.offset, 102) << sure;
		EXPECT_TRUE(t.offset_known) << sure;
		EXPECT_FALSE(t.offset_listed) << sure;
	}
	// What a disc may have shown is kept until it is settled, with the way and without.
	for (const bool tried : {true, false}) {
		DriveTraits u;
		u.examined = true;
		u.tried = tried;
		u.tried_words = "READ CD: 17.1x";
		u.offset = 6;
		u.offset_from = "AccurateRip's drive list (90 rips)";
		u.met = {{"003-00001770-00004e21-12002803", {-658, 36}}, {"012-00001771-00004e22-9a0c280c", {6}}};
		remember_drive(memory, who, u);
		ASSERT_TRUE(recall_drive(memory, who, t));
		EXPECT_EQ(t.tried, tried);
		EXPECT_EQ(t.met, u.met);
		u.offset_known = true;
		remember_drive(memory, who, u);
		ASSERT_TRUE(recall_drive(memory, who, t));
		EXPECT_TRUE(t.met.empty());
	}
}

TEST(RipJob, ADiscNobodyHasRippedIsReadTwiceAndMended) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 23));
	d.faults[350] = {fake::Fault::Flaky, 0.5, false};
	d.faults[600] = {fake::Fault::Flaky, 0.5, false};
	Databases db;                      // nothing
	RipOptions o;
	o.folder = rip_folder("rip-unknown");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.ar_said, "not in the database");
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (size_t i = 0; i < 2; ++i) {
		EXPECT_EQ(r.tracks[i].verdict, RipVerdict::Agreed);
		EXPECT_TRUE(r.tracks[i].tested);
		EXPECT_EQ(decoded(r.tracks[i].file), d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588));
	}
	EXPECT_NE(r.log.find("0 of 2 tracks accurate, 2 read twice alike"), std::string::npos) << r.log;
	// How long it took, for comparing with other rippers: each track, and each stage. The drive
	// keeps a clock of its own, so the time is the drive's work and nothing else.
	EXPECT_NE(r.log.find("\nSystem: "), std::string::npos) << r.log;
	for (const RipTrack& t : r.tracks) EXPECT_GT(t.seconds, 0);
	EXPECT_NE(r.log.find("  Read in 0:"), std::string::npos) << r.log;
	EXPECT_GT(r.seconds[(size_t)RipStage::Reading], 0);
	EXPECT_GT(r.seconds[(size_t)RipStage::ReadingAgain], 0);
	double stages = 0;
	for (double s : r.seconds) stages += s;
	EXPECT_NEAR(stages, r.seconds_in_all, 1e-6);
	EXPECT_NE(r.log.find("  Time: "), std::string::npos) << r.log;
}

// Read once where the listener chose so, for a damaged disc the drive reads slowly: a track no
// database proves is not read a second time; what the drive flagged and the silence it gave in
// place of a scratch are read again, and the files are the disc's. Switched on while the rip runs:
// from the next track on, and the log says from which. The time left is said as it goes.
TEST(RipJob, ADamagedDiscReadOnce) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 23));
	d.gives_c2 = true;
	d.faults[350] = {fake::Fault::Flaky, 0.5, true};      // flagged when it comes wrongly
	fake::Fault mute{fake::Fault::Flaky, 0.0, true};
	mute.wrong_first = 1;
	mute.mute = 1.0;
	mute.mute_flagged = false;
	const std::map<int, int32_t> muted_in = {{1, 120}, {2, 520}, {3, 850}};   // from when its track is being read on
	Databases db;                      // nothing
	RipOptions o;
	o.folder = rip_folder("rip-once");
	o.fetch = fetch_from(db);
	int once_from = 2;                 // switched on during track 1
	int track_now = 0;
	o.read_once = [&] { return track_now >= once_from; };
	std::vector<double> left;
	double pace = 0;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o, [&](const RipProgress& p) {
		// (Begun with: a first piece of it is there. Before track 1 the drive's memory is emptied, by reading as well.)
		if (p.part > 0 && muted_in.count(p.track)) d.faults.emplace(muted_in.at(p.track), mute);
		track_now = p.track;
		if (p.seconds_left >= 0) left.push_back(p.seconds_left);
		if (p.pace > 0) pace = p.pace;
		return true;
	});
	ASSERT_TRUE(r.ok) << r.problem;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	ASSERT_EQ(r.tracks.size(), 3u);
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Agreed);
	EXPECT_TRUE(r.tracks[0].tested);
	for (size_t i = 1; i < 3; ++i) {
		EXPECT_EQ(r.tracks[i].verdict, RipVerdict::ReadOnce) << i;
		EXPECT_FALSE(r.tracks[i].tested) << i;
	}
	for (size_t i = 0; i < 3; ++i) EXPECT_EQ(decoded(r.tracks[i].file), d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << i;
	// The sum of what is in each file stands in the log, also of a track read once and then mended.
	for (const RipTrack& t : r.tracks) {
		char sum[16];
		std::snprintf(sum, sizeof sum, "%08X", t.test_crc);
		EXPECT_NE(r.log.find(sum), std::string::npos) << sum;
	}
	EXPECT_NE(r.tracks[1].test_crc, r.tracks[1].copy_crc);
	EXPECT_EQ(r.read_once_from, 2);
	EXPECT_EQ(r.seconds[(size_t)RipStage::ReadingAgain] > 0, true);
	EXPECT_NE(r.log.find("Read once, as chosen, from track 2 on"), std::string::npos) << r.log;
	// Each muted sector read again, its silence not counted.
	size_t muted = 0;
	for (size_t at = r.log.find("the drive gave silence for part of it, not counted"); at != std::string::npos; at = r.log.find("the drive gave silence for part of it, not counted", at + 1)) ++muted;
	EXPECT_GE(muted, 3u) << r.log;
	EXPECT_NE(r.log.find("0 of 3 tracks accurate, 1 read twice alike, 2 read once"), std::string::npos) << r.log;
	// What was said of the time left: known from the first pieces on, and none at the end.
	ASSERT_GT(left.size(), 3u);
	EXPECT_GT(left.front(), 0);
	EXPECT_LT(left.back(), left.front());
	EXPECT_GT(pace, 0);
}

// Whole rips on every drive with a known fault, from the first time it is seen: accurate, the
// damage found, the way and what was tried in the log; and known again at the next rip.
TEST(RipJob, EveryKnownDriveRipsADiscRightTheFirstTime) {
	int n = 0;
	for (const KnownDrive& known : known_drives()) {
		SCOPED_TRACE(known.name);
		fake::RipDrive d(fake::make_disc({1500, 1300, 900}, {0, 75}, 0, 21));
		d.gives_c2 = true;
		d.cache = 400;
		d.offset = 6;
		d.isrc_takes = 2;
		d.reads_past_end = true;
		Databases db = databases_for(d);
		known.make(d);
		d.faults[700] = d.faults[2100] = {.kind = fake::Fault::Flaky, .chance = 0.4, .flagged = false};
		RipOptions o;
		o.folder = rip_folder("rip-known-" + std::to_string(n));
		o.fetch = fetch_from(db);
		const std::string memory = o.folder + "/drives.txt";
		const DriveTraits t = arietta::prepare_drive(d, memory, o.fetch);
		const RipReport r = rip_disc(d, t, names_for(3), o);
		ASSERT_TRUE(r.ok) << r.problem;
		for (const RipTrack& track : r.tracks) EXPECT_EQ(track.verdict, RipVerdict::Accurate) << track.number << "\n" << r.log;
		const size_t said = r.log.find("Way of reading: " + known.way.words() + " (");
		ASSERT_NE(said, std::string::npos) << r.log;
		EXPECT_NE(r.log.substr(said, r.log.find('\n', said) - said).find(" times the music's pace when it was tried)"), std::string::npos) << r.log;
		EXPECT_NE(r.log.find("the tracks' codes (ISRC) 0:06"), std::string::npos) << r.log;
		EXPECT_EQ(r.log.find("asking the CUETools database 0:"), std::string::npos) << r.log;
		EXPECT_NE(r.log.find("Ways tried on this drive: "), std::string::npos) << r.log;
		EXPECT_LT(d.clock(), 180);
		arietta::remember_drive(memory, d.identity(), r.traits);
		bool again = false;
		EXPECT_EQ(arietta::prepare_drive(d, memory, o.fetch, nullptr, [&] { again = true; }).way, known.way) << read_text(memory);
		EXPECT_EQ(t.q, known.q) << t.tried_words;
		EXPECT_FALSE(again) << "tried a second time";
		++n;
	}
}

// The time left, from what a rip has taken so far.
TEST(RipJob, TheTimeLeft) {
	RipTiming t;
	t.sectors = 3000;
	EXPECT_EQ(rip_time_left(t), -1);
	// Halfway through the first reading of the first track (1000 sectors), at 10 sectors a second:
	// 2500 sectors to read once, and each as long again (no track is done with yet).
	t.copied = 500;
	t.copying = 50;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 250 + 300);
	t.once = true;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 250);
	t.once = false;
	// The first track done with: its second reading took 80 s and settling 20 s.
	t.copied = 1000;
	t.copying = 100;
	t.finished = 1000;
	t.again = 80;
	t.settling = 20;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 200 + 0.1 * 2000);
	// The second track read, 30 s into reading it again.
	t.copied = 2000;
	t.copying = 200;
	t.now_after = 30;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 100 + 0.1 * 2000 - 30);
	// Read once from now on: settling alone is left after a first reading.
	t.once = true;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 100 + 0.02 * 2000 - 30);
	// Never less than the first readings left.
	t.now_after = 500;
	EXPECT_DOUBLE_EQ(rip_time_left(t), 100);
	// A scratch on the first of twenty tracks: ten times as long over it as over its first reading. The others
	// are not taken to be like it; with half the disc like that, they mostly are.
	RipTiming bad;
	bad.sectors = 20000;
	bad.copied = bad.finished = 1000;
	bad.copying = 10;
	bad.settling = 100;
	EXPECT_DOUBLE_EQ(rip_time_left(bad), 190 + 19000 * (0.1 * 1000 + 0.01 * 4000) / 5000);
	bad.copied = bad.finished = 10000;
	bad.copying = 100;
	bad.settling = 1000;
	EXPECT_NEAR(rip_time_left(bad), 100 + 10000 * 0.0742857, 0.01);
}

TEST(RipJob, AWrongSectorTheDatabasesShowIsNamed) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 24));
	d.faults[500] = {fake::Fault::Unreadable};
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-bad");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_FALSE(r.tracks[1].ar_match.accurate());
	EXPECT_NE(r.log.find("Sector 500 (at 0:02.66): the drive could not give it; read 4 times, never given: silence"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("There were errors"), std::string::npos);
}

// A sector the drive gives wrongly the same way at every read, unflagged: two readings alike say
// nothing there. AccurateRip has rips of this very pressing (the track's sector 450 as read is
// among them), and not the track as read: doubtful, and the log says why. It was "read twice
// alike" until 2026-12-11 (a damaged disc's tracks, with audible gaps).
TEST(RipJob, ATrackAccurateRipHasOtherwiseIsDoubtfulHoweverAlikeItCame) {
	fake::RipDrive d(fake::make_disc({600, 700}, {}, 0, 25));
	d.gives_c2 = true;
	d.faults[900] = {fake::Fault::Wrong, 1.0, false};
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-known-otherwise");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_TRUE(r.tracks[1].ar_pressing);
	EXPECT_TRUE(r.tracks[1].suspects.empty());
	EXPECT_NE(r.log.find("it has rips of this very pressing (their sector 450 is as read here), so something in the track as read is wrong"), std::string::npos) << r.log;
	// Without AccurateRip nothing tells: read twice alike, as before.
	Databases none = databases_for(d, false, false);
	o.folder = rip_folder("rip-known-otherwise-none");
	o.fetch = fetch_from(none);
	const RipReport n = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(n.ok) << n.problem;
	EXPECT_EQ(n.tracks[1].verdict, RipVerdict::Agreed);
}

// The drive's silence the same at both readings: where the music breaks off into it, the sector is
// read again. Music at a later read is kept (the silence not counted); silence at every read is
// named with its place, most likely the drive's, and the track is doubtful.
TEST(RipJob, TheDrivesSilenceAtEveryReadIsNamedAndReadAgain) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 26));
	d.gives_c2 = true;
	fake::Fault always{fake::Fault::Wrong, 1.0, false};
	always.mute = 1.0;
	always.mute_flagged = false;
	d.faults[500] = always;
	fake::Fault twice{fake::Fault::Flaky, 0.0, false};
	twice.wrong_first = 2;
	twice.mute = 1.0;
	twice.mute_flagged = false;
	d.faults[150] = twice;
	Databases db;
	RipOptions o;
	o.folder = rip_folder("rip-drives-silence");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Agreed);
	EXPECT_EQ(decoded(r.tracks[0].file), d.truth((int64_t)tracks[0].start * 588, (int64_t)tracks[0].end * 588));
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_NE(r.log.find("Sector 500 (at 0:02.66): the music broke off into silence in it; read 3 times, silence each time: most likely the drive's, in place of what it could not read"),
	          std::string::npos)
	    << r.log;
	EXPECT_NE(r.log.find("Sector 150 (at 0:02.00): it came two ways"), std::string::npos) << r.log;
}

TEST(RipJob, APauseTheSubChannelCannotTellIsNamedInTheLog) {
	fake::RipDrive wide(fake::make_disc({300, 400, 200, 300}, {0, 90, 1}));
	wide.q_spoilt = {699, 698, 697, 696};
	RipOptions o;
	o.folder = rip_folder("rip-q-spoilt");
	const RipReport r = rip_disc(wide, traits_of(wide), names_for(4), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.pauses_unknown, std::vector<int>{3});
	EXPECT_NE(r.log.find("The sub-channel could not be read around the start of track 3 (damage there): its pause is taken as far as it was found, or as none"),
	          std::string::npos)
	    << r.log;
}

// Seen on a real disc with a scratch: a sector that comes the same way at every read, flagged by
// the drive's pointers each time. What is kept is what the drive gave, and the log says so (it
// said "never given: silence" of such a sector, which was not what the file held).
TEST(RipJob, ASectorFlaggedTheSameWayAtEveryReadIsKeptAsGiven) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 24));
	d.gives_c2 = true;
	d.faults[500] = {fake::Fault::Wrong, 1.0, true};
	RipOptions o;
	o.folder = rip_folder("rip-flagged");
	o.reading.most_rereads = 4;
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_NE(r.log.find("Sector 500 (at 0:02.66): the drive flagged it; read 6 times, the same way each time, 10 samples flagged at every read: kept as the drive gave it"),
	          std::string::npos)
	    << r.log;
	EXPECT_EQ(r.log.find("never given"), std::string::npos);
}

// A sector the drive reads rightly and flags at every read never settles (each of its samples
// must come once without a flag) and is kept as it came; its track is proven by the databases all
// the same, and is accurate. Only where no sum reaches (the first sectors of the first track)
// does such a sector leave its track doubtful. A track of a real scratched disc was called
// doubtful though both databases agreed with it (2026-12-09).
TEST(RipJob, AnUnsettledSectorWhereTheDatabasesProveItsTrackLeavesItAccurate) {
	fake::RipDrive d(fake::make_disc({500, 400, 300}, {}, 0, 25));
	d.gives_c2 = true;
	d.reads_past_end = true;
	d.faults[2] = {fake::Fault::Alarmed};     // among track 1's first sectors, which no sum covers
	d.faults[700] = {fake::Fault::Alarmed};   // in the middle of track 2,
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-alarmed");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 4;
	bool begun = false;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o, [&](const RipProgress& p) {
		if (p.track == 2 && !begun) {      // track 2 is proven only after it is read again: wrong once, at its first reading
			d.faults[650] = {fake::Fault::Flaky, 0.0};
			d.faults[650].wrong_first = 1;
			begun = true;
		}
		return true;
	});
	ASSERT_TRUE(r.ok) << r.problem;
	ASSERT_EQ(r.tracks.size(), 3u);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (size_t i = 0; i < 3; ++i) EXPECT_EQ(decoded(r.tracks[i].file), d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << i;
	auto unsettled = [](const RipTrack& t, int32_t lsn) {
		for (const Suspect& s : t.suspects)
			if (s.lsn == lsn) return !s.settled;
		return false;
	};
	EXPECT_TRUE(unsettled(r.tracks[0], 2));
	EXPECT_TRUE(unsettled(r.tracks[1], 700));
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Doubtful) << r.log;
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Accurate) << r.log;
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Accurate);
}

TEST(RipJob, MusicHiddenBeforeTrackOneIsATrackOfItsOwn) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 200, 25));
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-hidden");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	ASSERT_EQ(r.tracks.size(), 3u);
	EXPECT_EQ(r.tracks[0].number, 0);
	EXPECT_EQ(fs::path(r.tracks[0].file).filename().string(), "00 Hidden track.flac");
	EXPECT_EQ(decoded(r.tracks[0].file), d.truth(0, 200 * 588));
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Agreed);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Accurate);
	EXPECT_NE(r.cue.find("FILE \"00 Hidden track.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Song 1\"\n    INDEX 00 00:00:00\nFILE \"01 Song 1.flac\" WAVE\n    INDEX 01 00:00:00\n"), std::string::npos) << r.cue;
}

// Music hidden before track 1 that the drive cannot give is not taken for silence without a word.
TEST(RipJob, APregapTheDriveCannotReadIsNamed) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 200, 25));
	Databases db = databases_for(d);
	for (int i = 0; i < 200; ++i) d.faults[i] = {.kind = fake::Fault::Unreadable};
	RipOptions o;
	o.folder = rip_folder("rip-hidden-unreadable");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.tracks.size(), 2u);
	EXPECT_EQ(r.pregap_unread, 200);
	EXPECT_NE(r.log.find("200 of the 200 sectors before track 1 could not be read"), std::string::npos) << r.log;
}

// A rip never replaces a file that is there: two discs without names, a second try of one disc,
// the other disc of a set whose place is not known. The second goes into a folder of its own.
TEST(RipJob, ARipNeverReplacesWhatIsThere) {
	fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 27));
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-never-replaces");
	o.fetch = fetch_from(db);
	RipNames none;
	none.tracks.resize(2);
	const RipReport first = rip_disc(d, traits_of(d), none, o);
	ASSERT_TRUE(first.ok) << first.problem;
	EXPECT_EQ(fs::path(first.folder).filename().string(), "Unknown album");
	EXPECT_TRUE(first.folder_meant.empty());
	const auto contents = [](const std::string& file) {
		std::ifstream in(file, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	std::vector<std::pair<std::string, std::string>> before;
	for (const std::string& f : first.files) before.emplace_back(f, contents(f));
	ASSERT_EQ(before.size(), 4u);                                  // two tracks, the cue sheet, the log
	const RipReport second = rip_disc(d, traits_of(d), none, o);
	ASSERT_TRUE(second.ok) << second.problem;
	EXPECT_EQ(fs::path(second.folder).filename().string(), "Unknown album (2)");
	EXPECT_EQ(second.folder_meant, first.folder);
	EXPECT_NE(second.log.find("Unknown album (2)"), std::string::npos);
	for (const auto& [file, bytes] : before) EXPECT_EQ(contents(file), bytes) << file;   // the first rip as it was
	EXPECT_EQ(second.files.size(), 4u);
	for (const std::string& f : second.files) EXPECT_EQ(fs::path(f).parent_path().generic_string(), second.folder);
}

// A disc takes an hour. A file somebody puts under a name the rip is yet to write is left alone, and the track goes
// beside it; and a file the rip has written, which its listener has changed since (its names, in another program),
// is not written over when the databases' parity has something to put right in it.
TEST(RipJob, WhatComesWhileTheDiscIsReadIsLeftAlone) {
	const auto contents = [](const std::string& file) {
		std::ifstream in(file, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const std::string mine = "a file of my own";
	{
		fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 27));
		Databases db = databases_for(d);
		RipOptions o;
		o.as = EncodeAs::Wav;
		o.folder = rip_folder("rip-meanwhile");
		o.fetch = fetch_from(db);
		RipNames none;
		none.tracks.resize(2);
		const fs::path folder = fs::path(o.folder) / "Unknown artist" / "Unknown album";
		std::vector<std::string> theirs;
		const RipReport r = rip_disc(d, traits_of(d), none, o, [&](const RipProgress& at) {
			if (at.stage == RipStage::Reading && theirs.empty() && fs::exists(folder))
				for (const char* name : {"02 Track 2.wav", "Unknown album.cue"}) {
					theirs.push_back((folder / name).generic_string());
					std::ofstream(theirs.back(), std::ios::binary) << mine;
				}
			return true;
		});
		ASSERT_TRUE(r.ok) << r.problem;
		ASSERT_EQ(r.folder, folder.generic_string());
		ASSERT_EQ(theirs.size(), 2u);
		for (const std::string& f : theirs) EXPECT_EQ(contents(f), mine) << f;
		ASSERT_EQ(r.files.size(), 4u);
		for (const std::string& f : r.files) EXPECT_TRUE(fs::exists(f)) << f;
		EXPECT_EQ(fs::path(r.tracks[1].file).filename().generic_string(), "02 Track 2 (2).wav");
		EXPECT_EQ(decoded(r.tracks[1].file), d.truth((int64_t)300 * 588, (int64_t)700 * 588));
		EXPECT_NE(r.cue.find("02 Track 2 (2).wav"), std::string::npos) << r.cue;
	}
	// The file of a track that is mended: another written over it; a copy with one byte changed in its place, of the same
	// length and time; one byte changed in the file itself, its time set back; nothing.
	for (int how = 0; how < 4; ++how) {
		SCOPED_TRACE(how);
		fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
		d.faults[520] = {fake::Fault::Unreadable};
		Databases db = databases_for(d, true, true, 8);
		RipOptions o;
		o.as = EncodeAs::Wav;
		o.folder = rip_folder("rip-meanwhile-repair");
		o.fetch = fetch_from(db);
		o.reading.most_rereads = 3;
		std::string changed, holds;
		const RipReport r = rip_disc(d, traits_of(d), names_for(3), o, [&](const RipProgress& at) {
			if (at.stage == RipStage::Repairing && changed.empty())
				for (const auto& e : fs::recursive_directory_iterator(o.folder))
					if (const std::string name = e.path().filename().generic_string(); name.starts_with("02 ")) {
						changed = e.path().generic_string();
						holds = how == 0 ? mine : contents(changed);
						if (how == 1 || how == 2) holds[holds.size() / 2] ^= 1;
						const auto time = fs::last_write_time(changed);
						const std::string to = how == 1 ? o.folder + "/copy" : changed;
						if (how < 3) std::ofstream(to, how == 2 ? std::ios::binary | std::ios::in | std::ios::out : std::ios::binary | std::ios::trunc) << holds;
						if (how == 1 || how == 2) fs::last_write_time(to, time);
						if (how == 1) fs::rename(to, changed);
					}
			return true;
		});
		ASSERT_FALSE(changed.empty());
		if (how == 3) {
			EXPECT_TRUE(r.ok) << r.problem;
			EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Repaired);
			EXPECT_FALSE(contents(changed) == holds);
			continue;
		}
		EXPECT_TRUE(contents(changed) == holds);
		EXPECT_FALSE(r.ok);
		EXPECT_NE(r.problem.find("changed meanwhile"), std::string::npos) << r.problem;
		for (const auto& e : fs::recursive_directory_iterator(o.folder)) EXPECT_EQ(e.path().filename().generic_string().find(".writing"), std::string::npos) << e.path();
	}
}

// Two rips that run at the same time into the same place (two drives, or the command line beside the window) take a
// folder each: the second begins while the first is still reading.
TEST(RipJob, TwoRipsAtOnceTakeAFolderEach) {
	fake::RipDrive a(fake::make_disc({300, 400}, {}, 0, 27)), b(fake::make_disc({350, 300}, {}, 0, 28));
	Databases for_a = databases_for(a), for_b = databases_for(b);
	RipOptions o, p;
	o.as = p.as = EncodeAs::Wav;
	o.folder = p.folder = rip_folder("rip-two-at-once");
	o.fetch = fetch_from(for_a);
	p.fetch = fetch_from(for_b);
	RipNames none;
	none.tracks.resize(2);
	RipReport second;
	const RipReport first = rip_disc(a, traits_of(a), none, o, [&](const RipProgress& at) {
		if (at.stage == RipStage::Reading && second.folder.empty()) second = rip_disc(b, traits_of(b), none, p);
		return true;
	});
	ASSERT_TRUE(first.ok) << first.problem;
	ASSERT_TRUE(second.ok) << second.problem;
	EXPECT_EQ(fs::path(first.folder).filename().string(), "Unknown album");
	EXPECT_EQ(fs::path(second.folder).filename().string(), "Unknown album (2)");
	EXPECT_EQ(decoded(first.tracks[0].file), a.truth(0, (int64_t)300 * 588));
	EXPECT_EQ(decoded(second.tracks[0].file), b.truth(0, (int64_t)350 * 588));
	// One stopped before anything was written leaves no empty log behind.
	int asked = 0;
	RipOptions q = o;
	q.folder = rip_folder("rip-stopped-at-once");
	const RipReport stopped = rip_disc(a, traits_of(a), none, q, [&](const RipProgress& at) { return at.stage != RipStage::Reading || ++asked < 2; });
	EXPECT_FALSE(stopped.ok);
	for (const auto& e : fs::recursive_directory_iterator(q.folder))
		if (e.is_regular_file()) EXPECT_GT(e.file_size(), 0u) << e.path();
}

#ifndef _WIN32
// Without room for the samples a repair may change, the tracks are ripped all the same.
TEST(RipJob, WithoutRoomForTheRepairTheRipGoesOn) {
	if (!can_encode(EncodeAs::Mp3)) GTEST_SKIP() << "this FFmpeg cannot make MP3";
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.faults[520] = {fake::Fault::Unreadable};
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-no-room");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	RipNames none;
	none.tracks.resize(3);
	o.as = EncodeAs::Mp3;                                  // some 170 KB a track, whose samples are 940 KB
	const test_system::FullDisk disk(500000);
	const RipReport r = rip_disc(d, traits_of(d), none, o);
	ASSERT_TRUE(r.ok) << r.problem;
	ASSERT_EQ(r.tracks.size(), 3u);
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Accurate);
	EXPECT_NE(r.log.find("not done, could not keep the samples a repair may change"), std::string::npos) << r.log;
}
#endif

// On a disc whose music begins with track 2 each file has its own composer, not its neighbour's.
TEST(RipJob, ComposersGoWithTheirTracks) {
	fake::RipDisc disc = fake::make_disc({300, 400}, {}, 0, 27);
	for (auto& t : disc.toc.tracks) ++t.number;
	fake::RipDrive d(disc);
	Databases db;
	RipOptions o;
	o.folder = rip_folder("rip-composers");
	o.fetch = fetch_from(db);
	RipNames n = names_for(2);
	n.tracks[0].composer = "First Writer";
	n.tracks[1].composer = "Second Writer";
	const RipReport r = rip_disc(d, traits_of(d), n, o);
	ASSERT_TRUE(r.ok) << r.problem;
	ASSERT_EQ(r.tracks.size(), 2u);
	for (size_t i = 0; i < 2; ++i) {
		Tags tags;
		ASSERT_TRUE(read_tags(r.tracks[i].file, tags));
		EXPECT_EQ(tags.composers, std::vector<std::string>{n.tracks[i].composer}) << i;
	}
}

// Stop is heard while the pauses between the tracks are looked for, however long the drive takes over each place.
TEST(RipJob, StopIsHeardWhileThePausesAreLookedFor) {
	fake::RipDrive d(fake::make_disc({700, 800, 900, 700}, {0, 40, 50, 60}, 0, 36));
	d.q_takes = 8;
	RipOptions o;
	o.folder = rip_folder("rip-slow-pauses");
	int asked = 0;
	const double began = d.clock();
	const RipReport r = rip_disc(d, traits_of(d), names_for(4), o, [&](const RipProgress& at) { return at.doing.find("pauses") == std::string::npos || ++asked < 3; });
	EXPECT_FALSE(r.ok);
	EXPECT_EQ(r.problem, "stopped");
	EXPECT_LT(d.clock() - began, 30);
	// Not stopped, a drive as slow as that costs each track some seconds and no more.
	std::vector<int> unknown;
	const double from = d.clock();
	EXPECT_EQ(find_pauses(d, nullptr, &unknown).size(), 4u);
	EXPECT_LT(d.clock() - from, 3 * 40);
}

// A drive that refuses every command for its sub-channel, and slowly: Stop is heard before each of them.
TEST(Rip, StopIsHeardBeforeEveryCommandOfThePauseSearch) {
	for (const double stop_at : {5.0, 11.0, 17.0, 20.0, 23.0, 29.0}) {
		SCOPED_TRACE(stop_at);
		fake::RipDrive d(fake::make_disc({700, 800}));
		d.q_takes = 6;
		d.q_shift = -2000;                                  // (nothing lies there)
		const double began = d.clock();
		find_pauses(d, nullptr, nullptr, [&] { return d.clock() - began < stop_at; });
		EXPECT_LE(d.clock() - began, stop_at + 6.001);
	}
	// Not stopped: a drive that gives none is known by its first track, and not asked again before each.
	fake::RipDrive d(fake::make_disc({700, 800, 700, 900, 600, 700}));
	d.q_takes = 6;
	d.q_shift = -2000;
	const double began = d.clock();
	bool found = true;
	find_pauses(d, &found);
	EXPECT_FALSE(found);
	EXPECT_LE(d.clock() - began, 40);
}

// Every kind of file a rip can be written as, each track by itself and the disc in one file: Opus
// takes no 44.1 kHz, and until 0.6.0 every rip to it failed once its first track had been read.
TEST(RipJob, EveryKindOfFileIsWritten) {
	for (const EncodeKind& kind : encode_kinds()) {
		if (!can_encode(kind.as)) continue;
		for (const bool one_file : {false, true}) {
			SCOPED_TRACE(std::string(kind.name) + (one_file ? ", one file" : ", a file per track"));
			fake::RipDrive d(fake::make_disc({300, 400}, {}, 0, 27));
			Databases db = databases_for(d);
			RipOptions o;
			o.folder = rip_folder("rip-kind");
			o.fetch = fetch_from(db);
			o.as = kind.as;
			o.one_file = one_file;
			const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
			ASSERT_TRUE(r.ok) << r.problem;
			ASSERT_EQ(r.tracks.size(), 2u);
			EXPECT_EQ(r.files.size(), one_file ? 3u : 4u);
			const std::vector<int> sectors = one_file ? std::vector<int>{700} : std::vector<int>{300, 400};
			for (size_t i = 0; i < sectors.size(); ++i) {
				const std::unique_ptr<Source> s = open_source(TrackRef{r.tracks[i].file, -1});
				const uint32_t rate = kind.as == EncodeAs::Opus ? 48000 : 44100;
				ASSERT_EQ(s->format().rate, rate);
				uint64_t bytes = 0;
				std::vector<uint8_t> block(65536);
				while (const size_t n = s->read(block.data(), block.size())) bytes += n;
				const double frames = (double)(bytes / s->format().frame_bytes());
				// To the frame, but AAC's last where FFmpeg is older than 9 (test_encoder.cpp).
				const double due = sectors[i] / 75.0 * rate;
				EXPECT_NEAR(frames, due, kind.as == EncodeAs::Aac ? 1024 : 1);
				if (kind.as != EncodeAs::Opus) continue;
				// The disc's own music at its place and level: against the CD's samples resampled here.
				AudioFormat cd;
				cd.kind = SampleKind::PCM;
				cd.rate = 44100;
				cd.channels = 2;
				cd.bits = 16;
				cd.pcm = PcmFormat::S16;
				const std::unique_ptr<Processor> up = make_resampler(cd, 48000);
				const int from = i == 0 ? 0 : 300;
				const std::vector<uint8_t> truth = d.truth((int64_t)from * 588, (int64_t)(from + sectors[i]) * 588);
				std::vector<uint8_t> want;
				up->process(truth.data(), truth.size(), want);
				up->finish(want);
				const std::vector<uint8_t> got = decoded(r.tracks[i].file);
				ASSERT_EQ(up->output_format().pcm, PcmFormat::F32);
				ASSERT_EQ(s->format().pcm, PcmFormat::F32);
				double ab = 0, aa = 0, bb = 0;
				for (size_t at = 0; at + 4 <= std::min(got.size(), want.size()); at += 4) {
					float a, b;
					std::memcpy(&a, want.data() + at, 4);
					std::memcpy(&b, got.data() + at, 4);
					ab += (double)a * b, aa += (double)a * a, bb += (double)b * b;
				}
				EXPECT_GT(ab / std::sqrt(aa * bb), 0.8);
				EXPECT_NEAR(10 * std::log10(bb / aa), 0, 1);
			}
		}
	}
}

// What stands in the way of the files is said before the disc is read for an hour, not after.
TEST(RipJob, FilesThatCannotBeWrittenAreSaidBeforeTheDiscIsRead) {
#ifdef _WIN32
	GTEST_SKIP() << "a folder is not closed to writing by its permissions there";
#endif
	fake::RipDrive d(fake::make_disc({900, 900}, {}, 0, 27));
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-closed");
	o.fetch = fetch_from(db);
	const fs::path album = fs::path(o.folder) / rip_folder_name(names_for(2));
	fs::create_directories(album);
	fs::permissions(album, fs::perms::owner_read | fs::perms::owner_exec);
	if (std::ofstream(album / "try").good()) GTEST_SKIP() << "this user may write anywhere";
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	fs::permissions(album, fs::perms::owner_all);
	EXPECT_FALSE(r.ok);
	EXPECT_NE(r.problem.find("nothing was read"), std::string::npos) << r.problem;
	EXPECT_TRUE(r.tracks.empty());
	EXPECT_LT(d.disc_sectors, 300);
	EXPECT_TRUE(fs::is_empty(album));
}

TEST(RipJob, TheDiscAsOneFileWithItsCueSheet) {
	fake::RipDrive d(fake::make_disc({300, 400, 200}, {0, 30}, 0, 26));
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-one");
	o.fetch = fetch_from(db);
	o.one_file = true;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(decoded(r.folder + "/Songs.flac"), d.truth(0, 900 * 588));
	EXPECT_NE(r.cue.find("FILE \"Songs.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Song 1\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Song 2\"\n    INDEX 01 00:04:00\n  TRACK 03 AUDIO\n    TITLE \"Song 3\"\n    INDEX 00 00:08:70\n    INDEX 01 00:09:25\n"), std::string::npos) << r.cue;
}

TEST(RipDrives, TheOffsetAccurateRipsListGivesADrive) {
	auto record = [](int16_t offset, const std::string& name, uint8_t count) {
		std::string r(69, '\0');
		r[0] = (char)(offset & 0xff);
		r[1] = (char)((uint16_t)offset >> 8);
		std::copy(name.begin(), name.end(), r.begin() + 2);
		r[35] = (char)count;
		return r;
	};
	const std::string list = record(91, "- 16X12 DVD DUAL", 10) + record(6, "PLEXTOR  - DVDR   PX-716A", 3) + record(30, "PLEXTOR  - DVDR   PX-716A", 40) +
	                         record(-472, "HL-DT-ST - BD-RE  WH16NS40", 12) + record(667, "Acer AXD -  002 TYPE-C-3.0", 1);
	int offset = 0, n = 0;
	ASSERT_TRUE(drive_offset_listed(list, {"PLEXTOR ", "DVDR   PX-716A  ", "1.11"}, offset, &n));
	EXPECT_EQ(offset, 30);
	EXPECT_EQ(n, 40);
	ASSERT_TRUE(drive_offset_listed(list, {"HL-DT-ST", "BD-RE  WH16NS40", "1.05"}, offset));
	EXPECT_EQ(offset, -472);
	ASSERT_TRUE(drive_offset_listed(list, {"", "16X12 DVD DUAL", ""}, offset));
	EXPECT_EQ(offset, 91);
	EXPECT_FALSE(drive_offset_listed(list, {"PLEXTOR", "PX-716A", ""}, offset));
	EXPECT_FALSE(drive_offset_listed(list.substr(0, 100), {"PLEXTOR", "DVDR PX-716A", ""}, offset));
	EXPECT_FALSE(drive_offset_listed("<html>", {"PLEXTOR", "DVDR PX-716A", ""}, offset));
}

TEST(RipDrives, WhatADriveWasFoundToDoIsKept) {
	const std::string memory = (test_files::temp_dir() / "drives" / "drives.txt").generic_string();
	fs::remove_all(fs::path(memory).parent_path());
	const DriveIdentity a{"TEST", "FAKE DRIVE", "1.0"}, b{"OTHER", "DRIVE\tWITH TAB", "2"};
	DriveTraits t;
	EXPECT_FALSE(recall_drive(memory, a, t));
	t.offset = -1164;
	t.offset_known = true;
	t.offset_from = "found on a disc";
	t.caches = true;
	t.cache_sectors = 1100;
	t.c2 = true;
	t.past_end = true;
	t.tried = true;
	t.way = {ReadWay::By::ReadCd, 296, 1, true};
	t.pace = 17.1;
	t.tried_words = "READ CD: 17.1x";
	t.examined = true;
	remember_drive(memory, a, t);
	DriveTraits u = t;
	u.offset = 6;
	u.caches = false;
	remember_drive(memory, b, u);
	t.cache_sectors = 1200;
	remember_drive(memory, a, t);    // again: replaced, not added
	DriveTraits got;
	ASSERT_TRUE(recall_drive(memory, a, got));
	EXPECT_EQ(got.offset, -1164);
	EXPECT_TRUE(got.offset_known);
	EXPECT_EQ(got.offset_from, "found on a disc");
	// Found on the disc of that rip: an earlier disc to every rip after it (a record kept before
	// this said "this disc", and a rip of a disc in no database repeated it in its log).
	t.offset_from = "found on this disc by AccurateRip (6 tracks)";
	remember_drive(memory, a, t);
	ASSERT_TRUE(recall_drive(memory, a, got));
	EXPECT_EQ(got.offset_from, "found on an earlier disc by AccurateRip (6 tracks)");
	{
		std::string old_record = read_text(memory);
		const size_t at = old_record.find("found on an earlier disc");
		ASSERT_NE(at, std::string::npos);
		old_record.replace(at, std::string("found on an earlier disc").size(), "found on this disc");
		std::ofstream(memory, std::ios::binary | std::ios::trunc) << old_record;
	}
	ASSERT_TRUE(recall_drive(memory, a, got));
	EXPECT_EQ(got.offset_from, "found on an earlier disc by AccurateRip (6 tracks)");
	t.offset_from = "found on a disc";
	remember_drive(memory, a, t);
	EXPECT_EQ(got.cache_sectors, 1200);
	EXPECT_TRUE(got.tried);
	EXPECT_EQ(got.way, t.way);
	EXPECT_NEAR(got.pace, 17.1, 0.05);
	EXPECT_EQ(got.tried_words, t.tried_words);
	EXPECT_TRUE(got.c2);
	EXPECT_FALSE(got.before_zero);
	EXPECT_TRUE(got.past_end);
	ASSERT_TRUE(recall_drive(memory, b, got));
	EXPECT_EQ(got.offset, 6);
	EXPECT_FALSE(got.caches);
	const std::string kept = read_text(memory);
	EXPECT_EQ(std::count(kept.begin(), kept.end(), '\n'), 2);
	// A disc image is nothing to keep.
	remember_drive(memory, {"", "a disc image", ""}, t);
	EXPECT_FALSE(recall_drive(memory, {"", "a disc image", ""}, got));
	// Prepared from what was kept, without asking anybody or reading the disc.
	fake::RipDrive d(fake::make_disc({100}));
	d.who = a;
	int asked = 0;
	std::string how;
	const DriveTraits p = prepare_drive(d, memory, [&](const std::string&, std::string&, std::string&) { return ++asked, false; }, &how);
	EXPECT_EQ(p.offset, -1164);
	EXPECT_EQ(asked, 0);
	EXPECT_EQ(d.disc_sectors, 0);
	EXPECT_EQ(how, "as found at an earlier rip");
}

TEST(CtdbRepair, TheFieldIsTheDatabases) {
	// 2 makes every value of GF(2^16) under x^16 + x^12 + x^3 + x + 1.
	std::vector<bool> seen(65536, false);
	for (int n = 0; n < 65535; ++n) {
		const uint16_t v = gf16_pow2(n);
		ASSERT_NE(v, 0);
		ASSERT_FALSE(seen[v]) << n;
		seen[v] = true;
	}
	EXPECT_EQ(gf16_pow2(16), 0x100b);
	EXPECT_EQ(gf16_mul(gf16_pow2(40000), gf16_pow2(30000)), gf16_pow2(4465));
}

namespace {

void spoil(std::vector<uint8_t>& audio, int64_t frame, int channel, uint16_t error) {
	audio[(size_t)frame * 4 + (size_t)channel * 2] ^= (uint8_t)(error & 0xff);
	audio[(size_t)frame * 4 + (size_t)channel * 2 + 1] ^= (uint8_t)(error >> 8);
}

}  // namespace

TEST(CtdbRepair, WhatTheDatabasesParitySaysIsWrongIsPutRight) {
	fake::RipDrive d(fake::make_disc({400, 300, 350}, {}, 0, 31));
	const CdToc& toc = d.toc();
	const int64_t n = 1050 * 588;
	const std::vector<uint8_t> truth = d.truth(0, n);
	for (int npar : {8, 16}) {
		CtdbSyndromes right(toc, npar);
		for (int64_t at = 0; at < n; at += 7777) right.add(at, truth.data() + at * 4, (size_t)std::min<int64_t>(7777, n - at));
		ASSERT_TRUE(right.complete());
		const std::string parity = right.parity();
		ASSERT_EQ(parity.size(), (size_t)npar * 23520);

		// A sector wrong (one word in each of 1176 columns), and in one column as many as can be.
		std::vector<uint8_t> rip = truth;
		for (int64_t f = 500 * 588; f < 501 * 588; ++f) spoil(rip, f, 0, (uint16_t)(f * 7 + 1)), spoil(rip, f, 1, (uint16_t)(f * 13 + 5));
		const CtdbSpan span = ctdb_span(toc);
		for (int j = 1; j < npar / 2; ++j) spoil(rip, span.from + 3 + 5880 * (int64_t)(j * 9), 1, (uint16_t)(0x1234 * j));
		CtdbSyndromes ours(toc, npar);
		ours.add(0, rip.data(), (size_t)n);
		const CtdbRepair repair = ctdb_plan_repair(ours, parity);
		ASSERT_TRUE(repair.ok) << repair.why;
		std::vector<uint8_t> mended = rip;
		for (const CtdbFix& f : repair.fixes) spoil(mended, f.frame, f.channel, f.error);
		EXPECT_TRUE(mended == truth) << npar;
		EXPECT_EQ(repair.fixes.size(), 1176u + (size_t)(npar / 2 - 1));
		// The disc's CRC as it would be, worked out from the fixes alone.
		CtdbSum before(toc), after(toc);
		before.add(0, rip.data(), (size_t)n);
		after.add(0, truth.data(), (size_t)n);
		EXPECT_EQ(ctdb_mended_crc(toc, before.disc(), repair.fixes), after.disc());
		// Nothing wrong: nothing to do. A longer parity file serves a smaller code.
		CtdbSyndromes same(toc, 8);
		same.add(0, truth.data(), (size_t)n);
		const CtdbRepair none = ctdb_plan_repair(same, parity);
		EXPECT_TRUE(none.ok);
		EXPECT_TRUE(none.fixes.empty());
		// Too much wrong in one column: said; the other columns' fixes are given, that one's not.
		std::vector<uint8_t> worse = rip;
		spoil(worse, span.from + 3 + 5880 * 40, 1, 0x4321);
		spoil(worse, span.from + 3 + 5880 * 41, 1, 0x4321);
		CtdbSyndromes bad(toc, npar);
		bad.add(0, worse.data(), (size_t)n);
		const CtdbRepair no = ctdb_plan_repair(bad, parity);
		EXPECT_FALSE(no.ok);
		EXPECT_EQ(no.beyond, 1);
		auto in_it = [&](const CtdbFix& f) { return f.channel == 1 && ((f.frame - span.from - 3) % 5880 + 5880) % 5880 == 0; };
		std::vector<CtdbFix> others;
		for (const CtdbFix& f : repair.fixes)
			if (!in_it(f)) others.push_back(f);
		ASSERT_EQ(no.fixes.size(), others.size());
		for (size_t k = 0; k < others.size(); ++k) EXPECT_TRUE(no.fixes[k].frame == others[k].frame && no.fixes[k].channel == others[k].channel && no.fixes[k].error == others[k].error);
	}
	// Samples out of order, or not all of them: no repair.
	CtdbSyndromes gap(toc, 8);
	gap.add(0, truth.data(), 100 * 588);
	gap.add(200 * 588, truth.data() + 200 * 588 * 4, 100);
	EXPECT_FALSE(gap.complete());
}

// Seen on a real scratched disc: the parity reached all but some of its columns, so the disc as
// a whole could not be put right, while some tracks had their damage only in columns it reached.
// Such a track is put right and kept where its own sums are then the databases'.
TEST(RipJob, ATrackIsPutRightByItselfWhereTheWholeDiscCannotBe) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	for (int s = 500; s < 590; s += 10) d.faults[s] = {fake::Fault::Unreadable};   // nine in a column: beyond eight words
	d.faults[805] = {fake::Fault::Unreadable};                                    // another tenth of the columns
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair-track");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(r.repair.done) << r.repair.said;
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Repaired);
	EXPECT_TRUE(r.tracks[2].ar_match.accurate());
	EXPECT_EQ(r.tracks[2].repaired, 1176);
	EXPECT_EQ(r.ctdb.matched, -1);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(decoded(r.tracks[2].file), d.truth((int64_t)tracks[2].start * 588, (int64_t)tracks[2].end * 588));
	EXPECT_NE(r.log.find("1176 samples put right in 1 track, each then proven by AccurateRip or the "
	                     "CUETools database by itself; the whole disc could not be: more is wrong than the database's parity can put right, in 1176 of its 11760 columns"),
	          std::string::npos)
	    << r.log;
	EXPECT_NE(r.log.find("1 of 3 tracks accurate, 1 repaired"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("Not mended with the CUETools database's parity: 10584 of its 10584 doubted samples lie where the parity cannot put anything right"),
	          std::string::npos)
	    << r.log;
}

// Seen on a real scratched disc: the parity reached every column but one, which held more of the
// reading's doubts than leave two words of it over to check an answer. With none left over, an
// answer is a guess; a track is put right with it where its own sums are then the databases'.
// A track that the parity cannot put right whole is written as far as it reaches, and said to be
// unproven (the CUETools database's parity is right where it can check itself).
TEST(RipJob, WhatTheParityCannotCheckIsProvenByTheTracksSums) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.gives_c2 = true;
	// Seven doubted words in one column of the code, in track 2: seven of eight words of parity.
	for (int s = 500; s < 570; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	// Nine in another, in track 3: beyond even a guess. And a sector there the parity reaches.
	for (int s = 805; s < 895; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	d.faults[903] = {fake::Fault::Unreadable};
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair-guess");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(r.repair.done) << r.repair.said;
	EXPECT_TRUE(r.repair.guessed);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Repaired) << r.log;
	EXPECT_TRUE(r.tracks[1].ar_match.accurate());
	EXPECT_EQ(r.tracks[1].repaired, 7);
	EXPECT_EQ(decoded(r.tracks[1].file), d.truth((int64_t)tracks[1].start * 588, (int64_t)tracks[1].end * 588));
	// Track 3: the unreadable sector put right, the nine words of the other column not.
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Mended) << r.log;
	EXPECT_EQ(r.tracks[2].repaired, 1176);
	EXPECT_FALSE(r.tracks[2].ar_match.accurate());
	const std::vector<uint8_t> truth = d.truth((int64_t)tracks[2].start * 588, (int64_t)tracks[2].end * 588);
	const std::vector<uint8_t> got = decoded(r.tracks[2].file);
	ASSERT_EQ(got.size(), truth.size());
	std::vector<int64_t> wrong;
	for (size_t b = 0; b < got.size(); b += 2)
		if (got[b] != truth[b] || got[b + 1] != truth[b + 1]) wrong.push_back((int64_t)b / 4 + (int64_t)tracks[2].start * 588);
	ASSERT_EQ(wrong.size(), 9u);
	for (size_t k = 0; k < 9; ++k) EXPECT_EQ(wrong[k], (805 + 10 * (int64_t)k) * 588 + 3);
	EXPECT_EQ(r.repair.samples, 7);
	EXPECT_EQ(r.repair.unproven, 1176);
	EXPECT_NE(r.log.find("1176 samples put right with the CUETools database's parity, not proven: "), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("Result: mended with the CUETools database's parity as far as it reaches, not proven"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("1 of 3 tracks accurate, 1 repaired, 1 mended but not proven"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("There were errors"), std::string::npos);
	EXPECT_NE(r.repair.said.find("7 samples put right in 1 track"), std::string::npos) << r.repair.said;
	EXPECT_NE(r.repair.said.find("1176 samples put right in 1 track that could not be proven"), std::string::npos) << r.repair.said;

	// The same seven with the disc's CRC to prove the guess: the whole disc is put right.
	fake::RipDrive w(fake::make_disc({300, 400, 350}, {}, 0, 27));
	w.gives_c2 = true;
	for (int s = 500; s < 570; s += 10) w.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	o.folder = rip_folder("rip-repair-guess-whole");
	Databases ctdb_only = databases_for(w, false, true, 8);
	o.fetch = fetch_from(ctdb_only);
	const RipReport k = rip_disc(w, traits_of(w), names_for(3), o);
	ASSERT_TRUE(k.ok) << k.problem;
	EXPECT_TRUE(k.repair.guessed);
	EXPECT_EQ(k.tracks[1].verdict, RipVerdict::Repaired) << k.log;
	EXPECT_EQ(k.ctdb.matched, 0);
	EXPECT_EQ(decoded(k.tracks[1].file), w.truth((int64_t)tracks[1].start * 588, (int64_t)tracks[1].end * 588));
}

// The same music pressed again, `shift` samples further on (silence comes in at the end), as pressings
// of one disc differ: the same table, other samples everywhere.
fake::RipDisc another_pressing(const fake::RipDisc& disc, int64_t shift) {
	fake::RipDisc d = disc;
	const int64_t n = (int64_t)d.program.size();
	for (int64_t b = 0; b < n; ++b) d.program[(size_t)b] = b + shift * 4 >= 0 && b + shift * 4 < n ? disc.program[(size_t)(b + shift * 4)] : 0;
	return d;
}

// Nothing the drive read rightly is changed by an answer of the parity that nothing checked. An entry
// of another pressing is wrong in every word of every column, and there the parity "finds" as many
// errors as it can in a few columns by chance alone (two words of parity: one error in some fifty of
// the 11760 columns of this short disc; eight words: four in some thirty of a long one). Until
// 2026-12-24 those were written into tracks that had been read without a fault, and said to be put
// right: a click of up to full scale for each. A disc damaged beyond what the parity reaches went the
// same way.
TEST(RipJob, WhatTheParityCannotCheckIsNotWrittenUnproven) {
	const fake::RipDisc disc = fake::make_disc({1000, 1000, 1000}, {}, 0, 41);
	fake::RipDrive d(disc);
	fake::RipDrive elsewhere(another_pressing(disc, 30));
	Databases db = databases_for(elsewhere, false, true, 2);
	RipOptions o;
	o.folder = rip_folder("rip-another-pressing");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(r.repair.tried);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (size_t i = 0; i < 3; ++i) {
		EXPECT_EQ(r.tracks[i].verdict, RipVerdict::Agreed) << i;
		EXPECT_EQ(r.tracks[i].repaired, 0) << i;
		EXPECT_TRUE(decoded(r.tracks[i].file) == d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << "track " << i + 1 << " is not what was read";
	}
	EXPECT_FALSE(r.repair.done);
	EXPECT_EQ(r.repair.unproven, 0);
	EXPECT_NE(r.repair.said.find("another pressing"), std::string::npos) << r.repair.said;

	// This very pressing, ten samples of every sector coming wrongly the same way each time without a
	// flag: more than the parity reaches in most columns. What was read rightly stays as it was read.
	fake::RipDrive worn(disc);
	for (int k = 0; k < 3000; ++k) worn.faults[k] = {fake::Fault::Wrong, 1, false};
	Databases own = databases_for(worn, false, true, 2);
	o.folder = rip_folder("rip-worn-beyond-the-parity");
	o.fetch = fetch_from(own);
	const RipReport w = rip_disc(worn, traits_of(worn), names_for(3), o);
	ASSERT_TRUE(w.ok) << w.problem;
	EXPECT_TRUE(w.repair.tried);
	for (size_t i = 0; i < 3; ++i) {
		const std::vector<uint8_t> truth = worn.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588), got = decoded(w.tracks[i].file);
		ASSERT_EQ(got.size(), truth.size());
		int spoilt = 0;
		for (int k = tracks[i].start; k < tracks[i].end; ++k) {
			std::vector<uint8_t> gave(2352);
			ASSERT_TRUE(worn.read_audio(k, 1, gave.data(), nullptr, nullptr, nullptr));
			for (size_t b = 0; b < 2352; b += 2) {
				const size_t at = (size_t)(k - tracks[i].start) * 2352 + b;
				if (std::memcmp(&gave[b], &truth[at], 2) == 0 && std::memcmp(&got[at], &truth[at], 2) != 0) ++spoilt;
			}
		}
		EXPECT_EQ(spoilt, 0) << "samples of track " << i + 1 << " that were read rightly";
	}
}

// A disc that is silent but for a few places, and an entry of another pressing of it: most columns then are wrong in a
// word or two alone, which the parity "puts right" with words left over to check it, by music from elsewhere. Nothing
// of that is written unless a track of the rip shows that the entry lies as it does. (Until 1.0.0 thousands of samples
// of a disc read without a fault were changed so, and said to be mended.)
TEST(RipJob, AnEntryOfAnotherPressingChangesNothingOfAQuietDisc) {
	for (const int64_t shift : {(int64_t)588, (int64_t)-30, (int64_t)1200}) {
		SCOPED_TRACE(shift);
		fake::RipDisc disc = fake::make_disc({1000, 1000, 1000}, {}, 0, 43);
		for (size_t b = 0; b < disc.program.size(); ++b)
			if (const size_t sector = b / 2352 % 1000; (sector < 495 || sector > 497) && !(b / 2352 / 1000 == 1 && (sector == 705 || sector == 755 || sector == 805))) disc.program[b] = 0;
		fake::RipDrive d(disc);
		fake::RipDrive elsewhere(another_pressing(disc, shift));
		Databases db = databases_for(elsewhere, false, true, 8);
		RipOptions o;
		o.folder = rip_folder("rip-quiet-another-pressing");
		o.fetch = fetch_from(db);
		for (const bool known : {true, false}) {
			DriveTraits t = traits_of(d);
			t.offset_known = known;
			const RipReport r = rip_disc(d, t, names_for(3), o);
			ASSERT_TRUE(r.ok) << r.problem;
			EXPECT_TRUE(r.repair.tried);
			const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
			for (size_t i = 0; i < 3; ++i) {
				EXPECT_EQ(r.tracks[i].verdict, RipVerdict::Agreed) << i;
				EXPECT_EQ(r.tracks[i].repaired, 0) << i;
				EXPECT_TRUE(decoded(r.tracks[i].file) == d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << "track " << i + 1 << " is not what was read";
			}
			EXPECT_FALSE(r.repair.done);
			EXPECT_EQ(r.repair.unproven, 0) << r.log;
		}
	}
}

// Nor where a track is silent as far as the entry's sums reach, or has one place with sound in it: its sum agrees then
// at any place, or once the parity has moved that sound to where the other pressing has it, which shows nothing.
TEST(RipJob, WhatSilenceSaysOfAnEntryIsNoProofOfItsPressing) {
	const auto sounds = [](int which, int track, int sector) {
		const bool usual = (sector >= 495 && sector <= 497) || (track == 1 && (sector == 705 || sector == 755 || sector == 805));
		if (which == 0) return usual;
		if (which == 4) return sector == 302 + track;          // one place in every track
		return track > 0 ? usual : which == 2 ? sector == 3 : which == 3 && sector == 302;   // silent; before the sums; one place
	};
	for (int which = 0; which < 5; ++which)
		for (const int64_t shift : {(int64_t)0, (int64_t)588, (int64_t)-30}) {
			SCOPED_TRACE(std::to_string(which) + " at " + std::to_string(shift));
			fake::RipDisc disc = fake::make_disc({1000, 1000, 1000}, {}, 0, 43);
			for (size_t b = 0; b < disc.program.size(); ++b)
				if (!sounds(which, (int)(b / 2352 / 1000), (int)(b / 2352 % 1000))) disc.program[b] = 0;
			fake::RipDrive d(disc);
			fake::RipDrive elsewhere(another_pressing(disc, shift));
			Databases db = databases_for(elsewhere, false, true, 8);
			RipOptions o;
			o.folder = rip_folder("rip-silence-is-no-proof");
			o.as = EncodeAs::Wav;
			o.fetch = fetch_from(db);
			const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
			ASSERT_TRUE(r.ok) << r.problem;
			for (const RipTrack& t : r.tracks) {
				EXPECT_EQ(t.repaired, 0) << t.number;
				EXPECT_TRUE(decoded(t.file) == d.truth((int64_t)t.start * 588, (int64_t)t.end * 588)) << "track " << t.number << " is not what was read";
			}
			EXPECT_FALSE(r.repair.done);
		}
}

// Any quiet disc, any other pressing of it, any size of parity: a clean reading stays as it was read. The same where
// one sector is never given: what is changed then is that sector alone, and to what the disc has.
TEST(RipTorture, AnotherPressingsParityChangesNothing) {
	int from = 1, count = 60;
	if (const char* s = std::getenv("ARIETTA_TEST_RIP_PRESSINGS")) std::sscanf(s, "%d:%d", &from, &count);
	for (int seed = from; seed < from + count; ++seed) {
		std::mt19937 chance((unsigned)seed);
		const auto up_to = [&](int n) { return (int)(chance() % (unsigned)n); };
		std::vector<int> lengths;
		for (int n = 1 + up_to(4); n > 0; --n) lengths.push_back(500 + up_to(900));
		fake::RipDisc disc = fake::make_disc(lengths, {}, 0, (unsigned)seed);
		const int frames = (int)disc.program.size() / 4;
		// Silence, a level that stands or a short tone over and over, and in it a few places with sound: from one frame to
		// a few sectors each.
		std::vector<uint8_t> quiet(disc.program.size(), 0);
		const int kind = up_to(3), period = 1 + up_to(200);
		if (kind > 0)
			for (size_t i = 0; i < quiet.size(); i += 2) quiet[i] = (uint8_t)(kind == 1 ? 3 : i / 4 % (size_t)period);
		for (int places = up_to(8); places > 0; --places) {
			const int long_so = 1 + up_to(up_to(2) ? 20 : 2500), at = up_to(frames - long_so);
			std::copy_n(disc.program.begin() + at * 4, long_so * 4, quiet.begin() + at * 4);
		}
		disc.program = quiet;
		fake::RipDrive d(disc);
		int64_t shift = up_to(4) == 0 ? 0 : up_to(2) ? up_to(5880) + 1 : -up_to(2940) - 1;
		fake::RipDrive elsewhere(another_pressing(disc, shift));
		if (up_to(3) == 0) d.faults[up_to(frames / 588)] = {fake::Fault::Unreadable};
		Databases db = databases_for(elsewhere, false, true, 2 << up_to(3));
		RipOptions o;
		o.folder = rip_folder("rip-pressings");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		o.reading.most_rereads = 3;
		const RipReport r = rip_disc(d, traits_of(d), names_for((int)lengths.size()), o);
		ASSERT_TRUE(r.ok) << r.problem;
		for (const RipTrack& t : r.tracks) {
			const std::vector<uint8_t> have = decoded(t.file), truth = d.truth((int64_t)t.start * 588, (int64_t)t.end * 588);
			ASSERT_EQ(have.size(), truth.size());
			int64_t wrong = 0;
			for (size_t i = 0; i < have.size(); i += 4) {
				const int32_t lsn = (int32_t)(t.start + (int64_t)(i / 4) / 588);
				if (std::memcmp(&have[i], &truth[i], 4) != 0 && !d.faults.count(lsn)) ++wrong;
			}
			ASSERT_EQ(wrong, 0) << "seed " << seed << ", track " << t.number << ", shift " << shift << "\n" << r.log;
			if (t.verdict == RipVerdict::Accurate || t.verdict == RipVerdict::Repaired || t.verdict == RipVerdict::Agreed) {
				ASSERT_TRUE(have == truth) << "seed " << seed << ", track " << t.number << ", shift " << shift << "\n" << r.log;
			}
		}
	}
}

// What tells a stretch of music from the same some samples on.
TEST(CtdbRepair, WhatTellsItsPlace) {
	std::vector<uint8_t> music(30000 * 4), quiet(30000 * 4, 0), tone(30000 * 4);
	std::mt19937 noise(3);
	for (uint8_t& b : music) b = (uint8_t)noise();
	for (size_t i = 0; i < tone.size(); ++i) tone[i] = (uint8_t)(i / 4 % 441);
	EXPECT_TRUE(ctdb_tells_place(music.data(), 30000));
	EXPECT_FALSE(ctdb_tells_place(quiet.data(), 30000));
	EXPECT_FALSE(ctdb_tells_place(tone.data(), 30000));
	EXPECT_FALSE(ctdb_tells_place(music.data(), 0));
	EXPECT_FALSE(ctdb_tells_place(music.data(), 5000));               // (from some other places nothing of it is seen)
	tone[100 * 4] ^= 1;                                                // one frame of the tone is another
	EXPECT_TRUE(ctdb_tells_place(tone.data(), 30000));
	EXPECT_FALSE(ctdb_tells_place(tone.data(), 30000, {100}));         // but put there by the answer
	EXPECT_FALSE(ctdb_tells_place(tone.data(), 30000, {}, 16));
	std::vector<int64_t> sound;
	for (int64_t f = 9000; f < 9588; ++f) {
		sound.push_back(f);
		std::memcpy(&quiet[(size_t)f * 4], &music[(size_t)f * 4], 4);
	}
	EXPECT_TRUE(ctdb_tells_place(quiet.data(), 30000, {}, 16));
	EXPECT_FALSE(ctdb_tells_place(quiet.data(), 30000, sound, 1));
	EXPECT_TRUE(ctdb_tells_place(music.data(), 30000, sound, 16));
}

// A disc of one track, a sector of which comes wrong the same way each time without a word from the drive: what the
// parity leaves alone in it shows where the entry lies. Not on one other rip's word: its drive may be the wrong one.
TEST(RipJob, OneTracksOwnMusicShowsWhereItsEntryLies) {
	for (const int rips : {5, 1}) {
		SCOPED_TRACE(rips);
		fake::RipDrive d(fake::make_disc({900}, {}, 0, 61));
		d.faults[500] = {fake::Fault::Wrong};
		Databases db = databases_for(d, false, true, 8);
		db.ctdb.replace(db.ctdb.find("confidence=\"5\""), 14, "confidence=\"" + std::to_string(rips) + "\"");
		RipOptions o;
		o.folder = rip_folder("rip-one-track");
		o.fetch = fetch_from(db);
		const RipReport r = rip_disc(d, traits_of(d), names_for(1), o);
		ASSERT_TRUE(r.ok) << r.problem;
		EXPECT_EQ(r.tracks[0].verdict, rips > 1 ? RipVerdict::Repaired : RipVerdict::Agreed) << r.log;
		EXPECT_EQ(decoded(r.tracks[0].file) == d.truth(0, (int64_t)900 * 588), rips > 1);
		if (rips == 1) EXPECT_NE(r.log.find("one other rip alone"), std::string::npos) << r.log;
		// A sector the drive never gave is another matter: one rip that has it is better than none.
		d.faults[500] = {fake::Fault::Unreadable};
		const RipReport unread = rip_disc(d, traits_of(d), names_for(1), o);
		EXPECT_EQ(unread.tracks[0].verdict, RipVerdict::Repaired) << unread.log;
	}
}

// No track is right as it was read, but one is once the parity has put it right, and by that the entry is known to lie
// as the rip does: another, which it cannot put right whole, is mended as far as it reaches.
TEST(RipJob, ATrackTheParityProvesShowsWhereItsEntryLies) {
	for (const bool provable : {true, false}) {
		SCOPED_TRACE(provable);
		fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
		d.gives_c2 = true;
		d.faults[104] = {fake::Fault::Unreadable};
		d.faults[506] = {fake::Fault::Unreadable};
		if (!provable)                                      // beyond the parity in each of them
			for (const int first : {105, 507})
				for (int s = first; s < first + 90; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
		for (int s = 805; s < 895; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
		d.faults[903] = {fake::Fault::Unreadable};
		Databases db = databases_for(d, false, true, 8);
		RipOptions o;
		o.folder = rip_folder("rip-entry-shown-by-a-repair");
		o.fetch = fetch_from(db);
		o.reading.most_rereads = 3;
		const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
		ASSERT_TRUE(r.ok) << r.problem;
		EXPECT_EQ(r.tracks[0].verdict, provable ? RipVerdict::Repaired : RipVerdict::Doubtful) << r.log;
		EXPECT_EQ(r.tracks[2].verdict, provable ? RipVerdict::Mended : RipVerdict::Doubtful) << r.log;
		EXPECT_EQ(r.tracks[2].repaired, provable ? 1176 : 0);
		if (!provable) {
			EXPECT_NE(r.log.find("no track of the rip is as the entry has it"), std::string::npos) << r.log;
		}
	}
}

// Which answers of the parity had two of its words left over to check them, and which none.
TEST(CtdbRepair, AnAnswerNothingIsLeftToCheckIsSaidToBe) {
	fake::RipDrive d(fake::make_disc({400, 300, 350}, {}, 0, 31));
	const CdToc& toc = d.toc();
	const int64_t n = 1050 * 588;
	const std::vector<uint8_t> truth = d.truth(0, n);
	CtdbSyndromes right(toc, 8);
	right.add(0, truth.data(), (size_t)n);
	const std::string parity = right.parity();
	const CtdbSpan span = ctdb_span(toc);
	auto plan = [&](int wrong, const std::vector<CtdbDoubt>& doubts = {}) {
		std::vector<uint8_t> rip = truth;
		for (int j = 5; j < 5 + wrong; ++j) spoil(rip, span.from + 3 + 5880 * (int64_t)j, 1, (uint16_t)(0x0101 * j));
		CtdbSyndromes ours(toc, 8);
		ours.add(0, rip.data(), (size_t)n);
		return ctdb_plan_repair(ours, parity, doubts);
	};
	// Three errors leave two of the eight words to check them.
	CtdbRepair r = plan(3);
	EXPECT_TRUE(r.ok);
	EXPECT_EQ(r.unchecked, 0);
	ASSERT_EQ(r.fixes.size(), 3u);
	for (const CtdbFix& f : r.fixes) EXPECT_TRUE(f.checked);
	// Four leave none.
	r = plan(4);
	EXPECT_TRUE(r.ok);
	EXPECT_EQ(r.unchecked, 1);
	ASSERT_EQ(r.fixes.size(), 4u);
	for (const CtdbFix& f : r.fixes) EXPECT_FALSE(f.checked);
	// Unless the reading doubted two of the places: known, each costs half, and two are left again.
	std::vector<CtdbDoubt> two;
	for (int j = 5; j < 7; ++j) two.push_back({(span.from + 3 + 5880 * (int64_t)j) * 2 + 1, 0});
	r = plan(4, two);
	EXPECT_TRUE(r.ok);
	EXPECT_EQ(r.unchecked, 0);
	EXPECT_EQ(r.erased, 2);
	ASSERT_EQ(r.fixes.size(), 4u);
	for (const CtdbFix& f : r.fixes) EXPECT_TRUE(f.checked);
}

// A guess that is wrong is never kept. One column of the code with eight wrong words, seven of them
// flagged and the eighth given wrongly without a word, and a flag on a word there that is right:
// the parity's answer for the eight places flagged satisfies it and is wrong, as is every other
// answer it can give. Neither the disc's CRC nor the track's sums take one, so the track is as the
// drive read it, sample for sample: no third value anywhere. (No test offered a wrong guess: one
// that kept the first guess of each column unproven passed them all.)
TEST(RipJob, AGuessThatIsWrongIsNeverKept) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.gives_c2 = true;
	for (int s = 500; s < 570; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	d.faults[570] = {fake::Fault::Wrong, 1, false, 0, true, 3};
	d.faults[580] = {fake::Fault::Alarmed};
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair-wrong-guess");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_FALSE(r.repair.guessed) << r.log;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Accurate);
	EXPECT_NE(r.tracks[1].verdict, RipVerdict::Repaired) << r.log;
	EXPECT_NE(r.tracks[1].verdict, RipVerdict::Accurate) << r.log;
	EXPECT_EQ(r.tracks[1].repaired, 0);
	// The drive's reading: the left sample of frame 3 of each of the eight, its low byte changed.
	const int64_t from = (int64_t)tracks[1].start * 588;
	std::vector<uint8_t> read = d.truth(from, (int64_t)tracks[1].end * 588);
	for (int s = 500; s <= 570; s += 10) read[(size_t)((int64_t)s * 588 + 3 - from) * 4] ^= (uint8_t)(1 + s % 251);
	EXPECT_TRUE(decoded(r.tracks[1].file) == read) << "a guess was written into the track";
}

// The disc's CRC chooses among the guesses. One column of the code with six wrong words flagged,
// two right words flagged after them and a seventh wrong word flagged after those: all doubted
// alike, so the least trusted are the first in the disc. The parity's first guess, over the eight
// least trusted places, is wrong (the seventh error lies outside them); its next, over the first
// six with one error of its own to find, is the truth, and only that gives the entry's CRC for the
// disc. AccurateRip does not know the disc, so it is the disc's CRC that settles which. (No test
// had a first guess that was wrong and a later one right: a job that tried only the first guess
// of each column against the disc's CRC passed them all.)
TEST(RipJob, TheDiscsCrcPicksTheGuessThatIsRight) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.gives_c2 = true;
	for (int s = 500; s < 560; s += 10) d.faults[s] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	d.faults[560] = {fake::Fault::Alarmed};
	d.faults[570] = {fake::Fault::Alarmed};
	d.faults[580] = {fake::Fault::Wrong, 1, true, 0, true, 3};
	Databases db = databases_for(d, false, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair-second-guess");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(r.repair.done) << r.repair.said;
	EXPECT_TRUE(r.repair.guessed) << r.log;
	EXPECT_EQ(r.ctdb.matched, 0) << r.log;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Repaired) << r.log;
	EXPECT_EQ(r.tracks[1].repaired, 7);
	EXPECT_TRUE(decoded(r.tracks[1].file) == d.truth((int64_t)tracks[1].start * 588, (int64_t)tracks[1].end * 588)) << "the track is not the disc's";
	EXPECT_NE(r.repair.said.find("7 samples put right in 1 track"), std::string::npos) << r.repair.said;
	EXPECT_NE(r.repair.said.find("the disc's CRC agrees with the entry's"), std::string::npos) << r.repair.said;
}

// As on the real drive: an offset that is no whole sector, and a sector flagged at every read and
// given the same wrong way each time, in a track by itself and in a disc the parity reaches.
TEST(RipJob, AFlaggedSectorIsPutRightAtTheDrivesOffset) {
	for (const int offset : {0, 103, -667}) {
		fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
		d.offset = offset;
		d.gives_c2 = true;
		d.faults[805] = {fake::Fault::Wrong, 1.0, true};
		Databases db = databases_for(d, true, true, 16);
		RipOptions o;
		o.folder = rip_folder("rip-repair-offset");
		o.fetch = fetch_from(db);
		o.reading.most_rereads = 3;
		const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
		ASSERT_TRUE(r.ok) << r.problem;
		EXPECT_TRUE(r.repair.done) << "offset " << offset << ": " << r.repair.said;
		EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Repaired) << "offset " << offset << "\n" << r.log;
		const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
		// The last track, of which a drive whose offset is ahead cannot give the end: silence there.
		std::vector<uint8_t> truth = d.truth((int64_t)tracks[2].start * 588, (int64_t)tracks[2].end * 588);
		std::fill(truth.end() - std::max(offset, 0) * 4, truth.end(), 0);
		const std::vector<uint8_t> got = decoded(r.tracks[2].file);
		ASSERT_EQ(got.size(), truth.size());
		size_t first = 0;
		while (first < got.size() && got[first] == truth[first]) ++first;
		EXPECT_EQ(first, got.size()) << "offset " << offset << ": first difference at frame " << first / 4 << " of " << got.size() / 4;
	}
}

TEST(RipJob, ASectorNoDriveCanReadIsPutRightWithTheDatabasesParity) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.faults[520] = {fake::Fault::Unreadable};
	d.faults[521] = {fake::Fault::Wrong, 1, false};          // always the same wrong way: reading alone cannot tell
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 3;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(r.repair.tried);
	EXPECT_TRUE(r.repair.done) << r.repair.said;
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Repaired);
	EXPECT_EQ(r.tracks[2].verdict, RipVerdict::Accurate);
	EXPECT_TRUE(r.tracks[1].ar_match.accurate());
	EXPECT_EQ(r.tracks[1].ctdb_confidence, 5);
	EXPECT_EQ(r.ctdb.matched, 0);
	EXPECT_GT(r.tracks[1].repaired, 588);
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	EXPECT_EQ(decoded(r.tracks[1].file), d.truth((int64_t)tracks[1].start * 588, (int64_t)tracks[1].end * 588));
	EXPECT_NE(r.log.find("put right with the CUETools database's parity"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("2 of 3 tracks accurate, 1 repaired"), std::string::npos) << r.log;
	EXPECT_NE(r.log.find("No errors"), std::string::npos);
	// The samples kept for the repair are gone with it.
	for (const auto& e : std::filesystem::directory_iterator(r.folder)) EXPECT_EQ(e.path().filename().string().find(".arietta"), std::string::npos) << e.path();

	// Places the reading doubted count half: six sectors never given in one place of six rows
	// are six wrong words in each of their columns, where eight words of parity mend four errors
	// nobody knew of, or eight known places.
	fake::RipDrive known(fake::make_disc({300, 400, 350}, {}, 0, 27));
	for (int s = 500; s < 560; s += 10) known.faults[s] = {fake::Fault::Unreadable};
	o.folder = rip_folder("rip-repair-known");
	const RipReport k = rip_disc(known, traits_of(known), names_for(3), o);
	ASSERT_TRUE(k.ok) << k.problem;
	EXPECT_TRUE(k.repair.done) << k.repair.said;
	EXPECT_EQ(k.tracks[1].verdict, RipVerdict::Repaired);
	EXPECT_EQ(decoded(k.tracks[1].file), d.truth((int64_t)tracks[1].start * 588, (int64_t)tracks[1].end * 588));
	EXPECT_NE(k.log.find("samples the reading had doubted"), std::string::npos) << k.log;

	// More wrong than the parity can put right: nothing is changed, and the log says why.
	fake::RipDrive worse(fake::make_disc({300, 400, 350}, {}, 0, 27));
	for (int s = 500; s < 590; s += 10) worse.faults[s] = {fake::Fault::Unreadable};
	o.folder = rip_folder("rip-repair-not");
	const RipReport n = rip_disc(worse, traits_of(worse), names_for(3), o);
	ASSERT_TRUE(n.ok) << n.problem;
	EXPECT_TRUE(n.repair.tried);
	EXPECT_FALSE(n.repair.done);
	EXPECT_EQ(n.tracks[1].verdict, RipVerdict::Doubtful);
	EXPECT_NE(n.log.find("Mending with the CUETools database's parity: not done, more is wrong than the database's parity can put right, in 1176 of its 11760 columns"), std::string::npos) << n.log;
}

#ifndef _WIN32
// A disk that is full at whatever place of a track's file: the rip ends with the reason, and every
// file in its folder is whole (while the names and the picture went in nobody noticed, and tracks of
// which a third could be played were called right). The same for the cue sheet and the log.
TEST(RipJob, AFileThatDoesNotFitOnTheDiskIsNotCalledRight) {
	fake::RipDrive d(fake::make_disc({200, 150}, {}, 0, 21));
	RipNames names = names_for(2);
	names.picture = test_files::write_file("rip-full.jpg", test_files::jpeg_of(300000));
	RipOptions o;
	o.folder = rip_folder("rip-full");
	const RipReport good = rip_disc(d, traits_of(d), names, o);
	ASSERT_TRUE(good.ok) << good.problem;
	const uint64_t largest = std::max(fs::file_size(good.tracks[0].file), fs::file_size(good.tracks[1].file));
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (const uint64_t full : {(uint64_t)100, (uint64_t)1000, (uint64_t)100000, largest - 290000, largest - 150000, largest - 1, largest}) {
		SCOPED_TRACE(full);
		o.folder = rip_folder("rip-full");
		RipReport r;
		{
			const test_system::FullDisk disk(full);
			r = rip_disc(d, traits_of(d), names, o);
		}
		EXPECT_EQ(r.ok, full >= largest) << r.problem;
		EXPECT_EQ(r.ok, r.problem.empty());
		if (!fs::exists(o.folder)) continue;
		for (const auto& f : fs::recursive_directory_iterator(o.folder)) {
			if (!f.is_regular_file()) continue;
			const std::string name = f.path().filename().generic_string();
			EXPECT_FALSE(name.starts_with(".")) << name << " was left behind";
			if (f.path().extension() == ".log" && r.ok) { EXPECT_EQ(read_text(f.path().generic_string()), r.log); }
			if (f.path().extension() != ".flac") continue;
			const size_t i = name.starts_with("01") ? 0 : 1;
			EXPECT_TRUE(decoded(f.path().generic_string()) == d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << name << " is there and not whole";
			Tags tags;
			std::vector<Picture> pictures;
			ASSERT_TRUE(read_tags(f.path().generic_string(), tags, nullptr, &pictures));
			EXPECT_EQ(tags.title, "Song " + std::to_string(i + 1));
			EXPECT_EQ(pictures.size(), 1u);
		}
	}
}

// The disk full only when a track the databases' parity put right is written again: the file stays as
// it was read, and nothing says that it was mended.
TEST(RipJob, ARepairThatDoesNotFitOnTheDiskIsNotCalledDone) {
	fake::RipDrive d(fake::make_disc({300, 400, 350}, {}, 0, 27));
	d.faults[521] = {fake::Fault::Wrong, 1, false};
	Databases db = databases_for(d, true, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-repair-full");
	o.reading.most_rereads = 3;
	const RipFetch answers = fetch_from(db);
	std::unique_ptr<test_system::FullDisk> disk;
	o.fetch = [&](const std::string& url, std::string& body, std::string& why) {
		// (The parity is asked for once every track is written.)
		if (url.find("parity") != std::string::npos) disk = std::make_unique<test_system::FullDisk>(500000);
		return answers(url, body, why);
	};
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
	ASSERT_TRUE(disk) << "the parity was not asked for";
	disk.reset();
	EXPECT_FALSE(r.ok);
	EXPECT_FALSE(r.problem.empty());
	EXPECT_FALSE(r.repair.done) << r.repair.said;
	EXPECT_NE(r.tracks[1].verdict, RipVerdict::Repaired);
	EXPECT_EQ(r.tracks[1].repaired, 0);
	EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Accurate);
	// The file is what the log says it is.
	const std::vector<uint8_t> file = decoded(r.tracks[1].file);
	EXPECT_EQ(crc32_of(file.data(), file.size()), r.tracks[1].test_crc);
	EXPECT_EQ(r.log.find("repaired"), std::string::npos) << r.log;
	for (const auto& e : fs::directory_iterator(r.folder)) EXPECT_EQ(e.path().filename().string().find(".arietta"), std::string::npos) << e.path();
}
#endif

TEST(CtdbRepair, PlacesTheReadingDoubtedCountHalf) {
	fake::RipDrive d(fake::make_disc({400, 300, 350}, {}, 0, 31));
	const CdToc& toc = d.toc();
	const int64_t n = 1050 * 588;
	const std::vector<uint8_t> truth = d.truth(0, n);
	CtdbSyndromes right(toc, 8);
	right.add(0, truth.data(), (size_t)n);
	const std::string parity = right.parity();
	const CtdbSpan span = ctdb_span(toc);
	// Words of one column in rows 5, 6, ...: the frame span.from + 3 + 5880 * j, right channel.
	auto word = [&](int j) { return (span.from + 3 + 5880 * (int64_t)j) * 2 + 1; };
	auto rip_with = [&](int wrong) {
		std::vector<uint8_t> rip = truth;
		for (int j = 5; j < 5 + wrong; ++j) spoil(rip, span.from + 3 + 5880 * (int64_t)j, 1, (uint16_t)(0x0101 * j));
		return rip;
	};
	// The places doubted, each with its rank (0, the least trusted, where not given).
	auto plan = [&](const std::vector<uint8_t>& rip, const std::vector<int64_t>& words, const std::vector<int>& ranks = {}) {
		std::vector<CtdbDoubt> doubts;
		for (size_t i = 0; i < words.size(); ++i) doubts.push_back({words[i], i < ranks.size() ? ranks[i] : 0});
		CtdbSyndromes ours(toc, 8);
		ours.add(0, rip.data(), (size_t)n);
		CtdbRepair r = ctdb_plan_repair(ours, parity, doubts);
		std::vector<uint8_t> mended = rip;
		for (const CtdbFix& f : r.fixes) spoil(mended, f.frame, f.channel, f.error);
		return std::pair{r, mended == truth};
	};
	// Six wrong in one column: beyond four errors, within eight words of parity for six known
	// places and two words over to check the answer.
	const std::vector<uint8_t> six = rip_with(6);
	EXPECT_FALSE(plan(six, {}).first.ok);
	EXPECT_EQ(plan(six, {}).first.beyond, 1);
	std::vector<int64_t> all;
	for (int j = 5; j < 11; ++j) all.push_back(word(j));
	auto [r, exact] = plan(six, all);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	EXPECT_EQ(r.erased, 6);
	// Four known and one nobody knew of, with two words over to check: 4 + 2 * 1 + 2 = 8. Two
	// nobody knew of would not do.
	std::tie(r, exact) = plan(rip_with(5), std::vector<int64_t>(all.begin(), all.begin() + 4));
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	EXPECT_EQ(r.erased, 4);
	EXPECT_FALSE(plan(six, std::vector<int64_t>(all.begin(), all.begin() + 4)).first.ok);
	// Places doubted that were right: with all eight nothing is left to check, so the least
	// trusted six are tried, and they are the six wrong ones.
	std::vector<int64_t> more = all;
	more.push_back(word(30));
	more.push_back(word(31));
	std::tie(r, exact) = plan(six, more);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	// Too many doubted to use (four nobody knew of, and five doubted places): the decoder tries
	// without them, and four errors are within reach of that.
	const std::vector<uint8_t> four = rip_with(4);
	std::vector<int64_t> wide;
	for (int j = 30; j < 35; ++j) wide.push_back(word(j));
	std::tie(r, exact) = plan(four, wide);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	EXPECT_EQ(r.erased, 0);
	// Ten places doubted, more than the eight words of parity, of which the six least trusted
	// are the six wrong: the decoder tries the least trusted.
	std::vector<int64_t> ten = all;
	std::vector<int> ranks(6, 1);
	for (int j : {20, 21, 22, 23}) {
		ten.push_back(word(j));
		ranks.push_back(3);
	}
	std::tie(r, exact) = plan(six, ten, ranks);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	// The same places all as little trusted: the earlier rows come first, here the six wrong
	// ones, and two right ones make eight.
	std::tie(r, exact) = plan(six, ten);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	// As on a real disc: two wrong in a column that other tracks' damage fills with eight doubted
	// places, all of them right. Taken first, those eight left nothing to check the answer, and
	// it was eight wrong fixes; the parity alone finds the two.
	std::vector<int64_t> others;
	for (int j = 40; j < 48; ++j) others.push_back(word(j));
	std::tie(r, exact) = plan(rip_with(2), others);
	EXPECT_TRUE(r.ok) << r.why;
	EXPECT_TRUE(exact);
	EXPECT_EQ(r.fixes.size(), 2u);
	EXPECT_EQ(r.erased, 0);
	// Nine wrong, all known: more than eight.
	std::vector<int64_t> nine;
	for (int j = 5; j < 14; ++j) nine.push_back(word(j));
	std::tie(r, exact) = plan(rip_with(9), nine);
	EXPECT_FALSE(r.ok);
	EXPECT_EQ(r.beyond, 1);
	EXPECT_TRUE(r.fixes.empty()) << "that column's";
}

// A column beyond reach with two words of the parity over to check an answer, within it with
// none: the answer is given as a guess, and only where few columns are beyond reach.
TEST(CtdbRepair, AGuessWhereNothingIsLeftToCheckIt) {
	fake::RipDrive d(fake::make_disc({400, 300, 350}, {}, 0, 31));
	const CdToc& toc = d.toc();
	const int64_t n = 1050 * 588;
	const std::vector<uint8_t> truth = d.truth(0, n);
	CtdbSyndromes right(toc, 8);
	right.add(0, truth.data(), (size_t)n);
	const std::string parity = right.parity();
	const CtdbSpan span = ctdb_span(toc);
	auto frame = [&](int column, int j) { return span.from + column + 5880 * (int64_t)j; };
	std::vector<uint8_t> rip = truth;
	std::vector<CtdbDoubt> doubts;
	for (int j = 5; j < 12; ++j) {
		spoil(rip, frame(3, j), 1, (uint16_t)(0x0101 * j));
		doubts.push_back({frame(3, j) * 2 + 1, 1});
	}
	CtdbSyndromes ours(toc, 8);
	ours.add(0, rip.data(), (size_t)n);
	const CtdbRepair r = ctdb_plan_repair(ours, parity, doubts);
	EXPECT_FALSE(r.ok);
	EXPECT_EQ(r.beyond, 1);
	ASSERT_FALSE(r.guesses.empty());
	EXPECT_EQ(r.guesses[0].column, 7);
	std::vector<uint8_t> mended = rip;
	for (const CtdbFix& f : r.guesses[0].fixes) spoil(mended, f.frame, f.channel, f.error);
	EXPECT_TRUE(mended == truth);
	// Without the doubted places nothing to guess from; with more columns beyond reach than are
	// guessed at, no guesses.
	EXPECT_TRUE(ctdb_plan_repair(ours, parity).guesses.empty());
	std::vector<uint8_t> many = rip;
	std::vector<CtdbDoubt> more = doubts;
	for (int c = 10; c < 10 + kCtdbMostGuessedColumns; ++c)
		for (int j = 5; j < 12; ++j) {
			spoil(many, frame(c, j), 0, (uint16_t)(0x0303 * j + c));
			more.push_back({frame(c, j) * 2, 1});
		}
	CtdbSyndromes worse(toc, 8);
	worse.add(0, many.data(), (size_t)n);
	const CtdbRepair w = ctdb_plan_repair(worse, parity, more);
	EXPECT_EQ(w.beyond, kCtdbMostGuessedColumns + 1);
	EXPECT_TRUE(w.guesses.empty());
}

// The first guess of a column wrong and a later one right: six wrong words doubted least, two
// right ones doubted next, one wrong word doubted most. Over the eight least trusted places the
// parity's answer must be wrong (the ninth error lies outside them); over the six least trusted,
// with one error of its own to find, it is the truth. So each column offers more than its first
// guess, for the disc's CRC or the track's sums to choose from (no test had a wrong first guess).
TEST(CtdbRepair, TheFirstGuessWrongAndALaterOneRight) {
	fake::RipDrive d(fake::make_disc({400, 300, 350}, {}, 0, 31));
	const CdToc& toc = d.toc();
	const int64_t n = 1050 * 588;
	const std::vector<uint8_t> truth = d.truth(0, n);
	CtdbSyndromes right(toc, 8);
	right.add(0, truth.data(), (size_t)n);
	const std::string parity = right.parity();
	const CtdbSpan span = ctdb_span(toc);
	auto frame = [&](int column, int j) { return span.from + column + 5880 * (int64_t)j; };
	std::vector<uint8_t> rip = truth;
	std::vector<CtdbDoubt> doubts;
	for (int j = 5; j < 11; ++j) {
		spoil(rip, frame(3, j), 1, (uint16_t)(0x0101 * j));
		doubts.push_back({frame(3, j) * 2 + 1, 0});
	}
	for (int j : {12, 13}) doubts.push_back({frame(3, j) * 2 + 1, 1});
	spoil(rip, frame(3, 20), 1, 0x2222);
	doubts.push_back({frame(3, 20) * 2 + 1, 2});
	CtdbSyndromes ours(toc, 8);
	ours.add(0, rip.data(), (size_t)n);
	const CtdbRepair r = ctdb_plan_repair(ours, parity, doubts);
	EXPECT_FALSE(r.ok);
	ASSERT_EQ(r.beyond, 1);
	ASSERT_GE(r.guesses.size(), 2u);
	const auto mends = [&](const CtdbGuess& g) {
		std::vector<uint8_t> mended = rip;
		for (const CtdbFix& f : g.fixes) spoil(mended, f.frame, f.channel, f.error);
		return mended == truth;
	};
	EXPECT_FALSE(mends(r.guesses[0]));
	EXPECT_TRUE(std::any_of(r.guesses.begin() + 1, r.guesses.end(), mends)) << "no later guess is the truth";
}

// On a real drive with a disc of music in it (ARIETTA_TEST_CD_DRIVE=/dev/sr0; silent, it only
// reads): what the drive cannot read is not given as read. libcdio's Windows driver up to 2.4.0
// said every command the system passed on had succeeded and handed over its buffer as it was,
// so a sector past the end of the disc came as silence (under Wine) or as whatever lay in
// memory; the drive's own answer is now looked at. Run under Wine with the drive reached, this
// is how the Windows build is checked.
TEST(Rip, WhatTheDriveCannotReadIsNotGivenAsRead) {
	const char* device = std::getenv("ARIETTA_TEST_CD_DRIVE");
	if (!device) GTEST_SKIP() << "set ARIETTA_TEST_CD_DRIVE to a drive with a disc of music in it";
	std::string why;
	auto drive = open_rip_drive(device, &why);
	ASSERT_TRUE(drive) << why;
	const int32_t end = drive->toc().leadout;
	std::vector<uint8_t> audio(kCdSectorBytes * 2), pointers(kCdC2Bytes * 2);
	uint8_t q[24];
	EXPECT_TRUE(drive->read_audio(end - 1, 1, audio.data(), nullptr, nullptr, &why)) << why;
	EXPECT_FALSE(drive->read_audio(end + 300, 1, audio.data(), nullptr, nullptr, nullptr));
	EXPECT_FALSE(drive->read_audio(449000, 2, audio.data(), pointers.data(), q, nullptr));
	EXPECT_FALSE(drive->read_q(449000, q));
	// A read that fails leaves nothing behind for the next.
	EXPECT_TRUE(drive->read_audio(0, 2, audio.data(), pointers.data(), nullptr, &why)) << why;
}

// --- Found by review, each kept by its name (2026-12-23) -----------------------------------------------

// Silence after seconds, and the same silence at once when the same sector is asked for again: that comes from the
// drive's memory, whatever is thought of its cache, and proves nothing. No database covers a disc's first sectors.
TEST(RipJob, SilenceGivenAgainFromTheDrivesMemoryIsNoProof) {
	using fake::Lie;
	for (const bool caches : {false, true}) {
		SCOPED_TRACE(caches);
		fake::LiarDrive d(fake::long_disc({1000, 2500}, {0, 0}, 0, 3), 1);
		d.repeats = true;
		d.lies = {{.what = Lie::Refuse, .form = Lie::Blocks, .from = 0, .to = 1}, {.what = Lie::StallSilence, .form = Lie::Singles, .from = 0, .to = 4}};
		Databases db = databases_for(d, true, false);
		RipOptions o;
		o.folder = rip_folder("rip-from-memory");
		o.fetch = fetch_from(db);
		DriveTraits t = traits_of(d);
		t.caches = caches;
		const RipReport r = rip_disc(d, t, names_for(2), o);
		ASSERT_TRUE(r.ok) << r.problem;
		ASSERT_EQ(r.tracks.size(), 2u);
		EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Doubtful);
		std::set<int32_t> named;
		for (const Suspect& s : r.tracks[0].suspects)
			if (!s.settled) named.insert(s.lsn);
		EXPECT_EQ(named, (std::set<int32_t>{0, 1, 2, 3}));
		EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Accurate);
	}
}

// A way refused for what it gives with the Q is not asked for with the Q again: neither for blocks nor for sectors
// by themselves.
TEST(RipJob, AWayRefusedWithItsQIsNotUsedWithIt) {
	using Way = arietta::ReadWay;
	fake::RipDrive d(fake::make_disc({2000, 1500}));
	d.gives_c2 = true;
	d.crawl_from = 600;
	d.crawls = [](const Way& w, int, bool c2, bool) { return c2 && w.c2 == 294; };
	int asked = 0;
	d.spoils = [&](const Way& w, int, bool c2, bool q) {
		const bool so = c2 && q && w.c2 == 296;
		asked += so;
		return so;
	};
	Databases db;                      // nothing
	RipOptions o;
	o.folder = rip_folder("rip-refused-q");
	o.fetch = fetch_from(db);
	o.read_once = [] { return true; };
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	const std::vector<CdAudioTrack> tracks = cd_audio_tracks(d.toc());
	for (size_t i = 0; i < 2; ++i) EXPECT_TRUE(decoded(r.tracks[i].file) == d.truth((int64_t)tracks[i].start * 588, (int64_t)tracks[i].end * 588)) << i << r.log;
	EXPECT_LE(asked, 12);              // the trials
}

// Music before track 1 that came once as silence, flagged, is there when it is asked for again; where it never
// comes, no more of it is said to be missing than there is.
TEST(RipJob, HiddenMusicFirstGivenAsSilenceIsKept) {
	using fake::Lie;
	fake::LiarDrive d(fake::long_disc({500, 3500}, {0, 0}, 200, 5), 1);
	d.lies = {{.what = Lie::FlaggedSilence, .from = 0, .to = 200, .times = 1}};
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-hidden-later");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, traits_of(d), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	ASSERT_EQ(r.tracks.size(), 3u) << r.log;
	EXPECT_EQ(r.tracks[0].number, 0);
	EXPECT_TRUE(decoded(r.tracks[0].file) == d.truth(0, 200 * 588));
	EXPECT_EQ(r.pregap_unread, 0);

	fake::LiarDrive never(fake::long_disc({500, 3500}, {0, 0}, 200, 5), 1);
	never.offset = 6;
	never.lies = {{.what = Lie::Refuse, .from = 0, .to = 201}};
	Databases db2 = databases_for(never);
	o.folder = rip_folder("rip-hidden-never");
	o.fetch = fetch_from(db2);
	const RipReport n = rip_disc(never, traits_of(never), names_for(2), o);
	ASSERT_TRUE(n.ok) << n.problem;
	EXPECT_EQ(n.tracks.size(), 2u);
	EXPECT_EQ(n.pregap_unread, 200);
	EXPECT_NE(n.log.find("200 of the 200 sectors before track 1"), std::string::npos) << n.log;
}

// Whether to stop is asked before every command: copying, emptying the drive's memory, looking whether that did, reading
// again and settling, whatever moment it is asked at.
TEST(Rip, AStoppedReaderAsksTheDriveForNothingMore) {
	using fake::Lie;
	const auto read = [](int64_t stop_after) {
		fake::LiarDrive d(fake::long_disc({1500, 1500}, {0, 0}, 0, 1234), 22);
		d.cache = 400;
		d.lies = {{.what = Lie::Noise, .from = 700, .to = 702, .times = 2}, {.what = Lie::StallSilence, .from = 1100, .to = 1101, .times = 3}, {.what = Lie::Refuse, .from = 300, .to = 301}};
		DriveTraits t = traits_of(d);
		t.tried = t.begun = false;
		t.cache_sectors = 64;
		arietta::ReadOptions o;
		o.progress = [&](int64_t, int64_t) { return d.commands < stop_after; };
		SecureReader r(d, t, 0, (int64_t)1500 * 588, o);
		const bool through = r.copy() && r.test() && r.settle();
		return std::pair{through, d.commands};
	};
	const auto [through, all] = read(INT64_MAX);
	EXPECT_TRUE(through);
	ASSERT_GT(all, 100);
	for (int64_t after = 1; after < all; after += 1 + all / 150) {
		const auto [went_on, commands] = read(after);
		EXPECT_FALSE(went_on) << after;
		EXPECT_EQ(commands, after);
	}
}

// A stretch the drive takes seconds over, sector by sector, and never gives: it costs minutes, not a quarter of an
// hour, and whether to stop is asked between any two reads.
TEST(RipJob, SectorsThatNeverComeCostMinutesAndStopIsHeardBetweenThem) {
	using fake::Lie;
	for (const int bad : {4, 16}) {
		SCOPED_TRACE(bad);
		fake::LiarDrive d(fake::long_disc({2000, 2500}, {0, 0}, 0, 7), 1);
		d.lies = {{.what = Lie::Refuse, .form = Lie::Blocks, .from = 1008, .to = 1008 + bad}, {.what = Lie::StallSilence, .form = Lie::Singles, .from = 1008, .to = 1008 + bad}};
		Databases db;                      // nothing
		RipOptions o;
		o.folder = rip_folder("rip-never");
		o.fetch = fetch_from(db);
		const double began = d.clock();
		double looked = began, held = 0;
		const RipReport r = rip_disc(d, traits_of(d), names_for(2), o, [&](const RipProgress&) {
			held = std::max(held, d.clock() - looked);
			looked = d.clock();
			return true;
		});
		ASSERT_TRUE(r.ok) << r.problem;
		EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Doubtful);
		std::printf("%d sectors: %.0f s, held %.1f s\n", bad, d.clock() - began, held);
		EXPECT_LT(held, 10);
		EXPECT_LT(d.clock() - began, 60 + bad * 60);
	}
}

// A disc that fits into the drive's memory whole: nothing empties it, so what comes again is no second reading, and is not
// said to be one.
TEST(RipJob, ADiscThatFitsIntoTheDrivesMemoryIsNotReadTwice) {
	using fake::Lie;
	fake::LiarDrive d(fake::long_disc({500, 350}, {0, 0}, 0, 3), 1);
	d.gives_c2 = d.gives_q = false;
	d.cache = 1200;
	d.lies = {{.what = Lie::Noise, .from = 1, .to = 2, .times = 1}};
	for (const bool ar : {true, false}) {
		SCOPED_TRACE(ar);
		Databases db = databases_for(d, ar, false, 0);
		RipOptions o;
		o.folder = rip_folder("rip-brief");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		const DriveTraits t = arietta::prepare_drive(d, "", o.fetch);
		const RipReport r = rip_disc(d, t, names_for(2), o);
		ASSERT_TRUE(r.ok) << r.problem;
		for (const RipTrack& track : r.tracks) {
			EXPECT_EQ(track.verdict, RipVerdict::ReadOnce) << r.log;
			// (What no sum covers: the first track's first sectors and the last one's last.)
			if (ar) EXPECT_LE(track.unconfirmed.size(), 6u);
			else EXPECT_EQ(track.unconfirmed.size(), (size_t)(track.end - track.start));
		}
		if (decoded(r.tracks[0].file) != d.truth(0, 500 * 588)) EXPECT_EQ(std::count(r.tracks[0].unconfirmed.begin(), r.tracks[0].unconfirmed.end(), 1), 1) << r.log;
		EXPECT_NE(r.log.find("read once for certain: the second reading was the same, and may have come from the drive's memory, which this disc is too short to empty"), std::string::npos) << r.log;
		EXPECT_EQ(r.log.find("alike"), std::string::npos) << r.log;
		d.lies = {{.what = Lie::Noise, .from = 1, .to = 2, .times = 1}};
	}
}

// Two answers from its memory, one of them late (the computer was busy): no second reading for that.
TEST(RipJob, OneLateAnswerDoesNotMakeAReadingFromTheMemoryASecondOne) {
	using fake::Lie;
	for (const bool late : {false, true}) {
		SCOPED_TRACE(late);
		fake::LiarDrive d(fake::long_disc({1200, 12000}, {0, 0}, 0, 3), 1);
		d.gives_c2 = d.gives_q = false;
		d.cache = 1800;
		d.partly = true;
		d.readahead = 3;
		d.lies = {{.what = Lie::Noise, .from = 0, .to = 1, .times = 1}};
		int at_4 = 0;
		if (late) d.dawdles = [&](int32_t lsn, int) { return lsn == 4 && ++at_4 == 2 ? 0.020 : 0.0; };
		Databases db = databases_for(d, true, false);
		RipOptions o;
		o.folder = rip_folder("rip-late");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		DriveTraits t = traits_of(d);
		t.cache_sectors = 64;
		t.way.sectors = 1;
		t.way.c2 = 0;
		const RipReport r = rip_disc(d, t, names_for(2), o);
		ASSERT_TRUE(r.ok) << r.problem;
		if (decoded(r.tracks[0].file) == d.truth(0, 1200 * 588)) continue;
		EXPECT_NE(r.tracks[0].verdict, RipVerdict::Accurate) << r.log;
		EXPECT_NE(r.tracks[0].verdict, RipVerdict::Agreed) << r.log;
	}
}

// The databases may contradict each other. What one of them proved is not changed for the other's word, also where the
// track counts as read once for its ends, which no sum covers.
TEST(RipJob, WhatOneDatabaseProvedTheOthersParityDoesNotChange) {
	const fake::RipDisc disc = fake::long_disc({500, 350}, {0, 0}, 0, 3);
	fake::LiarDrive d(disc, 1);
	d.gives_c2 = d.gives_q = false;
	d.cache = 1200;
	fake::RipDisc other_disc = disc;
	std::fill_n(other_disc.program.begin() + 200 * 2352, 2352, 0);
	fake::LiarDrive other(other_disc, 1);
	Databases db = databases_for(other, false, true, 8);
	db.ar = databases_for(d, true, false).ar;
	RipOptions o;
	o.folder = rip_folder("rip-contradiction");
	o.as = EncodeAs::Wav;
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, arietta::prepare_drive(d, "", o.fetch), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_TRUE(decoded(r.tracks[0].file) == d.truth(0, 500 * 588)) << r.log;
	EXPECT_TRUE(r.tracks[0].ar_match.accurate()) << r.log;
	EXPECT_NE(r.tracks[0].verdict, RipVerdict::Repaired) << r.log;
}

// And a track put right is only called accurate as far as the sums reach.
TEST(RipJob, WhatWasReadOnceStaysSoWhenTheRestIsPutRight) {
	using fake::Lie;
	fake::LiarDrive d(fake::long_disc({500, 350}, {0, 0}, 0, 3), 1);
	d.gives_c2 = d.gives_q = false;
	d.cache = 1200;
	d.lies = {{.what = Lie::Noise, .from = 1, .to = 2, .times = 1}, {.what = Lie::Noise, .from = 200, .to = 201, .times = 1}};
	Databases db = databases_for(d, false, true, 8);
	RipOptions o;
	o.folder = rip_folder("rip-put-right-but");
	o.as = EncodeAs::Wav;
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, arietta::prepare_drive(d, "", o.fetch), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	const RipTrack& t = r.tracks[0];
	EXPECT_GT(t.repaired, 0) << r.log;
	EXPECT_EQ(t.verdict, RipVerdict::Mended) << r.log;
	EXPECT_LE(t.unconfirmed.size(), 12u) << r.log;
	EXPECT_EQ(std::count(t.unconfirmed.begin(), t.unconfirmed.end(), 1), 1) << r.log;
	std::vector<uint8_t> kept = decoded(t.file), truth = d.truth(0, 500 * 588);
	ASSERT_EQ(kept.size(), truth.size());
	EXPECT_TRUE(std::equal(kept.begin() + 2 * 2352, kept.end(), truth.begin() + 2 * 2352));
}

// Silence before track 1 that came again from the drive's memory is not known to be silence.
TEST(RipJob, SilenceBeforeTheFirstTrackThatCameAgainFromTheMemoryIsSaid) {
	using fake::Lie;
	fake::LiarDrive d(fake::long_disc({500, 350}, {0, 0}, 90, 3), 1);
	d.gives_c2 = d.gives_q = false;
	d.cache = 1200;
	for (int s = 0; s < 90; ++s) d.lies.push_back({.what = Lie::FlaggedSilence, .from = s, .to = s + 1, .times = 1});
	RipOptions o;
	o.folder = rip_folder("rip-silence-once");
	o.as = EncodeAs::Wav;
	const RipReport r = rip_disc(d, arietta::prepare_drive(d, "", o.fetch), names_for(2), o);
	ASSERT_TRUE(r.ok) << r.problem;
	if (r.tracks.front().number != 0) EXPECT_EQ(r.pregap_unread, 90) << r.log;
}

// A drive that takes as long to answer from its memory as others over the disc, or as little as any, and is taken for one
// that keeps less than it does: the last sector, wrong where it was first read and in its memory from then on, is never
// proved by being given again.
TEST(RipJob, HowSlowlyADriveAnswersSaysNothingOfWhereItsAnswerComesFrom) {
	using fake::Lie;
	for (const double answers : {0.0003, 0.0005, 0.003, 0.0048, 0.006, 0.012, 0.03})
		for (const int cache : {400, 1200, 3000, 4800})
			for (const bool known : {true, false}) {
				SCOPED_TRACE(std::to_string(answers * 1000) + " ms, keeps " + std::to_string(cache) + (known ? ", in the databases" : ""));
				fake::LiarDrive d(fake::long_disc({3200, 3200}, {0, 0}, 0, 1234), 22);
				d.reads_past_end = d.gives_c2 = d.gives_q = false;
				d.partly = true;
				d.cache = cache;
				d.answers = answers;
				d.lies = {{.what = Lie::Noise, .from = 6399, .to = 6400, .after = 3000, .times = 1}};
				Databases db = databases_for(d, known, known);
				RipOptions o;
				o.folder = rip_folder("rip-slow-answers");
				o.as = EncodeAs::Wav;
				o.fetch = fetch_from(db);
				DriveTraits t = traits_of(d);
				t.tried = false;
				t.cache_sectors = 64;
				const RipReport r = rip_disc(d, t, names_for(2), o);
				ASSERT_TRUE(r.ok) << r.problem;
				const RipTrack& last = r.tracks.back();
				if (decoded(last.file) == d.truth(3200 * 588, 6400 * 588)) continue;
				// (Named as read once, or as one that came two ways and never settled.)
				EXPECT_TRUE(std::count(last.unconfirmed.begin(), last.unconfirmed.end(), 6399) == 1 || std::any_of(last.suspects.begin(), last.suspects.end(), [](const Suspect& x) { return x.lsn == 6399 && !x.settled; })) << r.log;
				EXPECT_NE(last.verdict, RipVerdict::Accurate);
				EXPECT_NE(last.verdict, RipVerdict::Agreed);
			}
}

// A clean disc of any length on a drive with a memory of any size and answers of any slowness: never doubtful, and
// hardly longer over than reading it twice takes. Where the disc is too short to empty that memory it is read once
// for certain, and said to be; else it is read twice.
TEST(RipJob, ACleanDiscHoweverShortIsNeitherSlowNorDoubtful) {
	for (const double answers : {0.0005, 0.006})
		for (const int tracks : {1, 2, 6})
			for (const int total : {1200, 2400, 4500, 9000})
				for (const int cache : {0, 64, 400, 900, 1800, 3600}) {
					SCOPED_TRACE(std::to_string(tracks) + " tracks, " + std::to_string(total) + " sectors, keeps " + std::to_string(cache) + ", answers in " + std::to_string(answers * 1000) + " ms");
					fake::LiarDrive d(fake::long_disc(std::vector<int>((size_t)tracks, total / tracks), std::vector<int>((size_t)tracks, 0), 0, 1234), 22);
					d.cache = cache;
					d.partly = true;
					d.answers = answers;
					Databases db;
					RipOptions o;
					o.folder = rip_folder("rip-clean-and-short");
					o.as = EncodeAs::Wav;
					o.fetch = fetch_from(db);
					DriveTraits t = arietta::prepare_drive(d, "", o.fetch);
					t.offset_known = true;
					const double began = d.clock();
					const int64_t commands = d.commands;
					const RipReport r = rip_disc(d, t, names_for(tracks), o);
					ASSERT_TRUE(r.ok) << r.problem;
					for (const RipTrack& track : r.tracks) {
						EXPECT_TRUE(track.verdict == RipVerdict::Agreed || track.verdict == RipVerdict::ReadOnce) << r.log;
						if (total >= 2 * cache + 1200) EXPECT_EQ(track.verdict, RipVerdict::Agreed) << r.log;
						EXPECT_EQ(track.verdict == RipVerdict::ReadOnce, !track.unconfirmed.empty());
					}
					// Reading it twice, a second a track for finding its way, and once more to empty the memory.
					const double twice = 2 * (total / 75.0 / 24 + (total / 16.0) * answers) * (cache == 0 ? 3 : 1);
					EXPECT_LT(d.clock() - began, 2.5 * twice + 2 + tracks + (double)(d.commands - commands) * 0.0002) << r.log;
				}
}

// A drive that keeps more than it is taken for, and gives of a read what it has and the rest from the disc: such a read
// takes the disc's time, though the last sector of the disc, which no sum covers, came from its memory with its fault.
TEST(RipJob, AMemoryLargerThanItIsTakenForIsFoundOut) {
	using fake::Lie;
	struct Case {
		int keeps, taken_for;
	};
	for (const auto& [keeps, taken_for] : {Case{192, 64}, Case{200, 64}, Case{1210, 0}, Case{2100, 256}, Case{3600, 1024}})
		for (const bool refreshes : {false, true}) {
			SCOPED_TRACE(std::to_string(keeps) + " taken for " + std::to_string(taken_for) + (refreshes ? ", refreshed" : ""));
			fake::LiarDrive d(fake::long_disc({8000, 8000}, {0, 0}, 0, 1234), 22);
			d.reads_past_end = d.gives_c2 = d.gives_q = false;
			d.partly = true;
			d.refreshes = refreshes;
			d.cache = keeps;
			d.lies = {{.what = Lie::Noise, .from = 15999, .to = 16000, .after = 4500, .times = 1}};      // (at the first reading of track 2: what the drive reads ahead is not counted)
			Databases db = databases_for(d, true, true);
			RipOptions o;
			o.folder = rip_folder("rip-larger-memory");
			o.as = EncodeAs::Wav;
			o.fetch = fetch_from(db);
			DriveTraits t = traits_of(d);
			t.tried = false;
			t.caches = taken_for > 0;
			t.cache_sectors = taken_for;
			const RipReport r = rip_disc(d, t, names_for(2), o);
			ASSERT_TRUE(r.ok) << r.problem;
			EXPECT_EQ(r.tracks[1].verdict, RipVerdict::Accurate) << r.log;
			EXPECT_TRUE(decoded(r.tracks[1].file) == d.truth(8000 * 588, 16000 * 588));
			EXPECT_FALSE(r.traits.untimed);
		}
}

// One answer from its memory that came late made the memory smaller than it is, for this rip and all after it.
TEST(Rip, AnAnswerThatComesLateIsNoMeasureOfTheMemory) {
	for (const int late_at : {32, 64, 128}) {
		SCOPED_TRACE(late_at);
		fake::LiarDrive d(fake::long_disc({3000, 3000}, {0, 0}, 0, 4), 1);
		d.cache = 256;
		int32_t x = -1, before = -1;
		int late = 0;
		d.dawdles = [&](int32_t lsn, int count) {
			if (x < 0) x = lsn;
			const bool back = count == 1 && lsn == x && before == x + late_at + 1 && late == 0;
			late += back;
			before = lsn + count;
			return back ? 0.008 : 0.0;
		};
		bool caches = false;
		int sectors = 0;
		ASSERT_TRUE(measure_cache(d, caches, sectors));
		EXPECT_EQ(late, 1);
		EXPECT_TRUE(caches);
		EXPECT_GE(sectors, 256);
		EXPECT_LE(sectors, 512);
	}
}

// What it costs to be sure of the drive's memory, in the time of a drive with nothing wrong: next to nothing where the
// databases prove the tracks (the ends of the disc alone are read twice), and little where every track is read again.
TEST(Rip, ToBeSureOfTheMemoryCostsACleanDiscLittle) {
	for (const bool proven : {true, false}) {
		fake::LiarDrive d(fake::long_disc({4000, 4000, 4000, 4000, 4000, 4000}, {0, 0, 0, 0, 0, 0}, 0, 77), 1);
		d.cache = 900;
		Databases db;
		if (proven) db = databases_for(d, true, true);
		RipOptions o;
		o.folder = rip_folder("rip-clean-cost");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		const DriveTraits t = arietta::prepare_drive(d, "", o.fetch);
		const double began = d.clock();
		const int64_t read_before = d.disc_sectors;
		const RipReport r = rip_disc(d, t, names_for(6), o);
		ASSERT_TRUE(r.ok) << r.problem;
		for (const RipTrack& track : r.tracks) EXPECT_EQ(track.verdict, proven ? RipVerdict::Accurate : RipVerdict::Agreed);
		const double took = d.clock() - began;
		std::printf("%s: %.1f s, %lld sectors read of a disc of 24,000\n", proven ? "proven" : "read twice", took, (long long)(d.disc_sectors - read_before));
		EXPECT_LT(took, proven ? 30 : 60);
	}
}

// A scratch comes round at every turn, nine or ten sectors on: the blocks its sectors are read again with lie over one
// another, and the second comes at once from what was read for the first. The drive keeps no more for that.
TEST(Rip, BlocksThatLieOverOneAnotherAreNoSignOfALargerMemory) {
	for (const bool c2 : {true, false}) {
		SCOPED_TRACE(c2);
		fake::RipDrive d(fake::make_disc({6000, 6000, 6000, 6000}, {}, 0, 17));
		d.cache = 60;
		d.gives_c2 = c2;
		d.spoils = [](const ReadWay&, int count, bool, bool) { return count == 1; };       // (so they are asked for in blocks)
		for (int32_t at = 6500; at < 9500; at += 9 + at % 2) d.faults[at] = {fake::Fault::Flaky, 0.6, c2};
		DriveTraits t = arietta::prepare_drive(d, "", nullptr);
		ASSERT_TRUE(t.tried);
		ASSERT_TRUE(t.caches);
		const int measured = t.cache_sectors;
		EXPECT_LE(measured, 128);
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, t, from, to);
		const int64_t before = d.disc_sectors;
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		ASSERT_TRUE(r.settle());
		EXPECT_EQ(r.audio(), d.truth(from, to));
		EXPECT_EQ(r.traits().cache_sectors, measured);
		EXPECT_FALSE(r.traits().untimed);
		EXPECT_LT(d.disc_sectors - before, 30000);
		EXPECT_GT(r.traits().memory_sure, 0);
	}
}

// 0.6.2 kept a memory of 4800 sectors for a drive with next to none (see above): the next rip measures it again.
TEST(RipDrives, AMemoryThatWasNeverMeasuredIsMeasuredAtTheNextRip) {
	fake::RipDrive d(fake::make_disc({6000, 6000, 6000}, {}, 0, 19));
	d.cache = 60;
	d.gives_c2 = true;
	const std::string memory = rip_folder("rip-memory") + "/drives.txt";
	DriveTraits t = arietta::prepare_drive(d, "", nullptr);
	const int measured = t.cache_sectors;
	ASSERT_GT(measured, 0);
	for (const int kept : {4800, 1200, measured}) {
		t.cache_sectors = kept;
		arietta::remember_drive(memory, d.identity(), t);
		std::string how;
		const DriveTraits again = arietta::prepare_drive(d, memory, nullptr, &how);
		EXPECT_EQ(how, "as found at an earlier rip");
		EXPECT_EQ(again.cache_sectors, measured) << kept;
		EXPECT_TRUE(again.caches);
	}
}

// A drive whose trial found no music to measure by is read plainly, and a way that was tried is always asked for as many
// sectors as it was tried with.
TEST(RipJob, NoWayIsUsedThatWasNotTried) {
	using fake::Lie;
	for (const int length : {0, 4, 12}) {
		SCOPED_TRACE(length);
		fake::RipDisc disc = fake::long_disc({500, 6000}, {0, 0}, 0, 4);
		if (length == 0)
			for (int k = 0; k < 65; ++k) std::fill_n(disc.program.begin() + (ptrdiff_t)std::min(6400, 6500 * k / 64) * 2352, 98 * 2352, 0);
		fake::LiarDrive d(disc, 1);
		d.lies = {{.what = Lie::Spoil, .form = length ? Lie::OfLength : Lie::In294, .from = -200, .to = 6700, .length = length}};
		Databases db;
		RipOptions o;
		o.folder = rip_folder("rip-untried");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		const DriveTraits t = arietta::prepare_drive(d, "", o.fetch);
		EXPECT_EQ(t.tried, length > 0);
		const RipReport r = rip_disc(d, t, names_for(2), o);
		ASSERT_TRUE(r.ok) << r.problem;
		EXPECT_EQ(r.tracks[0].verdict, RipVerdict::Agreed) << r.log;
		EXPECT_EQ(decoded(r.tracks[0].file), d.truth(0, 500 * 588));
		EXPECT_EQ(decoded(r.tracks[1].file), d.truth(500 * 588, 6500 * 588));
	}
}

// Stop is heard between any two reads while the drive's memory is measured.
TEST(Rip, MeasuringTheDrivesMemoryStopsAfterTheReadItIsAt) {
	fake::LiarDrive d(fake::long_disc({3000, 3000}, {0, 0}, 0, 4), 1);
	d.cache = 400;
	d.lies = {{.what = fake::Lie::StallRight, .form = fake::Lie::Singles, .from = -200, .to = 6200}};
	bool caches = true;
	int sectors = 0;
	EXPECT_FALSE(measure_cache(d, caches, sectors, [&] { return d.commands >= 1; }));
	EXPECT_EQ(d.commands, 1);
}

// --- Drives nobody has met -----------------------------------------------------------------------
// Whole rips through drives that lie by rules made up at random (liar_drive.h), each compared with the disc,
// sample by sample. The tests above hold what was met or thought of; twice (2026-12-23) a review found
// a neighbour of a case that had just been mended, which the tests written for the case could not see.
// What must hold of any drive whose lies leave something to go by:
// - a file called accurate, repaired, read twice alike or read once is the disc's to the sample;
// - a file that is not says so (doubtful, mended), and names every sector that is wrong;
// - music hidden before track 1 is kept, or said to be missing;
// - the rip comes to an end in a time that has some proportion to the disc.
// ARIETTA_TEST_RIP_SEEDS="from:count" runs others than the usual forty, half a second each: thousands after a change to the reader.
namespace {

struct LiarCase {
	fake::LiarDrive drive;
	bool once = false, ar = false, ctdb = false, hidden = false, misjudged = false, cache_as_told = false, brief = false;
	int npar = 0;
	int told = 64;                    // sectors its memory is taken for, where that is wrong and not nothing
	std::string words() const {
		return drive.words() + "\n  " + (once ? "read once" : "read twice") + (ar ? ", AccurateRip" : "") + (ctdb ? npar ? ", CTDB with parity" : ", CTDB" : "") + (hidden ? ", hidden music" : "") +
		       (misjudged ? cache_as_told ? ", its cache taken for " + std::to_string(told) + " sectors" : ", taken for one without a cache" : "");
	}
};

// `longest`: so much longer than the others one of its tracks is.
LiarCase liar_case(unsigned seed, int longest = 5000) {
	using fake::Lie;
	std::mt19937 r(seed * 2654435761u + 17);
	const auto n = [&](int lo, int hi) { return lo + (int)(r() % (unsigned)(hi - lo + 1)); };
	const auto maybe = [&](int percent) { return n(1, 100) <= percent; };
	std::vector<int> sectors, pauses;
	for (int t = n(2, 3); t > 0; --t) {
		sectors.push_back(n(300, 900));
		pauses.push_back(maybe(40) ? n(1, 75) : 0);
	}
	const bool brief = maybe(8);                            // all of the disc may fit into the drive's memory
	if (!brief) sectors[(size_t)n(0, (int)sectors.size() - 1)] += longest;
	const int first = maybe(25) ? n(20, 200) : 0;
	fake::RipDisc disc = fake::long_disc(sectors, pauses, first, seed);
	const int total = disc.toc.leadout;
	const auto hush = [&](int from, int count) {
		for (int s = std::max(0, from); s < std::min(total, from + count); ++s) std::fill_n(disc.program.begin() + (ptrdiff_t)s * 2352, 2352, 0);
	};
	const bool hidden = first > 0 && maybe(70);
	if (first > 0 && !hidden) hush(0, first);
	for (const CdTocTrack& t : disc.toc.tracks)
		if (maybe(25)) hush(t.start, n(1, 40));               // the disc's own silence, where a track begins
	if (maybe(30)) hush(n(0, total), n(1, 60));
	const bool quiet = maybe(8);
	if (quiet)                                              // silent wherever the drive's trial looks for music
		for (int k = 0; k <= 64; ++k) hush(total * k / 64, total / 64 - n(2, 6));
	LiarCase c{fake::LiarDrive(disc, seed + 1)};
	c.brief = brief;
	fake::LiarDrive& d = c.drive;
	c.hidden = hidden && std::any_of(disc.program.begin(), disc.program.begin() + (ptrdiff_t)first * 2352, [](uint8_t b) { return b != 0; });
	const int offsets[] = {0, 6, 6, 12, 667, -6, -582, 102};
	d.offset = offsets[n(0, 7)];
	d.gives_c2 = maybe(85);
	d.gives_q = maybe(85);
	d.q_in_front = maybe(20);
	d.reads_before_zero = maybe(50);
	d.reads_past_end = maybe(70);
	const int caches[] = {0, 64, 400, 1200};
	d.cache = caches[n(0, 3)];
	d.repeats = maybe(40);
	d.partly = maybe(40);
	d.q_of_now = maybe(30);
	c.once = maybe(30);
	c.ar = maybe(60);
	c.ctdb = maybe(40);
	c.npar = maybe(50) ? 8 : 0;
	// A way of asking that gives other audio, or that it does not do well, all over the disc.
	bool pointers_go = !d.gives_c2 || brief || quiet;                         // may come to be read without them
	const Lie::Form ways[] = {Lie::In294, Lie::In296, Lie::WithQ, Lie::Singles, Lie::BlocksWithPointers, Lie::Pointers};
	for (int k = n(0, 2); k > 0; --k) {
		const Lie::Form f = ways[n(0, 4)];
		d.lies.push_back({.what = Lie::Spoil, .form = f, .from = -200, .to = total + 200});
		pointers_go = pointers_go || f != Lie::WithQ;
	}
	if (maybe(15)) d.lies.push_back({.what = Lie::Spoil, .form = Lie::OfLength, .from = -200, .to = total + 200, .length = n(2, 15)});
	if (maybe(50)) {
		const Lie::What whats[] = {Lie::Refuse, Lie::StallRefuse, Lie::StallSilence, Lie::StallHalf, Lie::StallNoise, Lie::Crawl, Lie::Crawl, Lie::Crawl};
		Lie l{.what = whats[n(0, 7)], .form = ways[n(0, 5)], .from = -200, .to = total + 200};
		l.after = maybe(30) ? 0 : n(1000, 14000);
		if (l.what != Lie::Crawl && l.what != Lie::Refuse && maybe(50)) l.chance = 0.02;
		d.lies.push_back(l);
		pointers_go = pointers_go || l.form != Lie::WithQ;
	}
	// Places on the disc.
	for (int k = n(0, 3); k > 0; --k) {
		const Lie::What whats[] = {Lie::Refuse, Lie::StallRefuse, Lie::StallSilence, Lie::StallSilence, Lie::StallHalf, Lie::StallNoise, Lie::StallRight, Lie::FlaggedSilence, Lie::FlaggedNoise, Lie::Noise, Lie::Elsewhere, Lie::Crawl};
		const Lie::Form forms[] = {Lie::Any, Lie::Any, Lie::Any, Lie::Blocks, Lie::Singles, Lie::Pointers};
		Lie l{.what = whats[n(0, 11)], .form = forms[n(0, 5)]};
		if (c.once && (l.what == Lie::Noise || l.what == Lie::Elsewhere)) l.what = Lie::StallNoise;   // (one reading cannot tell)
		const int length = maybe(50) ? n(1, 4) : n(5, 40);
		const CdTocTrack& t = disc.toc.tracks[(size_t)n(0, (int)disc.toc.tracks.size() - 1)];
		const int at[] = {0, t.start, t.start - length, total - length, total - n(1, 6), n(0, total), first / 2};
		l.from = std::max(0, at[n(0, 6)] + (d.offset > 588 ? 1 : 0));
		l.to = l.from + length;
		const int times[] = {0, 0, 1, 2, 5};
		l.times = times[n(0, 4)];
		if (maybe(30)) l.chance = 0.5;
		const bool flagged = l.what == Lie::FlaggedSilence || l.what == Lie::FlaggedNoise;
		// The same each time, at once and unflagged: only once, or nothing could tell.
		if (l.what == Lie::Elsewhere || (l.what == Lie::FlaggedSilence && pointers_go)) l = {l.what, l.form, l.from, l.to, 0, 1, 1};
		if (c.once && flagged && pointers_go) continue;
		d.lies.push_back(l);
	}
	c.misjudged = !brief && maybe(30);                      // (a wrong idea of its memory and a disc that fits into it whole: nothing shows it)
	c.cache_as_told = maybe(50);
	return c;
}

// What keeps a memory that is larger than it is taken for from showing: one of any size, that gives of a read what it
// has and reads the rest, taken for another by a measurement that went wrong, answers that come late by chance, and
// sectors that came wrongly once where no sum reaches (the ends of a disc) or at the end of a track, where they were
// read last. (Drawn by numbers of its own: what liar_case() makes of a seed stays what it was.)
void hide_the_memory(unsigned seed, LiarCase& c) {
	using fake::Lie;
	std::mt19937 r(seed * 69621u + 11);
	const auto n = [&](int lo, int hi) { return lo + (int)(r() % (unsigned)(hi - lo + 1)); };
	const auto maybe = [&](int percent) { return n(1, 100) <= percent; };
	fake::LiarDrive& d = c.drive;
	const int total = d.toc().leadout;
	const int sizes[] = {n(20, 300), n(150, 260), n(300, 1300), n(1300, 2400), 3600};
	if (maybe(70)) d.cache = sizes[n(0, 4)];
	d.partly = maybe(75);
	d.refreshes = maybe(50);
	d.behind = maybe(30) ? n(1, 12) : 0;
	const double lates[] = {0, 0, 0.01, 0.05};
	d.late = lates[n(0, 3)];
	if (!c.brief && maybe(30)) c.misjudged = c.cache_as_told = true;
	const int tolds[] = {64, 128, 256, std::max(32, d.cache / 2), std::max(32, d.cache / 5)};
	c.told = tolds[n(0, 4)];
	for (int k = c.once ? 0 : n(0, 2); k > 0; --k) {
		const int length = n(1, 5);
		const CdTocTrack& t = d.toc().tracks[(size_t)n(0, (int)d.toc().tracks.size() - 1)];
		const int at[] = {total - length, total - n(length, 8), 0, d.toc().tracks.front().start, std::max(0, t.start - length)};
		Lie l{.what = Lie::Noise, .from = at[n(0, 4)], .after = maybe(40) ? 0 : n(0, total), .times = n(1, 2)};
		l.to = l.from + length;
		d.lies.push_back(l);
	}
	if (maybe(20)) d.answers = 0.003;
}

// Answers of any slowness, from its memory too (a third of a millisecond to thirty), a disc of any length, from one that
// fits into the memory to one ten times as long, and a size of the memory kept from an earlier rip that is far too large or
// too small.
LiarCase any_drive(unsigned seed) {
	using fake::Lie;
	std::mt19937 r(seed * 40503u + 29);
	const auto part = [&] { return std::uniform_real_distribution<double>(0, 1)(r); };
	LiarCase c = liar_case(seed, (int)(100 * std::pow(120.0, part())));
	hide_the_memory(seed, c);
	c.drive.answers = 0.0003 * std::pow(100.0, part());
	if (part() < 0.4) {
		c.misjudged = c.cache_as_told = true;
		c.told = 32 << (int)(10 * part());
	}
	// A disc that hardly empties its drive's memory lets no way be tried before it: it is read without the pointers.
	if (c.drive.toc().leadout < std::max(1000, 2 * c.drive.cache)) {
		if (c.once) std::erase_if(c.drive.lies, [](const Lie& l) { return l.what == Lie::FlaggedSilence || l.what == Lie::FlaggedNoise; });
		for (Lie& l : c.drive.lies)
			if (l.what == Lie::FlaggedSilence) l.after = 0, l.times = 1, l.chance = 1;
	}
	return c;
}

// The drive a seed makes: one in four as liar_case() makes it alone, one with its memory hidden, two of any slowness and length.
LiarCase drive_of(unsigned seed) {
	if (seed % 4 >= 2) return any_drive(seed);
	LiarCase c = liar_case(seed);
	if (seed % 4 != 0) hide_the_memory(seed, c);
	return c;
}

// A disc as another pressing of it has it, for databases_for().
struct Pressing {
	const fake::LiarDrive& d;
	int64_t shift;
	const CdToc& toc() const { return d.toc(); }
	std::vector<uint8_t> truth(int64_t from, int64_t to) const { return d.truth(from + shift, to + shift); }
};

// What the databases and the drive list say of the disc and the drive: the disc's own pressing, others
// beside it or in its place, some samples apart as pressings are, and a list that knows the drive,
// has it wrongly or not at all. (Drawn by numbers of its own, so that a seed's drive and disc stay what they were.)
struct LiarWorld {
	Databases db;
	std::string list;
	std::optional<int> listed;        // the offset the list names
	std::set<int> shifts;             // AccurateRip has the disc as read that many samples on: 0 as it is
	std::string words;
};

LiarWorld liar_world(unsigned seed, const LiarCase& c) {
	std::mt19937 r(seed * 1000003u + 5);
	const auto n = [&](int lo, int hi) { return lo + (int)(r() % (unsigned)(hi - lo + 1)); };
	const auto maybe = [&](int percent) { return n(1, 100) <= percent; };
	const int shifts[] = {-664, -30, -12, 6, 30, 588, 1200};
	LiarWorld w;
	const bool other_parity = c.ctdb && maybe(30);
	const int npar = other_parity ? maybe(50) ? 2 : 8 : c.npar;
	const int64_t parity_shift = other_parity ? shifts[n(0, 6)] : 0;
	w.db = databases_for(Pressing{c.drive, parity_shift}, false, c.ctdb, npar);
	if (other_parity) w.words += ", the CUETools database has it " + std::to_string(parity_shift) + " on with " + std::to_string(npar) + " words of parity";
	if (c.ar) w.db.ar = databases_for(c.drive, true, false).ar, w.shifts.insert(0);
	for (int k = maybe(40) ? n(1, 3) : 0; k > 0; --k) {
		const int shift = shifts[n(0, 6)];
		const std::string more = databases_for(Pressing{c.drive, shift}, true, false).ar;
		w.db.ar = maybe(50) ? more + w.db.ar : w.db.ar + more;
		w.words += ", AccurateRip has it " + std::to_string(shift) + " on";
		w.shifts.insert(shift);
	}
	if (maybe(50)) {
		// (A list that is wrong is as far off as pressings are, so that a disc may bear it out.)
		w.listed = c.drive.offset + (maybe(30) ? shifts[n(0, 6)] : 0);
		w.list.assign(69, '\0');
		w.list[0] = (char)(*w.listed & 0xff);
		w.list[1] = (char)(*w.listed >> 8 & 0xff);
		const std::string name = c.drive.identity().vendor + " - " + c.drive.identity().model;
		std::copy(name.begin(), name.end(), w.list.begin() + 2);
		w.list[35] = 40;
		w.words += *w.listed == c.drive.offset ? ", listed" : ", listed wrongly " + std::to_string(*w.listed - c.drive.offset) + " on";
	}
	return w;
}

// What the rip through such a drive has against it; empty where nothing. `took` the drive's seconds, `held` the longest
// time between two looks at whether it should stop.
std::string liar_rip(unsigned seed, double& took, double& held, std::string& verdicts, LiarCase c) {
	fake::LiarDrive& d = c.drive;
	if (const char* sector = std::getenv("ARIETTA_TEST_RIP_SECTOR")) d.watch_sector = std::strcmp(sector, "all") == 0 ? INT32_MAX : std::atoi(sector);
	LiarWorld world = liar_world(seed, c);
	RipOptions o;
	o.folder = rip_folder("rip-liar-" + std::to_string(seed));
	o.as = EncodeAs::Wav;
	o.fetch = [&, rest = fetch_from(world.db)](const std::string& url, std::string& body, std::string& why) {
		if (url != kDriveOffsetsUrl) return rest(url, body, why);
		body = world.list;
		return !body.empty();
	};
	o.read_once = [&] { return c.once; };
	const double began = d.clock();
	double looked = began;
	held = 0;
	const auto look = [&] {
		held = std::max(held, d.clock() - looked);
		looked = d.clock();
		return false;
	};
	DriveTraits t = arietta::prepare_drive(d, "", o.fetch, nullptr, {}, look);
	if (c.misjudged) {
		t.caches = c.cache_as_told;
		t.cache_sectors = c.cache_as_told ? c.told : 0;
	}
	std::string doing;
	const RipReport r = rip_disc(d, t, names_for(d.toc().tracks.size()), o, [&](const RipProgress& p) {
		if (d.clock() - looked >= 30) std::printf("held for %.0f s after \"%s\", before \"%s\"\n", d.clock() - looked, doing.c_str(), p.doing.c_str());
		doing = p.doing;
		look();
		return true;
	});
	took = c.brief ? 0 : d.clock() - began;       // (no disc on sale plays for so few seconds: right, however long it takes)
	if (std::getenv("ARIETTA_TEST_RIP_LOG")) std::printf("%s\n%s\n", c.words().c_str(), r.log.c_str());
	std::string against;
	const auto say = [&](const std::string& words) { against += words + "\n"; };
	if (!r.ok) say("it failed: " + r.problem);
	if (c.hidden && (r.tracks.empty() || r.tracks.front().number != 0) && r.pregap_unread == 0) say("the hidden music is gone without a word");
	if (r.pregap_unread > r.pregap_sectors) say("more of the pregap unread than there is of it");
	// One disc settles the offset only where it fits at the list's, and does not overrule the list.
	if (r.traits.offset_known && !(world.listed && r.traits.offset == *world.listed && world.shifts.count(*world.listed - d.offset))) say("more is claimed of the drive's offset than is true");
	if (world.listed && r.traits.offset != *world.listed) say("the drive list's offset was left for that of another pressing");
	// The tracks there should be, from the disc and not from the report.
	std::vector<std::array<int32_t, 3>> meant;
	const std::vector<CdTocTrack>& on_disc = d.toc().tracks;
	if (!r.tracks.empty() && r.tracks.front().number == 0) meant.push_back({0, 0, on_disc.front().start});
	for (size_t i = 0; i < on_disc.size(); ++i) meant.push_back({on_disc[i].number, on_disc[i].start, i + 1 < on_disc.size() ? on_disc[i + 1].start : d.toc().leadout});
	bool as_meant = r.tracks.size() == meant.size();
	for (size_t i = 0; as_meant && i < meant.size(); ++i) as_meant = r.tracks[i].number == meant[i][0] && r.tracks[i].start == meant[i][1] && r.tracks[i].end == meant[i][2];
	if (r.ok && !as_meant) say("the tracks are not the disc's");
	for (const RipTrack& tr : r.tracks) {
		// (Where the drive's offset could not be found, the music lies that much off, as the log says.)
		const int64_t off = r.traits.offset - d.offset;
		const std::vector<uint8_t> kept = decoded(tr.file), truth = d.truth((int64_t)tr.start * 588 + off, (int64_t)tr.end * 588 + off);
		verdicts += "ARDSPMO"[(int)tr.verdict];
		if (kept.size() != truth.size()) {
			say("track " + std::to_string(tr.number) + " is of another length");
			continue;
		}
		std::set<int32_t> wrong;
		int64_t beyond = 0;
		for (size_t f = 0; f < kept.size() / 4; ++f) {
			const int64_t at = (int64_t)tr.start * 588 + (int64_t)f + r.traits.offset;
			const int32_t lsn = (int32_t)(at >= 0 ? at / 588 : -((-at + 587) / 588));
			// (Frames the drive does not reach, by what was found of it, are silence, and counted.)
			if ((lsn < 0 && !r.traits.before_zero) || (lsn >= d.toc().leadout && !r.traits.past_end)) {
				++beyond;
				if (tr.verdict != RipVerdict::Repaired && tr.verdict != RipVerdict::Mended && std::any_of(kept.begin() + (ptrdiff_t)f * 4, kept.begin() + (ptrdiff_t)f * 4 + 4, [](uint8_t b) { return b != 0; })) wrong.insert(lsn);
			} else if (std::memcmp(kept.data() + f * 4, truth.data() + f * 4, 4) != 0) wrong.insert(lsn);
		}
		if (beyond != tr.silent_frames) say("track " + std::to_string(tr.number) + " has " + std::to_string(beyond) + " frames out of the drive's reach, and says " + std::to_string(tr.silent_frames));
		if (!c.brief && d.toc().leadout > 5000 && !tr.unconfirmed.empty()) std::printf("UNCONFIRMED %d of a long disc, drive %u: %s\n", (int)tr.unconfirmed.size(), seed, c.words().c_str());
		// (Nor what is said to have been read once for certain, of a track that is not said to be proved.)
		if (tr.verdict != RipVerdict::Accurate && tr.verdict != RipVerdict::Repaired && tr.verdict != RipVerdict::Agreed)
			for (const int32_t lsn : tr.unconfirmed) wrong.erase(lsn);
		if (wrong.empty()) continue;
		const std::string places = std::to_string(wrong.size()) + " sectors from " + std::to_string(*wrong.begin()) + " to " + std::to_string(*wrong.rbegin());
		if (tr.verdict != RipVerdict::Doubtful && tr.verdict != RipVerdict::Mended) {
			say("track " + std::to_string(tr.number) + " is wrong in " + places + ", and said to be " + (tr.verdict == RipVerdict::Accurate ? "accurate" : tr.verdict == RipVerdict::Repaired ? "repaired" : tr.verdict == RipVerdict::ReadOnce ? "read once" : "read twice alike"));
			continue;
		}
		for (const Suspect& s : tr.suspects)
			if (!s.settled || s.dead) wrong.erase(s.lsn);
		if (!wrong.empty()) say("track " + std::to_string(tr.number) + " is doubtful, but " + std::to_string(wrong.size()) + " wrong sectors from " + std::to_string(*wrong.begin()) + " are not named");
	}
	fs::remove_all(o.folder);
	if (!against.empty()) against = "drive " + std::to_string(seed) + ": " + c.words() + world.words + "\n  read by " + r.traits.way.words() + (r.traits.changes.empty() ? "" : " (" + r.traits.changes.back() + ")") + "\n" + against;
	return against;
}

}  // namespace

// Drives whose memory is larger than it is taken for, and that answer quickly beside what was just read: a first
// way of telling blocks that lie over one another from a larger memory believed them.
TEST(RipTorture, ALargerMemoryIsSeenBesideWhatWasJustRead) {
	for (const unsigned seed : {4003320u, 4003545u, 4000288u}) {
		double took = 0, held = 0;
		std::string verdicts;
		EXPECT_EQ(liar_rip(seed, took, held, verdicts, liar_case(seed)), "") << seed;
	}
}

// A quiet disc read at an offset the list has wrongly, and the parity of the disc as it is.
TEST(RipTorture, ParityThatLiesElsewhereChangesNothing) {
	double took = 0, held = 0;
	std::string verdicts;
	EXPECT_EQ(liar_rip(3001696u, took, held, verdicts, liar_case(3001696u)), "");
}

// One of those drives with nothing wrong on it, and an entry with parity of another pressing: what the parity "puts
// right" there with nothing left over to check it by is not the disc's, also where the drive's offset is known.
TEST(RipTorture, TheParityOfAnotherPressingChangesNothingOfACleanDisc) {
	for (const int64_t shift : {(int64_t)0, (int64_t)588, (int64_t)-588}) {
		SCOPED_TRACE(shift);
		LiarCase c = liar_case(3001696);
		c.drive.cache = 0;
		c.drive.lies.clear();
		Databases db = databases_for(Pressing{c.drive, shift}, false, true, 8);
		RipOptions o;
		o.folder = rip_folder("rip-clean-another-pressing");
		o.as = EncodeAs::Wav;
		o.fetch = fetch_from(db);
		DriveTraits t = traits_of(c.drive);
		t.tried = false;
		const RipReport r = rip_disc(c.drive, t, names_for((int)c.drive.toc().tracks.size()), o);
		ASSERT_TRUE(r.ok) << r.problem;
		for (const RipTrack& track : r.tracks) {
			EXPECT_TRUE(decoded(track.file) == c.drive.truth((int64_t)track.start * 588, (int64_t)track.end * 588)) << track.number;
			EXPECT_EQ(track.repaired, 0) << track.number;
			EXPECT_NE(track.verdict, RipVerdict::Doubtful) << track.number;
		}
		EXPECT_EQ(r.repair.unproven, 0);
	}
}

TEST(RipTorture, WhatIsNotTheDiscsIsNeverSaidToBe) {
	int from = 1, count = 40;
	if (const char* seeds = std::getenv("ARIETTA_TEST_RIP_SEEDS")) std::sscanf(seeds, "%d:%d", &from, &count);
	int wrong = 0;
	double longest = 0, longest_held = 0;
	std::map<char, int> said;
	for (int seed = from; seed < from + count; ++seed) {
		double took = 0, held = 0;
		std::string verdicts;
		const std::string against = liar_rip((unsigned)seed, took, held, verdicts, drive_of((unsigned)seed));
		for (const char v : verdicts) ++said[v];
		longest = std::max(longest, took);
		if (std::getenv("ARIETTA_TEST_RIP_SLOWER") && took > std::atof(std::getenv("ARIETTA_TEST_RIP_SLOWER"))) std::printf("SLOW %.0f s, drive %d: %s\n", took, seed, drive_of((unsigned)seed).words().c_str());
		longest_held = std::max(longest_held, held);
		if (held >= 30) std::printf("HELD %.0f s, drive %d: %s\n", held, seed, drive_of((unsigned)seed).words().c_str());
		if (against.empty()) continue;
		++wrong;
		ADD_FAILURE() << against;
	}
	std::printf("%d drives, %d ripped wrongly without a word; the longest rip %.0f s, the longest without a look at whether to stop %.0f s; verdicts:", count, wrong, longest, longest_held);
	for (const auto& [v, k] : said) std::printf(" %c %d", v, k);
	std::printf("\n");
	// The discs play for a minute and a half.
	EXPECT_LT(longest, 3600);
	EXPECT_LT(longest_held, 30);
}
