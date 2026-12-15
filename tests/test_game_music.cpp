// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "engine/game_music.h"
#include "engine/source.h"
#include "game_music_files.h"
#include "library/probe.h"

using namespace arietta;
namespace gm = game_music_files;

namespace {

std::vector<int16_t> read_all(Source& src, size_t most_frames = SIZE_MAX) {
	std::vector<int16_t> out;
	std::vector<uint8_t> buf(4096 * 4);
	while (out.size() / 2 < most_frames) {
		const size_t n = src.read(buf.data(), std::min(buf.size(), (most_frames - out.size() / 2) * 4));
		if (n == 0) break;
		for (size_t i = 0; i + 1 < n; i += 2) out.push_back((int16_t)(buf[i] | (buf[i + 1] << 8)));
	}
	return out;
}

// The pitch of the left channel over a stretch, from how often it changes sign.
double pitch(const std::vector<int16_t>& s, size_t from_frame, size_t frames, uint32_t rate) {
	int changes = 0;
	for (size_t f = from_frame + 1; f < from_frame + frames && f * 2 < s.size(); ++f)
		if ((s[f * 2] >= 0) != (s[(f - 1) * 2] >= 0)) ++changes;
	return changes / 2.0 / ((double)frames / rate);
}

double rms(const std::vector<int16_t>& s, size_t from_frame, size_t frames) {
	double sum = 0;
	for (size_t f = from_frame; f < from_frame + frames; ++f) sum += (double)s[f * 2] * s[f * 2];
	return std::sqrt(sum / (double)frames);
}

const std::vector<gm::NsfeSong> kSongs = {{440, "First Song", 1500, 500}, {660, "Second Song", 1000, -1}, {880, "", -1, -1}};

// An environment variable for as long as a test needs it (helpers started meanwhile have it too).
class EnvFor {
public:
	EnvFor(const char* name, const char* value) : name_(name) { set(value); }
	EnvFor(const EnvFor&) = delete;
	EnvFor& operator=(const EnvFor&) = delete;
	~EnvFor() { set(nullptr); }

private:
	void set(const char* value) {
#ifdef _WIN32
		_putenv_s(name_, value ? value : "");
#else
		if (value) setenv(name_, value, 1);
		else unsetenv(name_);
#endif
	}
	const char* name_;
};

}  // namespace

TEST(GameMusic, KnownByTheEndingOfTheName) {
	for (const char* name : {"a.nsf", "B.NSFE", "x/y.spc", "song.vgm", "song.VGZ", "z.gbs", "z.gym", "z.hes", "z.kss", "z.ay", "z.sap"}) EXPECT_TRUE(is_game_music(name)) << name;
	for (const char* name : {"a.mod", "a.flac", "nsf", "a.nsf.txt", "a.spcx"}) EXPECT_FALSE(is_game_music(name)) << name;
}

// A game's songs in one file: a track each, with the names the file gives them and the lengths
// it says; one it says nothing of is played for two and a half minutes and faded for 8 s.
TEST(GameMusic, AGamesSongsAreATrackEach) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	const std::string path = test_files::write_file("game.nsfe", gm::nsfe(kSongs));
	const std::vector<GameSong> songs = game_songs(path);
	ASSERT_EQ(songs.size(), 3u);
	EXPECT_EQ(songs[0].title, "First Song");
	EXPECT_EQ(songs[1].title, "Second Song");
	EXPECT_EQ(songs[2].title, "");
	EXPECT_EQ(songs[0].game, "Made Up Game");
	EXPECT_EQ(songs[0].author, "A Composer");
	EXPECT_EQ(songs[0].date, "1991");
	EXPECT_EQ(songs[0].kind, "NSFE");
	EXPECT_EQ(songs[0].system, "Nintendo NES");
	EXPECT_EQ(songs[0].rate, 48000u);
	// (Game Music Emu 0.6.6 does not read an NSFe's fades: its lengths are played without one.)
	EXPECT_DOUBLE_EQ(songs[0].seconds, 1.5);
	EXPECT_DOUBLE_EQ(songs[1].seconds, 1.0);
	EXPECT_DOUBLE_EQ(songs[2].seconds, 158.0);

	const std::vector<TrackRef> tracks = expand_path(path);
	ASSERT_EQ(tracks.size(), 3u);
	for (int i = 0; i < 3; ++i) EXPECT_EQ(tracks[(size_t)i].subtrack, i);

	for (int i = 0; i < 2; ++i) {
		std::unique_ptr<Source> src = open_source(tracks[(size_t)i]);
		EXPECT_EQ(src->codec(), "NSFE (Nintendo NES)");
		EXPECT_EQ(src->format().kind, SampleKind::PCM);
		EXPECT_EQ(src->format().pcm, PcmFormat::S16);
		EXPECT_EQ(src->format().rate, 48000u);
		EXPECT_EQ(src->format().channels, 2u);
		EXPECT_EQ(src->info().title, kSongs[(size_t)i].title);
		EXPECT_EQ(src->info().album, "Made Up Game");
		EXPECT_EQ(src->info().artist, "A Composer");
		EXPECT_EQ(src->info().track_number, (unsigned)i + 1);
		const std::vector<int16_t> s = read_all(*src);
		// Every frame of what is to be played, and not one more.
		EXPECT_EQ(s.size() / 2, (size_t)(kSongs[(size_t)i].time_ms * 48));
		EXPECT_NEAR(pitch(s, 4800, 38400, 48000), gm::nes_pitch(gm::nes_period(kSongs[(size_t)i].hz)), 3.0) << "song " << i;
		EXPECT_GT(rms(s, 4800, 38400), 3000.0);
	}
	std::unique_ptr<Source> third = open_source(tracks[2]);
	EXPECT_EQ(third->info().title, "Track 3");
	EXPECT_DOUBLE_EQ(third->duration(), 158.0);
	EXPECT_THROW(open_source({path, 3}), SourceError);
}

// A jump lands where a straight read is, forward, back, and into the fade (a start of the song
// again, which is what a jump back is, forgets the fade unless it is set again).
TEST(GameMusic, AJumpLandsWhereAStraightReadIs) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	const std::string path = test_files::write_file("jumps.vgm", gm::vgm(440, 880, true));
	std::unique_ptr<Source> straight = open_source({path});
	const uint32_t rate = straight->format().rate;
	ASSERT_DOUBLE_EQ(straight->duration(), 10.5);   // half a second, the loop twice, 8 s of fade
	const std::vector<int16_t> all = read_all(*straight);
	ASSERT_EQ(all.size() / 2, (size_t)(10.5 * rate));
	// The fade: loud before it, nothing at its end.
	EXPECT_GT(rms(all, (size_t)(2.0 * rate), rate / 4), 3000.0);
	EXPECT_LT(rms(all, (size_t)(10.4 * rate), rate / 10), 100.0);
	EXPECT_LT(rms(all, (size_t)(6.5 * rate), rate / 10), rms(all, (size_t)(2.0 * rate), rate / 10) * 0.8);

	std::unique_ptr<Source> src = open_source({path});
	const auto same_as_straight = [&](double at, size_t frames) {
		ASSERT_TRUE(src->seek(at));
		const std::vector<int16_t> got = read_all(*src, frames);
		const size_t from = (size_t)std::llround(at * rate);
		ASSERT_EQ(got.size(), std::min(frames, all.size() / 2 - from) * 2) << "at " << at;
		EXPECT_TRUE(std::equal(got.begin(), got.end(), all.begin() + (std::ptrdiff_t)from * 2)) << "at " << at;
	};
	same_as_straight(1.25, rate);
	same_as_straight(0.3, rate);     // back
	same_as_straight(7.0, rate);     // into the fade
	same_as_straight(9.0, rate);
	same_as_straight(4.0, rate);     // back into the fade
	same_as_straight(10.0, 4 * rate);  // to the end
	EXPECT_EQ(read_all(*src).size(), 0u);
}

// The emulator runs in a helper process: what comes from it is, to the sample, what the emulator
// makes here, also far into a song (the way there is asked for in steps) and back again; where no
// helper can be started, the emulator runs here.
TEST(GameMusic, TheEmulatorRunsInAHelper) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	const std::string path = test_files::write_file("helper.nsfe", gm::nsfe(kSongs));
	const TrackRef third{path, 2};
	std::unique_ptr<Source> here = open_game_music_here(third);
	std::unique_ptr<Source> there = open_game_music(third);
	EXPECT_DOUBLE_EQ(there->duration(), here->duration());
	EXPECT_EQ(there->codec(), here->codec());
	EXPECT_EQ(there->info().title, "Track 3");
	EXPECT_EQ(there->info().album, here->info().album);
	EXPECT_EQ(there->info().track_number, 3u);
	EXPECT_EQ(there->format().rate, here->format().rate);
	const auto same_at = [&](Source& a, Source& b, double at) {
		ASSERT_TRUE(a.seek(at));
		ASSERT_TRUE(b.seek(at));
		const std::vector<int16_t> x = read_all(a, 30000), y = read_all(b, 30000);
		ASSERT_EQ(x.size(), 60000u) << "at " << at;
		EXPECT_EQ(x, y) << "at " << at;
	};
	EXPECT_EQ(read_all(*there, 30000), read_all(*here, 30000));
	same_at(*there, *here, 100.0);     // some twenty questions on the way
	same_at(*there, *here, 20.0);      // back: from the beginning again
	same_at(*there, *here, 150.0);     // into the fade
	EXPECT_EQ(game_songs(path).size(), 3u);
	// Without a helper the emulator runs here. Not under QEMU's user mode (tools/distro_check.sh
	// debian-13-arm64): it makes a child with fork where glibc's posix_spawn shares memory with it,
	// so a program that is not there seems to start, and ends at once.
	if (!std::getenv("ARIETTA_TEST_EMULATED")) {
		EnvFor none("ARIETTA_PROBE", "/nowhere/arietta-probe");
		std::unique_ptr<Source> alone = open_game_music(third);
		same_at(*alone, *here, 100.0);
		EXPECT_EQ(game_songs(path).size(), 3u);
	}
}

// A helper that dies or stops answering ends its song with a reason, and nothing else: what the
// emulator does goes no further than its own process. One that failed is not asked again.
TEST(GameMusic, AHelperThatDiesOrHangsEndsItsSongAndNothingElse) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	const std::string path = test_files::write_file("faults.vgm", gm::vgm(440, 880, false));
	uint8_t buf[4096];
	const auto fails_with = [&](Source& src, const std::string& words) {
		try {
			src.read(buf, sizeof buf);
			ADD_FAILURE() << "it played";
		} catch (const SourceError& e) {
			EXPECT_NE(std::string(e.what()).find(words), std::string::npos) << e.what();
		}
		EXPECT_THROW(src.read(buf, sizeof buf), SourceError);
	};
	{
		const EnvFor fault("ARIETTA_GAME_MUSIC_FAULT", "die");
		std::unique_ptr<Source> src = open_source({path});   // (no piece is asked for yet)
		fails_with(*src, "its helper process ended");
	}
	{
		const EnvFor fault("ARIETTA_GAME_MUSIC_FAULT", "hang");
		const EnvFor wait("ARIETTA_GAME_MUSIC_WAIT", "300");
		std::unique_ptr<Source> src = open_source({path});
		const auto t0 = std::chrono::steady_clock::now();
		fails_with(*src, "took longer than 1 s");
		EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
	}
	std::unique_ptr<Source> src = open_source({path});
	EXPECT_EQ(read_all(*src).size() / 2, (size_t)(1.5 * 48000));
}

// What the fuzzer found first (2026-12-08), made small: 77 bytes of VGM (a header of zeros but for
// the place of the loop, then a write to a second SN76489, a sample for the YM2612 that waits, the
// end), on which Game Music Emu runs its SN76489 to a time before the last, an assertion that
// distributions leave in. With the emulator in the player's process that took the whole program
// down; in the helper it ends its song with the reason. (A libgme without its assertions plays
// something of it, which is as well.)
TEST(GameMusic, AFileThatBreaksTheEmulatorEndsOnlyItsSong) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	test_files::Bytes vgm(0x4D, 0);
	std::memcpy(vgm.data(), "Vgm ", 4);
	vgm[0x1C] = 0x2D;   // the loop begins this far after the field: at 0x49
	const uint8_t commands[] = {0x30, 0x00, 0x8F, 0x66};
	std::memcpy(vgm.data() + 0x49, commands, sizeof commands);
	const std::string path = test_files::write_file("breaks-the-emulator.vgm", vgm);
	const EnvFor wait("ARIETTA_GAME_MUSIC_WAIT", "5000");
	try {
		std::unique_ptr<Source> src = open_source({path});
		read_all(*src, 10 * 48000);
	} catch (const SourceError& e) {
		EXPECT_NE(std::string(e.what()).find("Game Music Emu"), std::string::npos) << e.what();
	}
}

// A rip's list of songs beside its file: the songs are the list's, in its order, with the names,
// lengths and fades it gives and the game and composer it names, in the player, in the library's
// reader and where the file is handed over; a list handed over is the game's songs. A list that
// names a song the file does not have is not used.
TEST(GameMusic, ARipsListOfSongsBesideItsFile) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	std::filesystem::create_directories(test_files::temp_dir() / "listed");
	const std::string nsf = test_files::write_file("listed/game.nsf", gm::nsf({440, 660, 880}));
	std::vector<GameSong> songs = game_songs(nsf);
	ASSERT_EQ(songs.size(), 3u);   // without a list: no names, two and a half minutes and a fade
	EXPECT_EQ(songs[0].title, "");
	EXPECT_DOUBLE_EQ(songs[0].seconds, 158.0);
	EXPECT_EQ(game_list_beside(nsf), "");

	// (libgme takes the game's name from such a list only where it also names a composer, an
	// engineer, a ripper or a tagger, as the lists of rips do.)
	const std::string text = "# @TITLE Made Up Game From The List\n# @ARTIST Somebody Else\n# @COMPOSER Somebody Else\n# @RIPPER A Ripper\n"
	                         "game.nsf::NSF,3,The Third First,0:02,,1\ngame.nsf::NSF,1,The First Second,0:01.500\n";
	const std::string list = test_files::write_file("listed/game.m3u", test_files::Bytes(text.begin(), text.end()));
	EXPECT_EQ(game_list_beside(nsf), list);
	songs = game_songs(nsf);
	ASSERT_EQ(songs.size(), 2u);
	// (The game's name and composer from the list: Game Music Emu takes them from 0.6.4 on, as
	// its changes say and Ubuntu 26.04's 0.6.4 does; 0.6.3 does not. The songs' names, lengths
	// and order all do.)
	const bool names_of_the_list = game_music_emu_version() >= 0x000604;
	const std::string game = names_of_the_list ? "Made Up Game From The List" : "Made Up Game";
	EXPECT_EQ(songs[0].title, "The Third First");
	EXPECT_EQ(songs[0].game, game);
	EXPECT_EQ(songs[0].author, names_of_the_list ? "Somebody Else" : "A Composer");
	EXPECT_DOUBLE_EQ(songs[0].seconds, game_music_emu_version() >= 0x000604 ? 3.0 : 2.0);   // (and its fade, where libgme says it)
	EXPECT_EQ(songs[1].title, "The First Second");
	EXPECT_DOUBLE_EQ(songs[1].seconds, 1.5);
	// The list's first song is the file's third.
	std::unique_ptr<Source> first = open_source({nsf, 0});
	EXPECT_EQ(first->info().title, "The Third First");
	EXPECT_EQ(first->info().album, game);
	const std::vector<int16_t> s = read_all(*first);
	EXPECT_EQ(s.size() / 2, (size_t)std::llround(songs[0].seconds * 48000));
	EXPECT_NEAR(pitch(s, 4800, 24000, 48000), gm::nes_pitch(gm::nes_period(880)), 3.0);
	EXPECT_EQ(expand_path(nsf).size(), 2u);
	const std::vector<TrackRef> handed = expand_path(list);
	ASSERT_EQ(handed.size(), 2u);
	EXPECT_EQ(handed[1].path, nsf);
	EXPECT_EQ(handed[1].subtrack, 1);
	FileRecord r = probe_file(nsf);
	ASSERT_EQ(r.tracks.size(), 2u) << r.problem;
	EXPECT_EQ(r.tracks[1].tags.title, "The First Second");
	EXPECT_EQ(r.tracks[1].tags.album, game);

	const std::string plain = "#EXTM3U\nsong.flac\n";   // an ordinary playlist of the same name
	test_files::write_file("listed/game.m3u", test_files::Bytes(plain.begin(), plain.end()));
	EXPECT_EQ(game_list_beside(nsf), "");
	EXPECT_EQ(game_songs(nsf).size(), 3u);
	const std::string wrong = "game.nsf::NSF,1,One\ngame.nsf::NSF,9,Not There\n";
	test_files::write_file("listed/game.m3u", test_files::Bytes(wrong.begin(), wrong.end()));
	songs = game_songs(nsf);
	ASSERT_EQ(songs.size(), 3u);
	EXPECT_EQ(songs[0].title, "");
	EXPECT_EQ(open_source({nsf, 2})->info().title, "Track 3");
}

// A song in a file of its own: its tag's names, the length and fade it names; the Super
// Nintendo's at the rate its sound chip makes. A song that is silent ends (after two seconds of
// silence here, where it is silent from the start): the jingles of a game end so.
TEST(GameMusic, ASongInAFileOfItsOwn) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	const std::string vgm = test_files::write_file("tune.vgm", gm::vgm(440, 880, false));
	ASSERT_EQ(expand_path(vgm).size(), 1u);
	EXPECT_EQ(expand_path(vgm)[0].subtrack, -1);
	std::unique_ptr<Source> src = open_source({vgm});
	EXPECT_EQ(src->info().title, "Made Up Tune");
	EXPECT_EQ(src->info().album, "Made Up Game");
	EXPECT_EQ(src->info().date, "1987");
	EXPECT_EQ(src->info().track_number, 0u);
	EXPECT_DOUBLE_EQ(src->duration(), 1.5);   // it ends by itself: no fade
	const std::vector<int16_t> s = read_all(*src);
	EXPECT_EQ(s.size() / 2, (size_t)(1.5 * 48000));
	EXPECT_NEAR(pitch(s, 2400, 19200, 48000), gm::sn_pitch(gm::sn_divider(440)), 3.0);
	EXPECT_NEAR(pitch(s, 26400, 40000, 48000), gm::sn_pitch(gm::sn_divider(880)), 3.0);

	const std::string spc = test_files::write_file("quiet.spc", gm::spc("Quiet Song", 3, 1000));
	std::unique_ptr<Source> snes = open_source({spc});
	EXPECT_EQ(snes->format().rate, 32000u);
	EXPECT_EQ(snes->codec(), "SPC (Super Nintendo)");
	EXPECT_EQ(snes->info().title, "Quiet Song");
	EXPECT_DOUBLE_EQ(snes->duration(), game_music_emu_version() >= 0x000605 ? 4.0 : 3.0);   // (the fade its tag names: libgme says it from 0.6.5 on)
	const std::vector<int16_t> silence = read_all(*snes);
	EXPECT_GT(silence.size() / 2, (size_t)32000);
	EXPECT_LT(silence.size() / 2, (size_t)(3 * 32000));
	EXPECT_TRUE(std::all_of(silence.begin(), silence.end(), [](int16_t v) { return v == 0; }));
}

// What is not game music under such a name, or is cut short, is refused with a reason.
TEST(GameMusic, WhatIsNoGameMusicIsRefused) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	test_files::Bytes noise(5000);
	for (size_t i = 0; i < noise.size(); ++i) noise[i] = (uint8_t)(i * 2654435761u >> 13);
	const std::string garbage = test_files::write_file("garbage.nsf", noise);
	EXPECT_THROW(open_source({garbage}), SourceError);
	EXPECT_THROW(game_songs(garbage), SourceError);
	EXPECT_EQ(expand_path(garbage).size(), 1u);   // (what it is is said when it is opened)
	test_files::Bytes cut = gm::nsfe(kSongs);
	cut.resize(40);
	const std::string short_one = test_files::write_file("cut.nsfe", cut);
	EXPECT_THROW(open_source({short_one}), SourceError);
	FileRecord r = probe_file(short_one);
	EXPECT_TRUE(r.tracks.empty());
	EXPECT_FALSE(r.problem.empty());
}

// In the library: a track per song, numbered, with the file's names; a song without a name has
// none (the library calls it by its number); one song is the file.
TEST(Probe, GameMusic) {
	if (!game_music_plays()) GTEST_SKIP() << "built without Game Music Emu";
	EXPECT_TRUE(is_audio_file("Game.NSF"));
	EXPECT_TRUE(is_audio_file("tune.vgz"));
	FileRecord r = probe_file(test_files::write_file("probe-game.nsfe", gm::nsfe(kSongs)));
	ASSERT_EQ(r.tracks.size(), 3u) << r.problem;
	for (int i = 0; i < 3; ++i) {
		const TrackRecord& t = r.tracks[(size_t)i];
		EXPECT_EQ(t.subtrack, i);
		EXPECT_EQ(t.tags.title, kSongs[(size_t)i].title);
		EXPECT_EQ(t.tags.album, "Made Up Game");
		ASSERT_EQ(t.tags.artists.size(), 1u);
		EXPECT_EQ(t.tags.artists[0], "A Composer");
		EXPECT_EQ(t.tags.date, "1991");
		EXPECT_EQ(t.tags.track, i + 1);
		EXPECT_EQ(t.tags.track_total, 3);
		EXPECT_EQ(t.audio.format, "NSFE");
		EXPECT_EQ(t.audio.rate, 48000);
		EXPECT_EQ(t.audio.channels, 2);
		EXPECT_EQ(t.audio.bits, 16);
		EXPECT_FALSE(t.audio.lossless);
	}
	EXPECT_DOUBLE_EQ(r.tracks[0].audio.seconds, 1.5);
	EXPECT_DOUBLE_EQ(r.tracks[2].audio.seconds, 158.0);
	FileRecord one = probe_file(test_files::write_file("probe-tune.vgm", gm::vgm(440, 880, true, "One Tune")));
	ASSERT_EQ(one.tracks.size(), 1u) << one.problem;
	EXPECT_EQ(one.tracks[0].subtrack, -1);
	EXPECT_EQ(one.tracks[0].tags.title, "One Tune");
	EXPECT_EQ(one.tracks[0].tags.track, 0);
	EXPECT_DOUBLE_EQ(one.tracks[0].audio.seconds, 10.5);
}
