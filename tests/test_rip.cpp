// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The ripper: reading a disc so that what is kept is what was pressed, through a drive that does
// everything real drives do wrong (fake_rip_drive.h).
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "engine/accuraterip.h"
#include "engine/ctdb.h"
#include "engine/ctdb_repair.h"
#include "engine/rip_drive.h"
#include "engine/processor.h"
#include "engine/secure_read.h"
#include "fake_rip_drive.h"
#include "library/rip_drives.h"
#include "library/rip_job.h"
#include "engine/source.h"
#include "engine/version.h"
#include "library/tags.h"
#include "test_files.h"

using namespace arietta;

namespace {

DriveTraits traits_of(const fake::RipDrive& d) {
	DriveTraits t;
	t.offset = d.offset;
	t.offset_known = true;
	t.c2 = d.gives_c2;
	t.caches = d.cache > 0;
	t.cache_sectors = d.cache;
	t.before_zero = d.reads_before_zero;
	t.past_end = d.reads_past_end;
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
	for (const int offset : {0, 6}) {
		fake::RipDrive d(fake::make_disc({300, 400}));
		d.offset = offset;
		d.reads_past_end = true;
		d.gives_c2 = true;
		fake::Fault f{fake::Fault::Flaky, 1.0, true};
		f.mute = 0.3;
		f.mute_flagged = false;
		d.faults[350] = f;
		const auto [from, to] = frames_of(d, 1);
		SecureReader r(d, traits_of(d), from, to);
		ASSERT_TRUE(r.copy());
		ASSERT_TRUE(r.test());
		ASSERT_TRUE(r.settle());
		EXPECT_EQ(r.audio(), d.truth(from, to)) << offset;
		int muted = 0;
		for (const Suspect& s : r.suspects()) {
			muted += s.muted;
			EXPECT_TRUE(s.settled) << offset << " " << s.lsn;
		}
		EXPECT_GT(muted, 0) << offset;
	}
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
		d.cache = 8;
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
	fake::RipDrive d(fake::make_disc({300, 400}));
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
	EXPECT_TRUE(seen);
	// What it kept there is not taken as known: the repair is told to look.
	bool doubted = false;
	for (const CtdbDoubt& v : r.doubtful_words()) doubted = doubted || (v.word / 2 >= 520 * 588 && v.word / 2 < 521 * 588);
	EXPECT_TRUE(doubted);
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
		int found = 0, agreeing = 0;
		ASSERT_TRUE(accuraterip_offset({pressing}, around, reach, found, &agreeing)) << offset;
		EXPECT_EQ(found, offset);
		EXPECT_EQ(agreeing, 4);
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

Databases databases_for(const fake::RipDrive& d, bool ar = true, bool ctdb = true, int npar = 0) {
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
	// Once, but for the ends no database covers.
	EXPECT_LT(d.disc_sectors, 1200 + 200);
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

TEST(RipJob, TheDrivesOffsetIsFoundOnTheDiscItself) {
	fake::RipDrive d(fake::make_disc({800, 600, 700}, {}, 0, 22));
	d.offset = 667;
	d.reads_past_end = true;
	Databases db = databases_for(d);
	DriveTraits t = traits_of(d);
	t.offset = 6;                     // what a list said, wrongly
	t.offset_known = false;
	t.offset_from = "the drive list";
	RipOptions o;
	o.folder = rip_folder("rip-offset");
	o.fetch = fetch_from(db);
	const RipReport r = rip_disc(d, t, names_for(3), o);
	ASSERT_TRUE(r.ok) << r.problem;
	EXPECT_EQ(r.traits.offset, 667);
	EXPECT_TRUE(r.traits.offset_known);
	EXPECT_NE(r.traits.offset_from.find("the drive list says 6"), std::string::npos) << r.traits.offset_from;
	for (const RipTrack& tr : r.tracks) EXPECT_EQ(tr.verdict, RipVerdict::Accurate);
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
	d.faults[120] = mute;
	d.faults[520] = mute;
	d.faults[850] = mute;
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
	EXPECT_NE(r.log.find("Sector 500 (at 0:02.66): the drive could not give it; read 5 times, never given: silence"), std::string::npos) << r.log;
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
	d.faults[650] = {fake::Fault::Flaky, 0.0};  // which is proven only after it is read again
	d.faults[650].wrong_first = 1;
	Databases db = databases_for(d);
	RipOptions o;
	o.folder = rip_folder("rip-alarmed");
	o.fetch = fetch_from(db);
	o.reading.most_rereads = 4;
	const RipReport r = rip_disc(d, traits_of(d), names_for(3), o);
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
