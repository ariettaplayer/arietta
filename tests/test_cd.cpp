// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Audio CDs: what the table of contents says (always), and discs read through libcdio (where it
// was built in), from images the tests write.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <vector>

#include "cd_test_image.h"
#include "dolby_test_frames.h"
#include "portable.h"
#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/cd_drive.h"
#include "engine/cd_toc.h"
#include "engine/source.h"

using namespace arietta;
using Bytes = std::vector<uint8_t>;

namespace {

Bytes everything(Source& s) {
	Bytes out;
	uint8_t piece[10000];
	for (size_t n; (n = s.read(piece, sizeof piece)) > 0;) out.insert(out.end(), piece, piece + n);
	return out;
}

CdToc toc_of(std::initializer_list<int32_t> starts, int32_t leadout) {
	CdToc toc;
	int n = 0;
	for (const int32_t s : starts) toc.tracks.push_back({++n, s, true, false});
	toc.leadout = leadout;
	return toc;
}

}  // namespace

// The catalogue's own example (its page "Disc ID Calculation", and libdiscid's tests): a disc
// of six tracks, the places counted from the disc's beginning.
TEST(Cd, TheCataloguesNameForADisc) {
	const CdToc toc = toc_of({150 - 150, 15363 - 150, 32314 - 150, 46592 - 150, 63414 - 150, 80489 - 150}, 95462 - 150);
	EXPECT_EQ(musicbrainz_disc_id(toc), "49HHV7Eb8UKF3aQiNmu1GR8vKTY-");
	EXPECT_EQ(musicbrainz_toc(toc), "1 6 95462 150 15363 32314 46592 63414 80489");
	// An enhanced CD: its data session is no part of the name; the audio ends 11400 sectors before it.
	CdToc enhanced = toc;
	enhanced.tracks.push_back({7, 95462 - 150 + 11400, false, false});
	enhanced.leadout = 95462 - 150 + 11400 + 20000;
	EXPECT_EQ(musicbrainz_disc_id(enhanced), musicbrainz_disc_id(toc));
	EXPECT_EQ(musicbrainz_toc(enhanced), musicbrainz_toc(toc));
	EXPECT_EQ(musicbrainz_disc_id(CdToc{}), "");
}

// Each track runs to where the next begins; the last of an enhanced CD to where its session ends.
TEST(Cd, WhereTracksEnd) {
	const std::vector<CdAudioTrack> plain = cd_audio_tracks(toc_of({0, 1000, 2500}, 4000));
	ASSERT_EQ(plain.size(), 3u);
	EXPECT_EQ(plain[0].start, 0);
	EXPECT_EQ(plain[0].end, 1000);
	EXPECT_EQ(plain[1].end, 2500);
	EXPECT_EQ(plain[2].end, 4000);
	EXPECT_DOUBLE_EQ(plain[2].seconds(), 1500 / 75.0);

	CdToc enhanced = toc_of({0, 1000, 2500}, 40000);
	enhanced.tracks.push_back({4, 20000, false, false});
	const std::vector<CdAudioTrack> audio = cd_audio_tracks(enhanced);
	ASSERT_EQ(audio.size(), 3u);
	EXPECT_EQ(audio[2].end, 20000 - 11400);

	// A data track first (mixed mode): the music is the rest.
	CdToc mixed = toc_of({0, 30000, 40000}, 50000);
	mixed.tracks[0].audio = false;
	const std::vector<CdAudioTrack> rest = cd_audio_tracks(mixed);
	ASSERT_EQ(rest.size(), 2u);
	EXPECT_EQ(rest[0].number, 2);
	EXPECT_EQ(rest[1].end, 50000);
}

TEST(Cd, HowATrackOfADiscIsNamed) {
	const std::string path = cd_path("/dev/sr0", "49HHV7Eb8UKF3aQiNmu1GR8vKTY-");
	EXPECT_TRUE(is_cd_path(path));
	EXPECT_FALSE(is_cd_path("/music/a.flac"));
	std::string device, id;
	ASSERT_TRUE(parse_cd_path(path, device, id));
	EXPECT_EQ(device, "/dev/sr0");
	EXPECT_EQ(id, "49HHV7Eb8UKF3aQiNmu1GR8vKTY-");
	ASSERT_TRUE(parse_cd_path(cd_path("D:", "x"), device, id));
	EXPECT_EQ(device, "D:");
	EXPECT_FALSE(parse_cd_path("cdda://nothing", device, id));
	EXPECT_EQ((TrackRef{path, 2}).label(), "CD #3");
}

#if ARIETTA_HAVE_CDIO

// What is on a disc: its tracks where they are, its texts, its name in the catalogue. CD-Text is
// Latin-1 on the disc (as the image writes it here); it comes out as UTF-8.
TEST(Cd, ADiscIsReadAsItIs) {
	const cd_test::Disc image = cd_test::write_disc("cd-read", {{"Song One", "Singer A", 150}, {"Song Two", "", 75, true}, {"S\xf6ng Thr\xe9" "e", "Singer C", 200}}, "Made Up Disc", "Test Band");
	EXPECT_EQ(disc_state(image.cue), DiscState::Disc);
	EXPECT_EQ(disc_state(image.cue + ".gone.cue"), DiscState::Gone);
	CdDisc disc;
	std::string why;
	ASSERT_TRUE(read_cd(image.cue, disc, &why)) << why;
	ASSERT_EQ(disc.tracks.size(), 3u);
	EXPECT_EQ(disc.tracks[0].start, 0);
	EXPECT_EQ(disc.tracks[0].end, 150);
	EXPECT_EQ(disc.tracks[1].end, 225);
	EXPECT_EQ(disc.tracks[2].end, 425);
	EXPECT_FALSE(disc.tracks[0].preemphasis);
	EXPECT_TRUE(disc.tracks[1].preemphasis);
	EXPECT_DOUBLE_EQ(disc.seconds(), 425 / 75.0);
	EXPECT_EQ(disc.id, musicbrainz_disc_id(toc_of({0, 150, 225}, 425)));
	EXPECT_EQ(disc.toc, "1 3 575 150 300 375");
	EXPECT_EQ(disc.text.title, "Made Up Disc");
	EXPECT_EQ(disc.text.performer, "Test Band");
	ASSERT_EQ(disc.track_text.size(), 3u);
	EXPECT_EQ(disc.track_text[0].title, "Song One");
	EXPECT_EQ(disc.track_text[0].performer, "Singer A");
	EXPECT_EQ(disc.track_text[1].performer, "");
	EXPECT_EQ(disc.track_text[2].title, "Söng Thrée");
	EXPECT_FALSE(eject_cd(image.cue));
}

// Every track is the disc's samples as they are, and the tracks one after the other are the disc.
TEST(Cd, EveryTrackIsTheDiscsSamples) {
	const cd_test::Disc image = cd_test::write_disc("cd-samples", {{"One", "", 100}, {"Two", "", 37}, {"Three", "", 160}}, "Album", "Band");
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	Bytes joined;
	for (int i = 0; i < 3; ++i) {
		const std::unique_ptr<Source> track = open_source({cd_path(image.cue, disc.id), i});
		EXPECT_EQ(track->format().kind, SampleKind::PCM);
		EXPECT_EQ(track->format().pcm, PcmFormat::S16);
		EXPECT_EQ(track->format().rate, 44100u);
		EXPECT_EQ(track->format().channels, 2u);
		EXPECT_EQ(track->codec(), "CD");
		EXPECT_DOUBLE_EQ(track->duration(), disc.tracks[(size_t)i].seconds());
		EXPECT_EQ(track->info().album, "Album");
		EXPECT_EQ(track->info().artist, "Band");
		EXPECT_EQ(track->info().track_number, (unsigned)i + 1);
		const Bytes got = everything(*track);
		const size_t from = image.starts[(size_t)i] * 2352;
		ASSERT_EQ(got.size(), (size_t)(disc.tracks[(size_t)i].end - disc.tracks[(size_t)i].start) * 2352) << i;
		EXPECT_TRUE(std::equal(got.begin(), got.end(), image.all.begin() + (std::ptrdiff_t)from)) << i;
		EXPECT_EQ(track->damaged_frames(), 0u);
		joined.insert(joined.end(), got.begin(), got.end());
	}
	EXPECT_EQ(joined, image.all);
	EXPECT_EQ(open_source({cd_path(image.cue, disc.id), 1})->info().title, "Two");
}

// A track the disc says was mastered with pre-emphasis is opened as such (the player then undoes
// it); its samples are still the disc's as they are.
TEST(Cd, ATrackMasteredWithPreEmphasisSaysSo) {
	const cd_test::Disc image = cd_test::write_disc("cd-emphasis", {{"Plain", "", 75}, {"Boosted", "", 75, true}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	EXPECT_FALSE(open_source({cd_path(image.cue, disc.id), 0})->emphasised());
	const std::unique_ptr<Source> boosted = open_source({cd_path(image.cue, disc.id), 1});
	EXPECT_TRUE(boosted->emphasised());
	const Bytes got = everything(*boosted);
	EXPECT_TRUE(std::equal(got.begin(), got.end(), image.all.begin() + 75 * 2352));
}

// A jump lands on the sample asked for, wherever it is in a sector.
TEST(Cd, AJumpToTheSample) {
	const cd_test::Disc image = cd_test::write_disc("cd-seek", {{"", "", 75}, {"", "", 300}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> track = open_source({cd_path(image.cue, disc.id), 1});
	const size_t begins = image.starts[1] * 2352, length = 300 * 2352;
	for (const double place : {1.0, 0.0371, 3.2345, 0.0}) {
		ASSERT_TRUE(track->seek(place));
		const Bytes rest = everything(*track);
		const size_t skipped = (size_t)std::llround(place * 44100) * 4;
		ASSERT_EQ(rest.size(), length - skipped) << place;
		EXPECT_TRUE(std::equal(rest.begin(), rest.end(), image.all.begin() + (std::ptrdiff_t)(begins + skipped))) << place;
	}
}

// A queue kept from before names the disc it was made of: another disc in the drive is not played.
TEST(Cd, AnotherDiscInTheDriveIsNotPlayed) {
	const cd_test::Disc image = cd_test::write_disc("cd-other", {{"", "", 75}, {"", "", 80}});
	EXPECT_THROW(open_source({cd_path(image.cue, "49HHV7Eb8UKF3aQiNmu1GR8vKTY-"), 0}), SourceError);
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	EXPECT_THROW(open_source({cd_path(image.cue, disc.id), 2}), SourceError);
	EXPECT_THROW(open_source({cd_path(image.cue + ".none.cue", disc.id), 0}), SourceError);
}

TEST(Cd, StandInsForTheDrives) {
	const char* before = std::getenv("ARIETTA_CD_DRIVES");
	const std::string kept = before ? before : "";
	// Separated as the system separates the folders of its PATH (a Windows path has a colon).
#ifdef _WIN32
	test_system::set_variable("ARIETTA_CD_DRIVES", "C:/one.cue;C:/two.cue");
	EXPECT_EQ(cd_drives(), (std::vector<std::string>{"C:/one.cue", "C:/two.cue"}));
#else
	test_system::set_variable("ARIETTA_CD_DRIVES", "/tmp/one.cue:/tmp/two.cue");
	EXPECT_EQ(cd_drives(), (std::vector<std::string>{"/tmp/one.cue", "/tmp/two.cue"}));
#endif
	if (before) test_system::set_variable("ARIETTA_CD_DRIVES", kept.c_str());
	else test_system::unset_variable("ARIETTA_CD_DRIVES");
	EXPECT_TRUE(cd_support());
}

namespace {

// An environment variable for the length of a test.
struct Setting {
	Setting(const char* name, const char* value) : name_(name) {
		if (const char* before = std::getenv(name)) kept_ = before, had_ = true;
		test_system::set_variable(name, value);
	}
	~Setting() {
		if (had_) test_system::set_variable(name_, kept_.c_str());
		else test_system::unset_variable(name_);
	}
	const char* name_;
	std::string kept_;
	bool had_ = false;
};

double seconds_since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); }

}  // namespace

// The drive is read ahead of what is played, and on across the end of a track: the next track,
// opened before the one that ends is let go of (as the player does), is there already. A drive
// that takes 40 ms for each read of 27 sectors needs 0.9 s for these 600.
TEST(Cd, TheDiscIsReadAheadAndOnAcrossTheEndOfATrack) {
	const Setting slow("ARIETTA_CD_SLOW_DRIVE", "40");
	const cd_test::Disc image = cd_test::write_disc("cd-ahead", {{"", "", 300}, {"", "", 300}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> first = open_source({cd_path(image.cue, disc.id), 0});
	Bytes heard(4);
	ASSERT_EQ(first->read(heard.data(), 4), 4u);
	std::this_thread::sleep_for(std::chrono::milliseconds(1500));
	const auto t = std::chrono::steady_clock::now();
	const Bytes rest = everything(*first);
	heard.insert(heard.end(), rest.begin(), rest.end());
	const std::unique_ptr<Source> second = open_source({cd_path(image.cue, disc.id), 1});
	const Bytes next = everything(*second);
	EXPECT_LT(seconds_since(t), 0.3);
	heard.insert(heard.end(), next.begin(), next.end());
	EXPECT_EQ(heard, image.all);
}

// No read waits for more than a few reads of the drive. Paranoia's way was to hand nothing out
// until it had read and checked 16 seconds: on a real drive the music stopped for 6 to 12
// seconds every quarter of a minute.
TEST(Cd, NoReadWaitsLong) {
	const Setting slow("ARIETTA_CD_SLOW_DRIVE", "40");
	const cd_test::Disc image = cd_test::write_disc("cd-steady", {{"", "", 900}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> track = open_source({cd_path(image.cue, disc.id), 0});
	Bytes heard;
	uint8_t piece[16384];
	double longest = 0;
	for (;;) {
		const auto t = std::chrono::steady_clock::now();
		const size_t n = track->read(piece, sizeof piece);
		longest = std::max(longest, seconds_since(t));
		if (n == 0) break;
		heard.insert(heard.end(), piece, piece + n);
	}
	EXPECT_LT(longest, 0.25);
	EXPECT_EQ(heard, image.all);
}

// Two tracks read in turn (the reading jumps between them each time) are each what the disc has.
TEST(Cd, TwoTracksReadInTurn) {
	const cd_test::Disc image = cd_test::write_disc("cd-turns", {{"", "", 200}, {"", "", 3500}, {"", "", 150}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> a = open_source({cd_path(image.cue, disc.id), 2});
	const std::unique_ptr<Source> b = open_source({cd_path(image.cue, disc.id), 0});
	Bytes from_a, from_b;
	uint8_t piece[30000];
	for (bool more = true; more;) {
		const size_t na = a->read(piece, sizeof piece);
		from_a.insert(from_a.end(), piece, piece + na);
		const size_t nb = b->read(piece, sizeof piece);
		from_b.insert(from_b.end(), piece, piece + nb);
		more = na > 0 || nb > 0;
	}
	EXPECT_TRUE(from_a == Bytes(image.all.begin() + (std::ptrdiff_t)(image.starts[2] * 2352), image.all.end()));
	EXPECT_TRUE(from_b == Bytes(image.all.begin(), image.all.begin() + 200 * 2352));
	// And a jump from the far end of the disc back to the beginning of the long track.
	const std::unique_ptr<Source> c = open_source({cd_path(image.cue, disc.id), 1});
	ASSERT_TRUE(c->seek(40.0));
	ASSERT_EQ(c->read(piece, sizeof piece), sizeof piece);
	ASSERT_TRUE(c->seek(0.5));
	const Bytes from_c = everything(*c);
	const size_t at = image.starts[1] * 2352 + (size_t)std::llround(0.5 * 44100) * 4;
	EXPECT_TRUE(from_c == Bytes(image.all.begin() + (std::ptrdiff_t)at, image.all.begin() + (std::ptrdiff_t)(image.starts[2] * 2352)));
}

// A sector the drive will not give, asked for again on its own, is silence and counted; the rest
// is as it is.
TEST(Cd, ASectorTheDriveCannotGiveIsSilenceAndCounted) {
	const Setting bad("ARIETTA_CD_BAD_SECTORS", "10-19");
	const cd_test::Disc image = cd_test::write_disc("cd-scratch", {{"", "", 100}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> track = open_source({cd_path(image.cue, disc.id), 0});
	Bytes expected = image.all;
	std::fill(expected.begin() + 10 * 2352, expected.begin() + 20 * 2352, 0);
	EXPECT_EQ(everything(*track), expected);
	EXPECT_EQ(track->damaged_frames(), 10u);
}

// A second of nothing from the drive (a disc taken out) ends the track, after what was read.
TEST(Cd, ADiscThatCanNoLongerBeReadEndsTheTrack) {
	const Setting bad("ARIETTA_CD_BAD_SECTORS", "20-1000");
	const cd_test::Disc image = cd_test::write_disc("cd-gone", {{"", "", 300}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const std::unique_ptr<Source> track = open_source({cd_path(image.cue, disc.id), 0});
	Bytes heard;
	const auto listen = [&] {
		uint8_t piece[2352];
		for (size_t n; (n = track->read(piece, sizeof piece)) > 0;) heard.insert(heard.end(), piece, piece + n);
	};
	EXPECT_THROW(listen(), SourceError);
	ASSERT_EQ(heard.size(), (20 + 74) * 2352u);
	EXPECT_TRUE(std::equal(heard.begin(), heard.begin() + 20 * 2352, image.all.begin()));
	EXPECT_TRUE(std::all_of(heard.begin() + 20 * 2352, heard.end(), [](uint8_t b) { return b == 0; }));
}

// A disc changed for another while a track of it is held (a pause, the drive opened by its own
// button): what was read ahead is still the old disc's and is played; then the track ends with the
// reason, and nothing of the other disc comes under its name. The same disc put back (or never
// taken out) goes on, every sample. A track of the disc that is in the drive now opens while the
// old one is still held.
TEST(Cd, ADiscChangedDuringAPauseIsNotPlayedUnderTheOldName) {
	const cd_test::Disc old_disc = cd_test::write_disc("cd-changed", {{"", "", 3600}, {"", "", 100}});
	const cd_test::Disc stays = cd_test::write_disc("cd-stays", {{"", "", 3600}, {"", "", 100}});
	CdDisc disc, same;
	ASSERT_TRUE(read_cd(old_disc.cue, disc));
	ASSERT_TRUE(read_cd(stays.cue, same));
	const std::unique_ptr<Source> held = open_source({cd_path(old_disc.cue, disc.id), 0});
	const std::unique_ptr<Source> kept = open_source({cd_path(stays.cue, same.id), 0});
	Bytes heard(176400), heard_same(176400);
	ASSERT_EQ(held->read(heard.data(), heard.size()), heard.size());
	ASSERT_EQ(kept->read(heard_same.data(), heard_same.size()), heard_same.size());
	std::this_thread::sleep_for(std::chrono::milliseconds(700));        // read as far ahead as it goes
	const cd_test::Disc other = cd_test::write_disc("cd-changed", {{"", "", 3700, false, Bytes(3700 * 2352, 0x11)}, {"", "", 200, false, Bytes(200 * 2352, 0x11)}});
	std::this_thread::sleep_for(std::chrono::milliseconds(2100));       // the pause
	const auto listen = [&] {
		uint8_t piece[23520];
		for (size_t n; (n = held->read(piece, sizeof piece)) > 0;) heard.insert(heard.end(), piece, piece + n);
	};
	std::string why;
	try {
		listen();
	} catch (const SourceError& e) {
		why = e.what();
	}
	EXPECT_NE(why.find("another disc is in the drive now"), std::string::npos) << why;
	ASSERT_LE(heard.size(), 3600 * 2352u);
	EXPECT_GT(heard.size(), 30 * 176400u);                               // what was read ahead
	EXPECT_TRUE(std::equal(heard.begin(), heard.end(), old_disc.all.begin())) << "the other disc's audio came under the old track's name";
	// Nor at any other place of the track, or in another track of the old disc.
	uint8_t piece[2352];
	ASSERT_TRUE(held->seek(47));
	EXPECT_THROW(held->read(piece, sizeof piece), SourceError);
	EXPECT_THROW(open_source({cd_path(old_disc.cue, disc.id), 1}), SourceError);
	// The disc in the drive now plays, the old track still held.
	CdDisc now;
	ASSERT_TRUE(read_cd(old_disc.cue, now));
	ASSERT_NE(now.id, disc.id);
	const std::unique_ptr<Source> fresh = open_source({cd_path(old_disc.cue, now.id), 1});
	EXPECT_EQ(everything(*fresh), Bytes(200 * 2352, 0x11));
	const Bytes rest = everything(*kept);
	heard_same.insert(heard_same.end(), rest.begin(), rest.end());
	EXPECT_TRUE(heard_same == Bytes(stays.all.begin(), stays.all.begin() + 3600 * 2352));
}

// On a real drive with a disc of music in it (ARIETTA_TEST_CD_DRIVE=/dev/sr0; silent: nothing
// is played, the disc is only read): a minute read as fast as the drive gives it, then the last
// twenty seconds of the first track and ten of the second taken at the pace of the music, as the
// player takes them. It prints what it measured; the waits at that pace are what it checks.
TEST(Cd, OnADriveOfOnesOwn) {
	const char* drive = std::getenv("ARIETTA_TEST_CD_DRIVE");
	if (!drive) GTEST_SKIP() << "set ARIETTA_TEST_CD_DRIVE to a drive with a disc of music in it";
	CdDisc disc;
	std::string why;
	ASSERT_TRUE(read_cd(drive, disc, &why)) << why;
	ASSERT_GE(disc.tracks.size(), 2u);
	uint8_t piece[17640];   // a tenth of a second
	{
		const std::unique_ptr<Source> track = open_source({cd_path(drive, disc.id), 0});
		const auto t = std::chrono::steady_clock::now();
		double longest = 0, got = 0;
		while (got < std::min(60.0, disc.tracks[0].seconds() - 1)) {
			const auto r = std::chrono::steady_clock::now();
			const size_t n = track->read(piece, sizeof piece);
			longest = std::max(longest, seconds_since(r));
			if (n == 0) break;
			got += n / 176400.0;
		}
		std::printf("as fast as it gives: %.0f s of music in %.1f s (%.1f times as fast as it plays), the longest wait %.2f s, %llu sectors passed over\n",
		            got, seconds_since(t), got / seconds_since(t), longest, (unsigned long long)track->damaged_frames());
	}
	const std::unique_ptr<Source> first = open_source({cd_path(drive, disc.id), 0});
	const double from = std::max(0.0, disc.tracks[0].seconds() - 20);
	ASSERT_TRUE(first->seek(from));
	const auto t = std::chrono::steady_clock::now();
	ASSERT_EQ(first->read(piece, sizeof piece), sizeof piece);
	std::printf("the first sound after a jump: %.2f s\n", seconds_since(t));
	auto due = std::chrono::steady_clock::now();
	double longest = 0;
	std::unique_ptr<Source> second;
	Source* now = first.get();
	for (int tenth = 0; tenth < 300; ++tenth) {
		due += std::chrono::milliseconds(100);
		std::this_thread::sleep_until(due);
		const auto r = std::chrono::steady_clock::now();
		size_t n = now->read(piece, sizeof piece);
		if (n < sizeof piece && !second) {
			// The track ends: the next is opened while this one is still held, as the player does.
			second = open_source({cd_path(drive, disc.id), 1});
			now = second.get();
			n += now->read(piece + n, sizeof piece - n);
		}
		longest = std::max(longest, seconds_since(r));
		ASSERT_EQ(n, sizeof piece) << tenth;
	}
	std::printf("at the pace of the music, across the change of track: the longest wait %.3f s\n", longest);
	EXPECT_LT(longest, 0.5);
}

// A DTS CD in the drive is what its rip is: its DTS is decoded, and goes to a receiver as bursts.
TEST(Cd, ADtsCdInTheDrive) {
	DOLBY_TEST_NEEDS("dca");
	const std::vector<Bytes> frames = dolby_test::dts_cd_frames(2.0, 71);
	Bytes samples = dolby_test::dts_cd(frames);
	const size_t sectors = (samples.size() + 2351) / 2352;
	const cd_test::Disc image = cd_test::write_disc("cd-dts", {{"Surround", "", sectors, false, samples}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	const TrackRef ref{cd_path(image.cue, disc.id), 0};
	const std::unique_ptr<Source> decoded = open_source(ref);
	EXPECT_EQ(decoded->format().channels, 6u);
	EXPECT_EQ(decoded->format().pcm, PcmFormat::F32);
	EXPECT_TRUE(decoded->coded_stream().carried);
	EXPECT_EQ(decoded->coded_stream().coding, Coding::Dts);
	const std::unique_ptr<Source> reference = open_source({test_files::write_file("cd-dts.dts", dolby_test::joined(frames))});
	const Bytes expected = everything(*reference);
	const Bytes heard = everything(*decoded);
	ASSERT_GE(heard.size(), expected.size());
	EXPECT_TRUE(std::equal(expected.begin(), expected.end(), heard.begin()));

	BurstPacker packer(Coding::Dts);
	Bytes bursts;
	for (const Bytes& f : frames) packer.put(f.data(), f.size(), bursts);
	packer.finish(bursts);
	const std::unique_ptr<Source> stream = open_bitstream(ref, *decoded, Coding::None);
	EXPECT_EQ(stream->format().kind, SampleKind::Coded);
	EXPECT_EQ(everything(*stream), bursts);
}

// Several threads open discs: the one that watches the drives, the player's, the ripper's. libcdio
// up to 2.3 (Debian 13, Ubuntu 26.04 and Fedora 44 have such) takes a cue sheet apart with strtok, whose
// place in the text is the whole program's: two at once read on in each other's lines, and a disc
// that was there was refused.
TEST(Cd, ADiscReadByManyThreadsAtOnceIsThatDisc) {
	const cd_test::Disc image = cd_test::write_disc("cd-many-threads", std::vector<cd_test::Track>(8, cd_test::Track{"", "", 30}));
	CdDisc alone;
	ASSERT_TRUE(read_cd(image.cue, alone));
	ASSERT_EQ(alone.tracks.size(), 8u);
	std::atomic<int> refused{0}, another{0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t)
		threads.emplace_back([&] {
			for (int i = 0; i < 250; ++i) {
				CdDisc disc;
				if (!read_cd(image.cue, disc)) ++refused;
				else if (disc.id != alone.id) ++another;
			}
		});
	for (std::thread& t : threads) t.join();
	EXPECT_EQ(refused, 0);
	EXPECT_EQ(another, 0);
}

// The same libcdio ended the whole program ("Assertion `0' failed") where two threads had
// something to say in its log at the same moment, if only that a drive cannot be opened.
TEST(Cd, ManyThreadsRefusedAtOnceDoNotEndTheProgram) {
#ifdef _WIN32
	const std::string none = "Q:";
#else
	const std::string none = (test_files::temp_dir() / "no-such-drive").generic_string();
#endif
	std::atomic<int> refused{0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 4; ++t)
		threads.emplace_back([&] {
			CdDisc disc;
			for (int i = 0; i < 5000; ++i) refused += !read_cd(none, disc);
		});
	for (std::thread& t : threads) t.join();
	EXPECT_EQ(refused, 4 * 5000);
}

#else

TEST(Cd, WithoutLibcdioThereAreNoDrives) {
	EXPECT_FALSE(cd_support());
	EXPECT_THROW(open_source({cd_path("/dev/sr0", "x"), 0}), SourceError);
}

#endif
