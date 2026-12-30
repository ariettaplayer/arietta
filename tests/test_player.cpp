// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player loop, with a fake output: what is heard, in which order, and what the controls do.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <random>
#include <thread>

#include "mp2_tone.h"
#include "cd_test_image.h"
#include "dst_test_encoder.h"
#include "engine/bitstream.h"
#include "engine/encoder.h"
#include "engine/cd_drive.h"
#include "engine/convolver.h"
#include "engine/correction.h"
#include "engine/crossfeed.h"
#include "engine/dsd_to_pcm.h"
#include "engine/pcm_to_dsd.h"
#include "engine/loudness.h"
#include "engine/player.h"
#include "engine/processor.h"
#include "engine/recoveries.h"
#include "engine/speed.h"
#include "library/tag_writer.h"
#include "fake_output.h"
#include "fake_station.h"
#include "tag_test_files.h"
#include "test_files.h"
#include "dolby_test_frames.h"

using namespace arietta;
using test_files::Bytes;

namespace {

constexpr unsigned kRate = 8000;           // mono 16-bit: 16000 bytes per second
constexpr size_t kSecond = kRate * 2;

Bytes operator+(Bytes a, const Bytes& b) {
	a.insert(a.end(), b.begin(), b.end());
	return a;
}
Bytes part(const Bytes& v, size_t from, size_t to = SIZE_MAX) {
	to = std::min(to, v.size());
	return Bytes(v.begin() + (long)from, v.begin() + (long)to);
}

// A WAV track with content that is different everywhere, and the samples it holds.
struct Track {
	TrackRef ref;
	Bytes audio;
};
Track wav_track(const std::string& name, double seconds, unsigned seed, unsigned rate = kRate) {
	std::mt19937 rng(seed);
	Bytes audio((size_t)(seconds * rate) * 2);
	for (auto& b : audio) b = (uint8_t)rng();
	return {{test_files::write_file(name, test_files::wav(1, rate, 16, audio))}, audio};
}
Track dsd_track(const std::string& name, unsigned frames, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes audio((size_t)frames * 4704 * 2);
	for (auto& b : audio) b = rng() % 20 == 0 ? (uint8_t)rng() : (uint8_t)0x69;
	return {{test_files::write_file(name, test_files::dsdiff_plain(2, audio))}, audio};
}

// A player on a fake output, running in its own thread, with everything it reports recorded.
struct Rig {
	std::shared_ptr<fake::State> out = std::make_shared<fake::State>();
	Player player{std::make_unique<fake::Output>(out)};
	std::mutex mutex;
	std::vector<size_t> tracks;                 // on_track, in order
	std::vector<NowPlaying> now_playing;
	std::vector<std::string> errors, notices;
	std::vector<std::string> paths;             // on_output_path, in order
	struct Progress {
		double position;
		bool paused;
	};
	std::vector<Progress> progress;             // on_progress, in order
	std::vector<double> volumes;                // on_volume, in order
	struct Left {
		uint64_t id;
		double position;
		bool ended;
	};
	std::vector<Left> lefts;                    // on_left, in order
	std::vector<Interruption> interruptions;    // on_interruption, in order
	std::atomic<bool> done{false};
	std::atomic<int> idles{0};                  // on_idle
	std::atomic<int> stops_after{0};            // on_stopped_after ...
	std::atomic<uint64_t> next_after_stop{0};   // ... and what it said would have come next
	std::atomic<double> seconds_after_stop{0};  // ... and where in it
	std::thread thread;

	// `interruptions`: whether it hears of them as they happen (on_interruption), or in words at a
	// stream's end, as the command line does.
	explicit Rig(bool interruptions = true) {
		PlayerEvents events{
			[this](const NowPlaying& np) {
				std::lock_guard lock(mutex);
				tracks.push_back(np.index);
				now_playing.push_back(np);
			},
			[this](double position, double, bool paused) {
				std::lock_guard lock(mutex);
				progress.push_back({position, paused});
			},
			[this](const std::string& e) {
				std::lock_guard lock(mutex);
				errors.push_back(e);
			},
			[this](const std::string& n) {
				std::lock_guard lock(mutex);
				notices.push_back(n);
			},
			[this](const std::string& path) {
				std::lock_guard lock(mutex);
				paths.push_back(path);
			},
			[this](double db) {
				std::lock_guard lock(mutex);
				volumes.push_back(db);
			},
			[this] { ++idles; },
			[this](uint64_t next, double seconds) {
				next_after_stop = next;
				seconds_after_stop = seconds;
				++stops_after;
			},
		};
		events.on_left = [this](const NowPlaying& np, double position, bool ended) {
			std::lock_guard lock(mutex);
			lefts.push_back({np.id, position, ended});
		};
		if (interruptions)
			events.on_interruption = [this](const Interruption& what) {
				std::lock_guard lock(mutex);
				this->interruptions.push_back(what);
			};
		player.set_events(std::move(events));
	}
	~Rig() {
		player.stop();
		if (thread.joinable()) thread.join();
	}
	void start(const std::vector<Track>& queue) {
		std::vector<TrackRef> refs;
		for (const auto& t : queue) refs.push_back(t.ref);
		thread = std::thread([this, refs] {
			player.run(refs);
			done = true;
		});
	}
	// The same with entries that carry numbers of their own (10, 20, 30 ... unless given).
	static std::vector<QueueEntry> entries(const std::vector<Track>& queue, std::vector<uint64_t> ids = {}) {
		std::vector<QueueEntry> out;
		for (size_t i = 0; i < queue.size(); ++i) out.push_back({queue[i].ref, i < ids.size() ? ids[i] : (i + 1) * 10});
		return out;
	}
	void start(std::vector<QueueEntry> queue, size_t index = 0, double seconds = 0) {
		thread = std::thread([this, queue, index, seconds] {
			player.run(queue, index, seconds);
			done = true;
		});
	}
	std::vector<uint64_t> id_order() {
		std::lock_guard lock(mutex);
		std::vector<uint64_t> ids;
		for (const NowPlaying& np : now_playing) ids.push_back(np.id);
		return ids;
	}
	// Run to the end with an output that plays everything at once.
	void run(const std::vector<Track>& queue) {
		start(queue);
		thread.join();
	}
	static bool wait_for(const std::function<bool()>& what, int ms = 5000) {
		// Under an emulator (tools/distro_check.sh debian-13-arm64) everything takes several times
		// as long: converting DSD with the steep filter took longer than five seconds there.
		if (std::getenv("ARIETTA_TEST_EMULATED")) ms *= 10;
		for (int i = 0; i < ms; ++i) {
			if (what()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return what();
	}
	// Manual output: play everything that comes until the player has finished.
	void play_to_the_end() {
		ASSERT_TRUE(wait_for([&] {
			out->play(SIZE_MAX);
			return done.load();
		}));
	}
	// Manual output: wait until the player has written at least `bytes` in total.
	bool written(uint64_t bytes) {
		return wait_for([&] { return out->written_bytes() >= bytes; });
	}
	// Manual output: wait until at least `bytes` are waiting to be played.
	bool queued(size_t bytes) {
		return wait_for([&] { return out->queued_bytes() >= bytes; });
	}
	std::vector<size_t> track_order() {
		std::lock_guard lock(mutex);
		return tracks;
	}
	Bytes heard(size_t stream = 0) { return out->snapshot().at(stream).heard; }
	Progress last_progress() {
		std::lock_guard lock(mutex);
		return progress.empty() ? Progress{-1, false} : progress.back();
	}
};

}  // namespace

TEST(Player, PlaysAQueueWithoutGaps) {
	const std::vector<Track> q = {wav_track("a.wav", 1.0, 1), wav_track("b.wav", 0.5, 2), wav_track("c.wav", 0.7, 3)};
	Rig rig;
	rig.run(q);
	ASSERT_EQ(rig.out->snapshot().size(), 1u);                 // one stream for the whole queue
	EXPECT_EQ(rig.heard(), q[0].audio + q[1].audio + q[2].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
	EXPECT_TRUE(rig.errors.empty());
	EXPECT_EQ(rig.now_playing[1].codec, "PCM_S16LE");
	EXPECT_NEAR(rig.now_playing[1].duration, 0.5, 1e-6);
}

#if ARIETTA_HAVE_CDIO
// An audio CD played from its first track to its last is the disc: one stream, every sample once,
// the pauses between tracks where the disc has them.
TEST(Player, ACdPlaysAsTheDiscIs) {
	const cd_test::Disc image = cd_test::write_disc("player-cd", {{"One", "", 120}, {"Two", "", 41}, {"Three", "", 90}}, "Disc", "Band");
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	std::vector<Track> q;
	for (int i = 0; i < 3; ++i) q.push_back({{cd_path(image.cue, disc.id), i}, {}});
	Rig rig;
	rig.out->exact = true;             // the device gets what it is given: so says the output
	rig.run(q);
	ASSERT_EQ(rig.out->snapshot().size(), 1u);
	EXPECT_EQ(rig.heard(), image.all);
	EXPECT_TRUE(rig.now_playing[0].exact);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
	EXPECT_TRUE(rig.errors.empty());
	EXPECT_EQ(rig.now_playing[1].codec, "CD");
	EXPECT_NEAR(rig.now_playing[1].duration, 41 / 75.0, 1e-9);
	EXPECT_EQ(rig.now_playing[1].not_levelled, "");
	// With "everything equally loud" on: as it is, and said so (a disc in the drive is not
	// measured; it looked as if the setting did nothing).
	Rig levelling;
	levelling.out->exact = true;
	levelling.player.set_level(LevelMode::Album);
	levelling.run(q);
	EXPECT_EQ(levelling.heard(), image.all);
	ASSERT_EQ(levelling.now_playing.size(), 3u);
	EXPECT_EQ(levelling.now_playing[0].not_levelled, "a disc in the drive is not measured");
	EXPECT_NE(levelling.now_playing[0].output_path.find("not levelled (a disc in the drive is not measured); "), std::string::npos) << levelling.now_playing[0].output_path;
	EXPECT_TRUE(levelling.now_playing[0].stages.empty());
	// Nothing is done to the samples, and the mark says so (both sides of a comparison were false
	// whatever the player did, the stand-in output never being exact).
	EXPECT_TRUE(levelling.now_playing[0].exact);
}

// What was read ahead of a disc is kept from one of its tracks to the next, and for a jump: the
// drive is not opened anew each time (which threw away up to 36 seconds of music, so that a scratch
// at the beginning of a track stopped it for seconds). Seen by a disc whose image is silent once
// it has been read ahead: opened anew, it would be silence that is heard.
TEST(Player, WhatWasReadAheadOfACdIsKeptAcrossItsTracksAndJumps) {
	const cd_test::Disc image = cd_test::write_disc("player-ahead", {{"One", "", 75}, {"Two", "", 60}, {"Three", "", 45}});
	CdDisc disc;
	ASSERT_TRUE(read_cd(image.cue, disc));
	std::vector<Track> q;
	for (int i = 0; i < 3; ++i) q.push_back({{cd_path(image.cue, disc.id), i}, {}});
	constexpr size_t second = 44100 * 4;
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = second / 4;
	rig.start(q);
	ASSERT_TRUE(rig.queued(second / 4));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));      // all of it is read by now
	test_files::write_file("player-ahead.bin", Bytes(image.all.size(), 0));
	// On into the second track, then back to a place in the first, and on to the end.
	size_t heard = 0;
	ASSERT_TRUE(Rig::wait_for([&] {
		heard += rig.out->play(std::min<size_t>(second / 50, second * 3 / 2 - heard));
		return heard >= second * 3 / 2;
	}));
	EXPECT_TRUE(rig.heard() == part(image.all, 0, heard)) << "the drive was opened anew for the next track";
	rig.player.play_at(0, 0.5);
	ASSERT_TRUE(Rig::wait_for([&] {
		if (rig.out->discard_count() == 0) rig.out->play(64);
		return rig.out->discard_count() == 1;
	}));
	const size_t before = rig.heard().size();
	rig.play_to_the_end();
	EXPECT_TRUE(part(rig.heard(), before) == part(image.all, second / 2)) << "the drive was opened anew for a jump";
	EXPECT_TRUE(rig.errors.empty()) << rig.errors[0];
}
#endif

TEST(Player, AFormatChangePlaysOutTheOldStreamFirst) {
	const std::vector<Track> q = {wav_track("r8.wav", 0.6, 4), wav_track("r11.wav", 0.4, 5, 11025), wav_track("r11b.wav", 0.3, 6, 11025)};
	Rig rig;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);
	EXPECT_EQ(streams[0].format.rate, 8000u);
	EXPECT_EQ(streams[0].heard, q[0].audio);
	EXPECT_EQ(streams[1].format.rate, 11025u);
	EXPECT_EQ(streams[1].heard, q[1].audio + q[2].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
}

TEST(Player, AFileThatCannotBePlayedIsSkipped) {
	const std::vector<Track> q = {wav_track("ok1.wav", 0.3, 7), {{(test_files::temp_dir() / "missing.wav").generic_string()}, {}}, wav_track("ok2.wav", 0.3, 8)};
	Rig rig;
	rig.run(q);
	EXPECT_EQ(rig.heard(), q[0].audio + q[2].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 2}));
	ASSERT_EQ(rig.errors.size(), 1u);
}

// The decoder is far ahead of what is heard (here: the whole queue is already in the buffer).
// "Next" must go to the track after the one being heard, not after the one being decoded.
TEST(Player, NextGoesToTheTrackAfterTheAudibleOne) {
	const std::vector<Track> q = {wav_track("n0.wav", 2, 10), wav_track("n1.wav", 2, 11), wav_track("n2.wav", 2, 12)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(6 * kSecond));           // all three tracks are decoded and queued
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);   // half a second of the first track is heard
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond / 2) + q[1].audio + q[2].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
}

TEST(Player, NextWhileTheBufferIsFull) {
	const std::vector<Track> q = {wav_track("f0.wav", 2, 13), wav_track("f1.wav", 2, 14), wav_track("f2.wav", 1, 15)};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = kSecond;                      // the buffer holds one second
	rig.start(q);
	ASSERT_TRUE(rig.written(kSecond));
	ASSERT_EQ(rig.out->play(4000), 4000u);
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] {                   // the player gets to it once it can write again
		if (rig.out->discard_count() == 0) rig.out->play(64);
		return rig.out->discard_count() == 1;
	}));
	const size_t before = rig.heard().size();
	rig.play_to_the_end();
	EXPECT_EQ(part(rig.heard(), before), q[1].audio + q[2].audio);
	EXPECT_EQ(part(rig.heard(), 0, before), part(q[0].audio, 0, before));
}

// Settings that what plays does not use are taken on without a break: the filter and level for
// DSD made into PCM, the levels of a mix, pre-emphasis, the receiver's streams and the resampling
// filter, changed while plain PCM played, each broke into the music (seen 2026-12-07). A setting
// it does use still opens it anew at its place.
TEST(Player, ASettingWhatPlaysDoesNotUseLeavesItAlone) {
	const std::vector<Track> q = {wav_track("u0.wav", 2, 31), wav_track("u1.wav", 2, 32)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(kSecond));
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
	DsdConversion steep;
	steep.filter = DsdFilter::Steep;
	steep.gain_db = 6.02;
	rig.player.set_dsd_to_pcm(steep);
	MixLevels levels;
	levels.centre_db = -6;
	levels.lfe = true;
	rig.player.set_downmix_levels(levels);
	rig.player.set_deemphasis(false);
	rig.player.set_stream_mode(Player::StreamMode::Off);
	rig.player.set_resample_filter(ResampleFilter::Gentle);
	UpsampleTo twice;
	twice.times = 2;
	rig.player.set_upsample_to(twice);                          // upsampling is off
	// The player takes its requests every round: give it some.
	for (int i = 0; i < 20; ++i) {
		rig.out->play(kSecond / 50);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	EXPECT_EQ(rig.out->discard_count(), 0);
	EXPECT_EQ(rig.out->open_count(), 1);
	// One it uses: an equaliser works on every PCM.
	const std::string eq = "Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4";
	rig.player.set_equaliser(std::make_shared<EqProfile>(parse_eq(eq, "test")));
	ASSERT_TRUE(Rig::wait_for([&] {
		rig.out->play(64);
		return rig.out->discard_count() == 1;
	}));
	rig.play_to_the_end();
	EXPECT_TRUE(rig.errors.empty());
}

// DSD made into PCM uses the filter chosen for that: another one comes in at once, at the place
// heard. The levels of a mix it does not use (two channels to two loudspeakers).
TEST(Player, TheFilterForDsdMadeIntoPcmComesInAtOnce) {
	const std::vector<Track> q = {dsd_track("ud.dff", 300, 33)};
	Rig rig;
	rig.out->manual = true;
	rig.out->refuse_dsd = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(64 * 1024));
	rig.out->play(16 * 1024);
	MixLevels levels;
	levels.centre_db = -6;
	rig.player.set_downmix_levels(levels);
	for (int i = 0; i < 10; ++i) {
		rig.out->play(1024);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	EXPECT_EQ(rig.out->discard_count(), 0);
	DsdConversion steep;
	steep.filter = DsdFilter::Steep;
	rig.player.set_dsd_to_pcm(steep);
	ASSERT_TRUE(Rig::wait_for([&] {
		rig.out->play(64);
		return rig.out->discard_count() == 1;
	}));
	rig.play_to_the_end();
	EXPECT_TRUE(rig.errors.empty());
}

TEST(Player, NextOnTheLastTrackEndsPlayback) {
	const std::vector<Track> q = {wav_track("l0.wav", 1, 16), wav_track("l1.wav", 2, 17)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(3 * kSecond));
	rig.out->play(kSecond + 1000);                    // into the last track
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	EXPECT_EQ(rig.heard(), q[0].audio + part(q[1].audio, 0, 1000));
}

// Seeking moves within the track being heard, also when the decoder is already in a later track.
TEST(Player, SeekRefersToTheAudibleTrack) {
	const std::vector<Track> q = {wav_track("s0.wav", 3, 20), wav_track("s1.wav", 1, 21)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(4 * kSecond));
	ASSERT_EQ(rig.out->play(2 * kSecond), 2 * kSecond);   // two seconds into the first track
	rig.player.seek_by(-1.5);                              // back to 0.5 s
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(rig.queued(kSecond));                      // audio from the new place
	ASSERT_EQ(rig.out->play(kSecond), kSecond);            // 0.5 s .. 1.5 s
	rig.player.seek_by(+0.25);                             // forward to 1.75 s
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 2; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 2 * kSecond) + part(q[0].audio, kSecond / 2, kSecond / 2 + kSecond) +
	                           part(q[0].audio, 7 * kSecond / 4) + q[1].audio);
}

// The output is told what is heard as it is heard (an AirPlay receiver's display shows it): each
// track with its names, from where and how long, and again after a jump in it.
TEST(Player, TheOutputIsToldWhatIsHeard) {
	const std::vector<Track> q = {wav_track("heard0.wav", 3, 30), wav_track("heard1.wav", 1, 31)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(2 * kSecond));
	ASSERT_EQ(rig.out->play(kSecond), kSecond);
	rig.player.seek_by(+1.0);                              // to 2 s
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	rig.play_to_the_end();
	std::vector<arietta::Output::Heard> shown;
	{
		std::lock_guard lock(rig.out->mutex);
		shown = rig.out->shown;
	}
	ASSERT_EQ(shown.size(), 3u);
	ASSERT_GE(rig.now_playing.size(), 3u);
	EXPECT_EQ(shown[0].title, rig.now_playing[0].info.title);
	EXPECT_EQ(shown[0].artist, rig.now_playing[0].info.artist);
	EXPECT_NEAR(shown[0].at, 0, 1e-9);
	EXPECT_NEAR(shown[0].length, 3, 1e-3);
	EXPECT_EQ(shown[1].title, shown[0].title);
	EXPECT_NEAR(shown[1].at, 2.0, 0.01);
	EXPECT_EQ(shown[2].title, rig.now_playing.back().info.title);
	EXPECT_NEAR(shown[2].at, 0, 1e-9);
	EXPECT_NEAR(shown[2].length, 1, 1e-3);
}

TEST(Player, SeekStaysInsideTheTrack) {
	const std::vector<Track> q = {wav_track("c0.wav", 4, 22), wav_track("c1.wav", 1, 23)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(5 * kSecond));
	rig.out->play(kSecond);
	rig.player.seek_by(-60);                               // before the start: the start
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(rig.queued(kSecond));
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
	rig.player.seek_by(+600);                              // past the end: one second before it
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 2; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond) + part(q[0].audio, 0, kSecond / 2) + part(q[0].audio, 3 * kSecond) + q[1].audio);
}

// "Previous" restarts the track; within its first three seconds it goes to the track before.
TEST(Player, PreviousRestartsOrGoesBack) {
	const std::vector<Track> q = {wav_track("p0.wav", 5, 24), wav_track("p1.wav", 5, 25)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(10 * kSecond));
	ASSERT_EQ(rig.out->play(5 * kSecond + kSecond / 2), 5 * kSecond + kSecond / 2);   // half a second into the second track
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
	rig.player.previous();                                 // early in the track: to the first track
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(rig.queued(4 * kSecond));
	ASSERT_EQ(rig.out->play(4 * kSecond), 4 * kSecond);    // four seconds into the first track
	rig.player.previous();                                 // late in the track: to its start
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 2; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), q[0].audio + part(q[1].audio, 0, kSecond / 2) + part(q[0].audio, 0, 4 * kSecond) + q[0].audio + q[1].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 0, 0, 1}));
}

TEST(Player, PauseAndResume) {
	const std::vector<Track> q = {wav_track("z0.wav", 1, 26)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(kSecond));
	rig.out->play(4000);
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
	EXPECT_EQ(rig.out->play(4000), 0u);                    // a paused output plays nothing
	EXPECT_FALSE(rig.done.load());
	rig.player.seek_by(-10);                               // controls still work while paused
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 4000) + q[0].audio);
}

// During a pause the listener goes to the next track: it is shown at once, at its start, and
// nothing plays until the pause ends. (Before this was handled the keys seemed dead while paused:
// the player did go there, but said so only after the pause.)
TEST(Player, NextAndPreviousWhilePausedShowTheTrackAndStayPaused) {
	const std::vector<Track> q = {wav_track("w0.wav", 5, 60), wav_track("w1.wav", 2, 61), wav_track("w2.wav", 2, 62)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(9 * kSecond));
	ASSERT_EQ(rig.out->play(4 * kSecond), 4 * kSecond);    // four seconds into the first track
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));

	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order() == std::vector<size_t>{0, 1}; }));
	ASSERT_TRUE(Rig::wait_for([&] { return rig.last_progress().paused && rig.last_progress().position == 0.0; }));
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order() == std::vector<size_t>{0, 1, 2}; }));
	rig.player.previous();                                 // at the start of the third track: back to the second
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order() == std::vector<size_t>{0, 1, 2, 1}; }));
	EXPECT_TRUE(rig.out->is_paused());
	EXPECT_EQ(rig.out->play(4000), 0u);                    // still paused: nothing is heard
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 4 * kSecond));
	EXPECT_FALSE(rig.done.load());

	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 4 * kSecond) + q[1].audio + q[2].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2, 1, 2}));
	EXPECT_EQ(rig.out->snapshot().size(), 1u);
}

// A seek during a pause shows the new position at once.
TEST(Player, SeekWhilePausedShowsTheNewPosition) {
	const std::vector<Track> q = {wav_track("k0.wav", 4, 63)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(4 * kSecond));
	ASSERT_EQ(rig.out->play(2 * kSecond), 2 * kSecond);
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
	rig.player.seek_by(-1.5);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.last_progress().paused && rig.last_progress().position == 0.5; }));
	rig.player.seek_by(+2);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.last_progress().paused && rig.last_progress().position == 2.5; }));
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 2 * kSecond));
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 2 * kSecond) + part(q[0].audio, 5 * kSecond / 2));
}

// The same when the next track needs another stream: the old one is empty after the jump, so it is
// closed without waiting for it to "play out" (which a paused output never does), and the new one
// is opened paused.
TEST(Player, NextWhilePausedAcrossAFormatChange) {
	const std::vector<Track> q = {wav_track("x8.wav", 3, 64), wav_track("x11.wav", 1, 65, 11025)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(3 * kSecond));
	ASSERT_EQ(rig.out->play(kSecond), kSecond);
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order() == std::vector<size_t>{0, 1}; }));
	EXPECT_TRUE(rig.out->is_paused());
	ASSERT_EQ(rig.out->snapshot().size(), 2u);
	EXPECT_EQ(rig.out->snapshot()[1].format.rate, 11025u);
	EXPECT_TRUE(rig.heard(1).empty());
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(0), part(q[0].audio, 0, kSecond));
	EXPECT_EQ(rig.heard(1), q[1].audio);
}

// Past the last track there is nothing: playback ends, also during a pause.
TEST(Player, NextOnTheLastTrackWhilePausedEndsPlayback) {
	const std::vector<Track> q = {wav_track("e0.wav", 2, 66)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(2 * kSecond));
	rig.out->play(kSecond);
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
	rig.player.next();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond));
}

// A pause at the very end of the queue is still a pause: the rest plays when it ends.
TEST(Player, APauseWhileTheLastAudioPlaysOutHolds) {
	const std::vector<Track> q = {wav_track("h0.wav", 1, 67)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(kSecond));
	rig.out->play(4000);
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	EXPECT_FALSE(rig.done.load());
	rig.player.toggle_pause();
	ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), q[0].audio);
}

TEST(Player, StopEndsPlayback) {
	const std::vector<Track> q = {wav_track("st.wav", 3, 27)};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = 8000;
	rig.start(q);
	ASSERT_TRUE(rig.written(8000));
	rig.player.stop();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
}

TEST(Player, AFailingOutputStopsPlaybackAndIsReported) {
	const std::vector<Track> q = {wav_track("of.wav", 3, 28)};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = 8000;
	rig.start(q);
	ASSERT_TRUE(rig.written(8000));
	rig.out->fail();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	ASSERT_EQ(rig.errors.size(), 1u);
	EXPECT_NE(rig.errors[0].find("output failed"), std::string::npos);
}

// An output that fails again and again is given up, also where each time takes a while to show: a
// receiver whose network part answers when it is opened and then no more fails every fifteen
// seconds, at the next order that keeps the session, and was opened again for ever. Such an output
// says so itself (Output::steady_after, 30 seconds for an AirPlay receiver).
TEST(Player, AnOutputThatFailsEveryFifteenSecondsIsGivenUp) {
	Recoveries often;
	for (int i = 0; i < 3; ++i, often.went_on(15.2)) EXPECT_TRUE(often.again(30)) << i;
	EXPECT_FALSE(often.again(30));
	often.went_on(1);
	EXPECT_FALSE(often.again(30));
	// Now and then is no such thing: each is got over.
	Recoveries seldom;
	for (int i = 0; i < 10; ++i, seldom.went_on(45)) EXPECT_TRUE(seldom.again(30)) << i;
	// Nor does one that fails without a sound count anew, however long it takes to say so.
	Recoveries silent;
	for (int i = 0; i < 3; ++i, silent.went_on(0)) EXPECT_TRUE(silent.again(10));
	EXPECT_FALSE(silent.again(10));
}

// How long an output takes to fail says nothing: one that opens each time and plays nothing until it is
// given up (a network player after half a minute, an endpoint after twelve seconds) was opened again for
// ever, since each failure came long after the last. Here each takes three times as long as the sound that
// would make the next a new one.
TEST(Player, AnOutputThatPlaysNothingUntilItFailsIsGivenUp) {
	const std::vector<Track> q = {wav_track("nothing.wav", 2, 43)};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = 8000;
	rig.out->steady = 0.05;
	rig.player.set_stay(true);
	rig.start(q);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->open_count() == 1; }));
	for (int n = 1; n <= 4; ++n) {
		const int opened = rig.out->open_count();
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		rig.out->fail_for_now();
		EXPECT_EQ(Rig::wait_for([&] { return rig.out->open_count() > opened; }, n > 3 ? 300 : 3000), n <= 3) << n;
	}
	EXPECT_TRUE(Rig::wait_for([&] { return rig.errors.size() == 1u; }));
}

// An output whose failures show at once is opened again as often as it asks for it now and then: an
// ASIO driver does each time a setting is changed in its panel, and four buffer sizes tried a
// quarter of a minute each ended the music. Here a fifth of a second of sound lies between them, and one of the
// two outputs says that a tenth is enough to be a new failure.
TEST(Player, AnOutputOpenedAnewNowAndThenIsNotGivenUp) {
	const std::vector<Track> q = {wav_track("anew.wav", 2, 42)};
	Rig seldom, often;
	for (Rig* rig : {&seldom, &often}) {
		rig->out->manual = true;
		rig->out->capacity = 8000;
		rig->player.set_stay(true);
		rig->start(q);
	}
	{
		std::lock_guard lock(seldom.out->mutex);
		seldom.out->steady = 0.1;
	}
	for (Rig* rig : {&seldom, &often}) ASSERT_TRUE(Rig::wait_for([&] { return rig->out->snapshot_open(); }));       // (a failure before it is open is none)
	for (int n = 1; n <= 5; ++n) {
		for (Rig* rig : {&seldom, &often}) {
			const int opened = rig->out->open_count();
			for (size_t heard = 0; heard < kSecond / 5 && rig->out->snapshot_open();) {
				const size_t more = rig->out->play(kSecond / 5 - heard);
				heard += more;
				if (more == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			rig->out->fail_for_now();
			const bool given_up = rig == &often && n > 3;
			EXPECT_EQ(Rig::wait_for([&] { return rig->out->open_count() > opened; }, given_up ? 300 : 3000), !given_up) << n;
		}
	}
	EXPECT_TRUE(seldom.errors.empty());
	EXPECT_EQ(often.errors.size(), 1u);
}

// An output failure that a new stream gets over (for example DSD over PCM that had to stop): the
// player reopens the output and carries on where the listener was.
TEST(Player, CarriesOnWhenTheOutputCanBeReopened) {
	const std::vector<Track> q = {wav_track("ro0.wav", 2, 40), wav_track("ro1.wav", 1, 41)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(3 * kSecond));
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);       // half a second is heard
	rig.out->fail_for_now();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	rig.play_to_the_end();
	const auto streams = rig.out->snapshot();
	EXPECT_EQ(streams[0].heard, part(q[0].audio, 0, kSecond / 2));
	EXPECT_EQ(streams[1].heard, part(q[0].audio, kSecond / 2) + q[1].audio);
	EXPECT_TRUE(rig.errors.empty());
	ASSERT_EQ(rig.notices.size(), 1u);
	EXPECT_NE(rig.notices[0].find("carrying on another way"), std::string::npos);
}

// The sound system runs at another rate than the file: the player resamples itself and says so.
TEST(Player, ResamplesItselfWhenTheSoundSystemWould) {
	const std::vector<Track> q = {wav_track("rs0.wav", 1.0, 50, 44100), wav_track("rs1.wav", 0.5, 51, 44100)};
	Rig rig;
	rig.out->system_rate = 48000;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);
	EXPECT_EQ(streams[0].format.rate, 44100u);                    // opened, found to be resampled, closed unused
	EXPECT_TRUE(streams[0].heard.empty());
	EXPECT_EQ(streams[1].format.rate, 48000u);
	EXPECT_EQ(streams[1].format.pcm, PcmFormat::F32);
	// Both tracks as one stream through the resampler: 66150 frames at 44.1 kHz are 72000 at 48 kHz.
	EXPECT_EQ(streams[1].heard.size(), 72000u * 4);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
	// One notice about taking over, and one per track about peaks: the test audio is full-scale noise.
	ASSERT_EQ(rig.notices.size(), 3u);
	EXPECT_NE(rig.notices[0].find("runs at 48.0 kHz"), std::string::npos);
	EXPECT_NE(rig.notices[0].find("Arietta does it instead"), std::string::npos);
	EXPECT_NE(rig.notices[1].find("above full scale after resampling"), std::string::npos);
	EXPECT_NE(rig.notices[2].find("above full scale after resampling"), std::string::npos);
	ASSERT_FALSE(rig.now_playing.empty());
	EXPECT_NE(rig.now_playing[0].output_path.find("44.1 kHz resampled to 48.0 kHz by Arietta"), std::string::npos);
	EXPECT_EQ(rig.now_playing[0].output_path.find("resampled by the sound system"), std::string::npos);
	EXPECT_FALSE(rig.now_playing[0].converted_from_dsd);
	EXPECT_TRUE(rig.errors.empty());
}

TEST(Player, LeavesResamplingToTheSoundSystemWhenToldTo) {
	const std::vector<Track> q = {wav_track("rs2.wav", 0.5, 52, 44100)};
	Rig rig;
	rig.out->system_rate = 48000;
	rig.player.set_resample_mode(Player::ResampleMode::Off);
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.rate, 44100u);
	EXPECT_EQ(streams[0].heard, q[0].audio);
	EXPECT_TRUE(rig.notices.empty());
	ASSERT_FALSE(rig.now_playing.empty());
	EXPECT_NE(rig.now_playing[0].output_path.find("resampled by the sound system"), std::string::npos);
}

// A file at the sound system's own rate is left alone.
TEST(Player, DoesNotResampleWhatNeedsNoResampling) {
	const std::vector<Track> q = {wav_track("rs3.wav", 0.5, 53, 48000)};
	Rig rig;
	rig.out->system_rate = 48000;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].heard, q[0].audio);
	EXPECT_TRUE(rig.notices.empty());
}

// DSD on an output without DSD whose sound system runs at 48 kHz: converted to PCM, then resampled.
TEST(Player, DsdIsConvertedAndThenResampled) {
	const std::vector<Track> q = {dsd_track("rsd.dff", 75, 54)};   // one second
	Rig rig;
	rig.out->refuse_dsd = true;
	rig.out->system_rate = 48000;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);
	EXPECT_EQ(streams[0].format.rate, 176400u);
	EXPECT_TRUE(streams[0].heard.empty());
	EXPECT_EQ(streams[1].format.rate, 48000u);
	EXPECT_EQ(streams[1].heard.size(), 48000u * 2 * 4);
	EXPECT_EQ(rig.notices.size(), 2u);
	ASSERT_FALSE(rig.now_playing.empty());
	const std::string& path = rig.now_playing[0].output_path;
	EXPECT_NE(path.find("converted to 176.4 kHz PCM by Arietta"), std::string::npos);
	EXPECT_NE(path.find("176.4 kHz resampled to 48.0 kHz by Arietta"), std::string::npos);
	EXPECT_LT(path.find("converted to 176.4"), path.find("resampled to 48.0"));
	EXPECT_TRUE(rig.now_playing[0].converted_from_dsd);
}

// 24-bit audio at a quarter of full scale (so that nothing clips), and its samples.
struct Track24 {
	TrackRef ref;
	std::vector<int32_t> samples;
};
Track24 wav24_track(const std::string& name, unsigned frames, unsigned seed) {
	std::mt19937 rng(seed);
	std::uniform_int_distribution<int32_t> value(-(1 << 21), (1 << 21));
	Track24 t;
	Bytes audio;
	for (unsigned i = 0; i < frames; ++i) {
		const int32_t v = value(rng);
		t.samples.push_back(v);
		for (int b = 0; b < 3; ++b) audio.push_back((uint8_t)((uint32_t)v >> (8 * b)));
	}
	t.ref = {test_files::write_file(name, test_files::wav(1, kRate, 24, audio))};
	return t;
}

// A device that takes 16 bits: 24-bit audio is reduced with dither here, not rounded by the sound system.
TEST(Player, ReducesTheBitsWithDitherForADeviceThatTakesFewer) {
	const Track24 track = wav24_track("bd0.wav", 8000, 60);
	Rig rig;
	rig.out->device_bits = 16;
	rig.player.run({track.ref});
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::S32);             // opened, the device's bits seen, closed unused
	EXPECT_TRUE(streams[0].heard.empty());
	EXPECT_EQ(streams[1].format.pcm, PcmFormat::S16);
	EXPECT_EQ(streams[1].format.bits, 16u);
	ASSERT_EQ(streams[1].heard.size(), track.samples.size() * 2);
	double worst = 0, sum = 0;
	for (size_t i = 0; i < track.samples.size(); ++i) {
		int16_t v;
		std::memcpy(&v, streams[1].heard.data() + i * 2, 2);
		const double error = v - track.samples[i] / 256.0;        // in steps of 16 bits
		worst = std::max(worst, std::fabs(error));
		sum += error;
	}
	EXPECT_LE(worst, 1.5);                                        // rounding plus dither of up to one step
	EXPECT_GT(worst, 0.6);                                        // ... and it is dithered, not just rounded
	EXPECT_LT(std::fabs(sum / (double)track.samples.size()), 0.03);
	ASSERT_EQ(rig.notices.size(), 1u);
	EXPECT_NE(rig.notices[0].find("the device takes 16 bits"), std::string::npos);
	ASSERT_FALSE(rig.now_playing.empty());
	EXPECT_NE(rig.now_playing[0].output_path.find("24-bit audio reduced to 16 bits with dither by Arietta"), std::string::npos);
}

// Nothing to reduce, or told not to: the audio goes out as it is.
TEST(Player, LeavesTheBitsAloneWhenThereIsNothingToReduce) {
	{
		const std::vector<Track> q = {wav_track("bd1.wav", 0.5, 61)};   // 16-bit audio, 16-bit device
		Rig rig;
		rig.out->device_bits = 16;
		rig.run(q);
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.heard(), q[0].audio);
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		const Track24 track = wav24_track("bd2.wav", 4000, 62);          // 24-bit audio, 32-bit device
		Rig rig;
		rig.out->device_bits = 32;
		rig.player.run({track.ref});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.pcm, PcmFormat::S32);
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		const Track24 track = wav24_track("bd3.wav", 4000, 63);          // told to leave it to the sound system
		Rig rig;
		rig.out->device_bits = 16;
		rig.player.set_output_bits(-1);
		rig.player.run({track.ref});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.pcm, PcmFormat::S32);
	}
}

// A fixed number of bits, whatever the device says; and resampling and bit reduction together.
TEST(Player, ForcedBitDepthAndBothStagesInARow) {
	const Track24 track = wav24_track("bd4.wav", 8000, 64);
	Rig rig;
	rig.out->system_rate = 16000;
	rig.player.set_output_bits(16);
	rig.player.run({track.ref});
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);                                // reduced as asked; then resampled as well
	EXPECT_EQ(streams[0].format.rate, 8000u);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::S16);
	EXPECT_TRUE(streams[0].heard.empty());
	EXPECT_EQ(streams[1].format.rate, 16000u);
	EXPECT_EQ(streams[1].format.pcm, PcmFormat::S16);
	EXPECT_EQ(streams[1].heard.size(), 16000u * 2);
	ASSERT_FALSE(rig.now_playing.empty());
	const std::string& path = rig.now_playing[0].output_path;
	EXPECT_NE(path.find("8.0 kHz resampled to 16.0 kHz by Arietta"), std::string::npos);
	EXPECT_NE(path.find("float audio reduced to 16 bits with dither by Arietta"), std::string::npos);
	EXPECT_LT(path.find("resampled to 16.0"), path.find("reduced to 16 bits"));
}

// The way in short, for a place too small for the line: how many things change the samples, here and behind,
// whether everything on it was looked at, and the device's name, all from what is known and not from the words.
TEST(Player, TheWayInShortIsWhatIsKnownOfIt) {
	const Track track = wav_track("short0.wav", 0.4, 290);
	const auto heard = [&](const std::function<void(Rig&)>& with) {
		Rig rig;
		with(rig);
		rig.run({track});
		EXPECT_FALSE(rig.now_playing.empty());
		return rig.now_playing.empty() ? NowPlaying{} : rig.now_playing[0];
	};
	const NowPlaying plain = heard([](Rig& rig) { rig.out->exact = true; });
	EXPECT_TRUE(plain.exact && plain.checked);
	EXPECT_EQ(plain.changes, 0u);
	EXPECT_EQ(plain.device, "Test DAC");
	const NowPlaying unknown = heard([](Rig&) {});               // an output that says nothing of what it does
	EXPECT_FALSE(unknown.exact || unknown.checked);
	EXPECT_EQ(unknown.changes, 0u);
	const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 800 Hz Gain -9 dB Q 2\n", "Phones"));
	const NowPlaying equalised = heard([&](Rig& rig) {
		rig.out->exact = true;
		rig.player.set_equaliser(profile);
	});
	EXPECT_FALSE(equalised.exact);
	EXPECT_EQ(equalised.changes, 1u) << equalised.output_path;
	const NowPlaying both = heard([&](Rig& rig) {                 // ... and resampled behind Arietta, which was asked to leave it
		rig.out->system_rate = 48000;
		rig.player.set_equaliser(profile);
		rig.player.set_resample_mode(Player::ResampleMode::Off);
	});
	EXPECT_EQ(both.changes, 2u) << both.output_path;
}

// What the device can do is known beforehand: the stream is opened the right way at once.
TEST(Player, PlansFromWhatTheDeviceCanDo) {
	const Track24 track = wav24_track("pl0.wav", 8000, 65);       // 24 bits at 8 kHz
	Rig rig;
	rig.out->caps.rates = {16000, 32000};                         // "an on-board chip": two rates, 16 bits
	rig.out->caps.max_bits = 16;
	rig.player.run({track.ref});
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);                                // no stream opened just to find out
	EXPECT_EQ(streams[0].format.rate, 16000u);                    // the lowest rate that loses nothing
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::S16);
	EXPECT_EQ(streams[0].heard.size(), 16000u * 2);
	ASSERT_EQ(rig.notices.size(), 2u);
	EXPECT_NE(rig.notices[0].find("this output cannot run at 8.0 kHz; Arietta resamples to 16.0 kHz"), std::string::npos);
	EXPECT_NE(rig.notices[1].find("the device takes 16 bits"), std::string::npos);
}

// DSD on a device without DSD that has 44.1 kHz but not 176.4 kHz: converted straight to 44.1 kHz.
TEST(Player, DsdIsConvertedStraightToARateTheDeviceHas) {
	const std::vector<Track> q = {dsd_track("pl1.dff", 75, 66)};  // one second
	Rig rig;
	rig.out->refuse_dsd = true;
	rig.out->caps.rates = {44100, 48000};
	rig.out->caps.max_bits = 24;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.rate, 44100u);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
	EXPECT_EQ(streams[0].heard.size(), 44100u * 2 * 4);
	ASSERT_FALSE(rig.now_playing.empty());
	EXPECT_NE(rig.now_playing[0].output_path.find("converted to 44.1 kHz PCM by Arietta"), std::string::npos);
	EXPECT_EQ(rig.now_playing[0].output_path.find("resampled"), std::string::npos);
}

// The same where the device takes DSD as DSD and it has to become PCM here (the volume is down):
// that it could have gone out as DSD must not hide that the PCM made of it needs a rate the
// device has. Until 2026-12-24 it was sent at 176.4 kHz all the same, which a device refuses.
TEST(Player, DsdConvertedForTheVolumeGoesToARateTheDeviceHas) {
	const std::vector<Track> q = {dsd_track("pl1v.dff", 75, 66)};  // one second
	Rig rig;
	rig.out->caps.rates = {44100, 48000, 88200, 96000};
	rig.out->caps.dsd_rates = {2822400};
	rig.out->caps.max_bits = 24;
	rig.player.set_volume_db(-6);
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_FALSE(streams.empty());
	EXPECT_EQ(streams.back().format.kind, SampleKind::PCM);
	EXPECT_EQ(streams.back().format.rate, 88200u);
	EXPECT_EQ(streams.back().heard.size(), 88200u * 2 * 4);
}

// The plan says one thing and the sound system does another (somebody else is playing at 48 kHz):
// one resampler from the source to the rate that is really used, not two in a row.
TEST(Player, RealityOverrulesThePlan) {
	const std::vector<Track> q = {wav_track("pl2.wav", 1.0, 67, 44100)};
	Rig rig;
	rig.out->caps.rates = {88200, 96000};                         // the plan: 88.2 kHz
	rig.out->caps.max_bits = 32;
	rig.out->system_rate = 48000;                                 // what the sound system runs at
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 2u);
	EXPECT_EQ(streams[0].format.rate, 88200u);
	EXPECT_TRUE(streams[0].heard.empty());
	EXPECT_EQ(streams[1].format.rate, 48000u);
	EXPECT_EQ(streams[1].heard.size(), 48000u * 4);
	ASSERT_FALSE(rig.now_playing.empty());
	const std::string& path = rig.now_playing[0].output_path;
	EXPECT_NE(path.find("44.1 kHz resampled to 48.0 kHz by Arietta"), std::string::npos);
	EXPECT_EQ(path.find("88.2"), std::string::npos);
}

// A stream that had to send silence because audio came too late: the listener is told.
TEST(Player, SaysWhenTheOutputRanOutOfAudio) {
	const std::vector<Track> q = {wav_track("st0.wav", 0.5, 44)};
	{
		Rig rig;
		rig.run(q);
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		Rig rig(false);
		rig.out->starved = 0.25;
		rig.run(q);
		ASSERT_EQ(rig.notices.size(), 1u);
		EXPECT_EQ(rig.notices[0], "the output ran out of audio for 0.25 s in total");
	}
	// Who hears of each as it happens has no summary at the end.
	Rig rig;
	rig.out->starved = 0.25;
	rig.run(q);
	EXPECT_TRUE(rig.notices.empty());
	ASSERT_EQ(rig.interruptions.size(), 1u);
	EXPECT_DOUBLE_EQ(rig.interruptions[0].seconds, 0.25);
}

// What interrupted the sound is said as it happens, for a count of it: how long the output had
// nothing to play, the device's own recoveries, an output carried on after a failure, and one that
// could not be. Each lack of audio once, though the output's sum stays what it was.
TEST(Player, InterruptionsAreSaidAsTheyHappen) {
	const std::vector<Track> q = {wav_track("in0.wav", 2, 45)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 1; }));
	ASSERT_TRUE(rig.written(kSecond / 10));
	{
		std::lock_guard lock(rig.out->mutex);
		rig.out->starved = 0.125;
		rig.out->recovered = 2;
	}
	rig.out->play(kSecond / 4);
	ASSERT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return rig.interruptions.size() == 2;
	}));
	{
		std::lock_guard lock(rig.out->mutex);
		rig.out->starved = 0.375;
	}
	rig.out->play(kSecond / 4);
	ASSERT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return rig.interruptions.size() == 3;
	}));
	{
		std::lock_guard lock(rig.out->mutex);       // a stream opened anew counts from nothing
		rig.out->starved = 0;
		rig.out->recovered = 0;
	}
	rig.out->fail_for_now();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	ASSERT_TRUE(rig.written(kSecond / 10));
	rig.out->fail_for_good();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	std::lock_guard lock(rig.mutex);
	ASSERT_EQ(rig.interruptions.size(), 5u);
	EXPECT_EQ(rig.interruptions[0].kind, Interruption::RanDry);
	EXPECT_DOUBLE_EQ(rig.interruptions[0].seconds, 0.125);
	EXPECT_EQ(rig.interruptions[1].kind, Interruption::Underruns);
	EXPECT_EQ(rig.interruptions[1].count, 2u);
	EXPECT_EQ(rig.interruptions[2].kind, Interruption::RanDry);
	EXPECT_DOUBLE_EQ(rig.interruptions[2].seconds, 0.25);
	EXPECT_EQ(rig.interruptions[3].kind, Interruption::CarriedOn);
	EXPECT_EQ(rig.interruptions[4].kind, Interruption::Failed);
	EXPECT_FALSE(rig.interruptions[4].why.empty());
}

// An output that fails again and again right after being reopened is given up after three tries.
TEST(Player, GivesUpOnAnOutputThatKeepsFailing) {
	const std::vector<Track> q = {wav_track("gu0.wav", 2, 43)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	for (size_t streams = 1; streams <= 4; ++streams) {
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == streams; }));
		ASSERT_TRUE(rig.written(kSecond / 10));
		rig.out->fail_for_now();
	}
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	EXPECT_EQ(rig.out->snapshot().size(), 4u);                    // the first stream and three more
	EXPECT_EQ(rig.notices.size(), 3u);
	ASSERT_EQ(rig.errors.size(), 1u);
	EXPECT_NE(rig.errors[0].find("output failed"), std::string::npos);
}

// An output opened as the system's default whose default became another one (headphones plugged
// in): the player opens it again at the place heard, as often as that happens, and says where
// the music went with the output's words, not as a failure.
TEST(Player, FollowsTheDefaultOutputAsOftenAsItMoves) {
	const std::vector<Track> q = {wav_track("mv0.wav", 2, 45)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	for (size_t streams = 1; streams <= 5; ++streams) {
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == streams; }));
		ASSERT_TRUE(rig.written(kSecond / 10));
		ASSERT_EQ(rig.out->play(kSecond / 20), kSecond / 20);
		if (streams < 5) rig.out->move_to("Headphones " + std::to_string(streams));
	}
	EXPECT_TRUE(rig.errors.empty());
	ASSERT_EQ(rig.notices.size(), 4u);                            // four moves, none of them a failure
	EXPECT_EQ(rig.notices[0], "the default output is now Headphones 1");
	EXPECT_EQ(rig.notices[3], "the default output is now Headphones 4");
	// Each stream began where the one before was heard to: a twentieth of a second further each time.
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 5u);
	for (size_t i = 0; i < 4; ++i) EXPECT_EQ(streams[i].heard, part(q[0].audio, i * kSecond / 20, (i + 1) * kSecond / 20)) << "stream " << i;
	rig.player.stop();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
}

// DSD that was going out as DSD and cannot any more: the rest is converted to PCM.
TEST(Player, DsdCarriesOnAsPcmWhenTheDsdStreamIsLost) {
	const std::vector<Track> q = {dsd_track("lost.dff", 75, 42)};   // one second
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	const size_t second = 352800 * 2;
	ASSERT_TRUE(rig.written(second));
	ASSERT_EQ(rig.out->play(second / 4), second / 4);
	{
		std::lock_guard lock(rig.out->mutex);
		rig.out->refuse_dsd = true;                               // from now on the output takes no DSD
	}
	rig.out->fail_for_now();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	rig.play_to_the_end();
	const auto streams = rig.out->snapshot();
	EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
	EXPECT_EQ(streams[0].heard, part(q[0].audio, 0, second / 4));
	EXPECT_EQ(streams[1].format.kind, SampleKind::PCM);
	// the remaining three quarters of a second, to within a DSD frame
	EXPECT_NEAR((double)streams[1].heard.size() / (176400 * 2 * 4), 0.75, 1.0 / 75 + 0.001);
	EXPECT_EQ(rig.notices.size(), 2u);                            // the failure, and the switch to PCM
}

TEST(Player, NativeDsdWhenTheOutputTakesIt) {
	const std::vector<Track> q = {dsd_track("d0.dff", 6, 30), dsd_track("d1.dff", 4, 31)};
	Rig rig;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
	EXPECT_EQ(streams[0].heard, q[0].audio + q[1].audio);      // the DSD bits, untouched
	EXPECT_FALSE(rig.now_playing[0].converted_from_dsd);
	EXPECT_TRUE(rig.notices.empty());
}

// Whether the device gets what is in the file is the engine's to say, not for a window to
// read out of the words of the path line: DSD that goes out as DSD is the file's bits as
// much as PCM that nothing is done to (the app once lit its mark only for the latter).
TEST(Player, SaysWhenTheDeviceGetsWhatIsInTheFile) {
	const std::vector<Track> dsd = {dsd_track("x0.dff", 6, 60)};
	const std::vector<Track> pcm = {wav_track("x1.wav", 0.2, 61)};
	{
		// The output says nothing reaches the device changed, and Arietta does nothing: exact.
		Rig rig;
		rig.out->exact = true;
		rig.run(dsd);
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		EXPECT_TRUE(rig.now_playing[0].exact);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
	}
	{
		Rig rig;
		rig.out->exact = true;
		rig.run(pcm);
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_TRUE(rig.now_playing[0].exact);
	}
	{
		// The same output, but Arietta converts the DSD on the way: not what is in the file.
		Rig rig;
		rig.out->exact = true;
		rig.out->refuse_dsd = true;
		rig.run(dsd);
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_FALSE(rig.now_playing[0].stages.empty());
		EXPECT_FALSE(rig.now_playing[0].exact);
	}
	{
		// Arietta does nothing, but the way from there is not known to be clean: not said.
		Rig rig;
		rig.run(dsd);
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_FALSE(rig.now_playing[0].exact);
	}
}

// An output without DSD: the tracks are converted to PCM, the listener is told, and two tracks in a
// row come out exactly as if they had been converted as one piece (so gapless albums stay gapless).
TEST(Player, DsdIsConvertedWhenTheOutputTakesNoDsd) {
	const std::vector<Track> q = {dsd_track("e0.dff", 6, 32), dsd_track("e1.dff", 5, 33)};
	Rig rig;
	rig.out->refuse_dsd = true;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
	EXPECT_EQ(streams[0].format.rate, 176400u);
	EXPECT_EQ(rig.out->dsd_open_attempts, 1);                  // native was tried once, for the stream
	ASSERT_EQ(rig.notices.size(), 1u);
	EXPECT_NE(rig.notices[0].find("converting DSD to PCM"), std::string::npos);
	EXPECT_TRUE(rig.now_playing[0].converted_from_dsd);
	EXPECT_NE(rig.now_playing[0].output_path.find("converted to 176.4 kHz PCM by Arietta"), std::string::npos) << rig.now_playing[0].output_path;
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));

	const Bytes dsd = q[0].audio + q[1].audio;
	DsdToPcm reference(2, 2822400, {});
	std::vector<float> pcm;
	reference.process(dsd.data(), dsd.size(), pcm);
	reference.finish(pcm);
	const Bytes expected((const uint8_t*)pcm.data(), (const uint8_t*)pcm.data() + pcm.size() * sizeof(float));
	// same length in time: one PCM frame (two floats) for every two DSD bytes per channel
	EXPECT_EQ(streams[0].heard.size(), dsd.size() / 2 / 2 * 2 * sizeof(float));
	EXPECT_EQ(streams[0].heard, expected);
}

// The output would have no DSD when a track began, and its stream leads to another device by the
// next one (the system's default output went elsewhere for a moment and is back at the DAC): it is
// asked again, and the next track does not join the converted stream. Nobody is asked where the
// output never refused.
TEST(Player, DsdGoesOutAsDsdAgainOnceTheOutputWouldHaveIt) {
	const std::vector<Track> q = {dsd_track("again0.dff", 6, 36), dsd_track("again1.dff", 5, 37)};
	{
		Rig rig;
		rig.out->refuse_dsd_first = 1;
		rig.out->dsd_again = true;
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(streams[1].format.kind, SampleKind::DSD);
		EXPECT_EQ(streams[1].heard, q[1].audio);
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
		EXPECT_EQ(rig.notices.size(), 1u);
	}
	{
		// The same device as before: one stream, without a seam.
		Rig rig;
		rig.out->refuse_dsd_first = 1;
		rig.run(q);
		EXPECT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->dsd_open_attempts, 1);
	}
	{
		// Converted for the volume and not because the output refused.
		Rig rig;
		rig.out->dsd_again = true;
		rig.player.set_volume_db(-6);
		rig.run(q);
		EXPECT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->dsd_open_attempts, 0);
	}
	{
		// Everything as DSD: the same for tracks of PCM.
		const std::vector<Track> pcm = {wav_track("again2.wav", 0.5, 38), wav_track("again3.wav", 0.5, 39)};
		Rig rig;
		rig.out->refuse_dsd_first = 1;
		rig.out->dsd_again = true;
		rig.player.set_dsd_output(2822400, 7);
		rig.run(pcm);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(streams[1].format.kind, SampleKind::DSD);
	}
}

TEST(Player, DsdModes) {
	const std::vector<Track> q = {dsd_track("m0.dff", 4, 34)};
	{
		Rig rig;   // native only, on an output without DSD: an error, nothing plays
		rig.out->refuse_dsd = true;
		rig.player.set_dsd_mode(Player::DsdMode::Native);
		rig.run(q);
		EXPECT_TRUE(rig.out->snapshot().empty());
		ASSERT_EQ(rig.errors.size(), 1u);
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		Rig rig;   // always PCM: native is not even tried
		rig.player.set_dsd_mode(Player::DsdMode::Pcm);
		rig.run(q);
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(rig.out->dsd_open_attempts, 0);
		EXPECT_TRUE(rig.notices.empty());
	}
}

TEST(Player, SeekInConvertedDsdKeepsTheTimeline) {
	const std::vector<Track> q = {dsd_track("k0.dff", 75, 35)};   // one second
	Rig rig;
	rig.out->refuse_dsd = true;
	rig.out->manual = true;
	rig.start(q);
	const size_t second = 176400 * 2 * 4;
	ASSERT_TRUE(rig.written(second));
	ASSERT_EQ(rig.out->play(second / 2), second / 2);
	rig.player.seek_by(-0.3);                                  // from 0.5 s back to 0.2 s
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	rig.play_to_the_end();
	// 0.5 s were heard, then the rest from 0.2 s on: 0.8 s more (to within a DSD frame of 1/75 s)
	const double seconds = (double)rig.heard().size() / second;
	EXPECT_NEAR(seconds, 0.5 + 0.8, 1.0 / 75 + 0.001);
}

// One channel on a device that has a left and a right loudspeaker: both get it, sample for sample.
TEST(Player, OneChannelGoesToBothLoudspeakers) {
	const std::vector<Track> q = {wav_track("mono.wav", 0.5, 70)};
	Rig rig;
	rig.out->caps.layouts = {{2, {Channel::FL, Channel::FR}}};
	rig.out->exact = true;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.channels, 2u);
	Bytes twice;
	for (size_t i = 0; i < q[0].audio.size(); i += 2)
		for (int c = 0; c < 2; ++c) twice.insert(twice.end(), q[0].audio.begin() + (long)i, q[0].audio.begin() + (long)i + 2);
	EXPECT_EQ(streams[0].heard, twice);
	ASSERT_EQ(rig.now_playing.size(), 1u);
	EXPECT_NE(rig.now_playing[0].output_path.find("sent to the left and the right loudspeaker alike"), std::string::npos) << rig.now_playing[0].output_path;
	EXPECT_EQ(rig.now_playing[0].source_format.channels, 1u);          // the source is still shown as it is
	EXPECT_TRUE(rig.now_playing[0].exact);                             // every sample as it is: the mark stays lit
	EXPECT_TRUE(rig.errors.empty());
}

// Stereo on a device of four numbered outputs (a USB interface): on the first two, the others
// silent, every sample as it is, and the mark lit where the output says the way is exact.
TEST(Player, StereoOnTheFirstTwoOfFourOutputs) {
	std::mt19937 rng(74);
	Bytes audio((size_t)(0.5 * kRate) * 4);   // 16-bit stereo
	for (auto& b : audio) b = (uint8_t)rng();
	const std::vector<Track> q = {{{test_files::write_file("four.wav", test_files::wav(2, kRate, 16, audio))}, audio}};
	Rig rig;
	rig.out->caps.layouts = {{4, {Channel::FL, Channel::FR, Channel::BL, Channel::BR}}};
	rig.out->exact = true;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.channels, 4u);
	const size_t sample = 4;   // bytes of one 16-bit stereo frame
	Bytes placed;
	for (size_t i = 0; i + sample <= q[0].audio.size(); i += sample) {
		placed.insert(placed.end(), q[0].audio.begin() + (long)i, q[0].audio.begin() + (long)(i + sample));
		placed.insert(placed.end(), sample, 0);
	}
	EXPECT_EQ(streams[0].heard, placed);
	ASSERT_EQ(rig.now_playing.size(), 1u);
	EXPECT_TRUE(rig.now_playing[0].exact) << rig.now_playing[0].output_path;
	EXPECT_TRUE(rig.errors.empty());
}

// DSD on a device that only has six channels: it stays DSD, in the first two, beside DSD silence.
TEST(Player, NativeDsdIsPlacedAmongTheDevicesChannels) {
	const std::vector<Track> q = {dsd_track("place.dff", 20, 71)};
	Rig rig;
	rig.out->caps.dsd_rates = {2822400};
	rig.out->caps.layouts = {{6, {Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR}}};
	rig.out->exact = true;
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
	EXPECT_EQ(streams[0].format.channels, 6u);
	ASSERT_EQ(streams[0].heard.size(), q[0].audio.size() * 3);
	bool exact = true;
	for (size_t f = 0; f < q[0].audio.size() / 2; ++f) {
		const uint8_t* h = streams[0].heard.data() + f * 6;
		exact = exact && h[0] == q[0].audio[2 * f] && h[1] == q[0].audio[2 * f + 1] && h[2] == 0x69 && h[3] == 0x69 && h[4] == 0x69 && h[5] == 0x69;
	}
	EXPECT_TRUE(exact);
	ASSERT_EQ(rig.now_playing.size(), 1u);
	EXPECT_FALSE(rig.now_playing[0].converted_from_dsd);               // moved, not converted
	EXPECT_NE(rig.now_playing[0].output_path.find("placed among the device's 6 channels"), std::string::npos) << rig.now_playing[0].output_path;
	EXPECT_TRUE(rig.now_playing[0].exact);                             // placed, not changed: the mark stays lit
}

// A device without loudspeakers for all the channels: Arietta mixes them down itself and says so.
// Six channels of 16-bit audio on a stereo device come out as two channels of float, each the sum
// the rules give (left: left, and centre and left surround 3 dB down; all of it lowered 7.7 dB).
TEST(Player, MixesDownWhatTheDeviceHasNoLoudspeakersFor) {
	std::mt19937 rng(73);
	Bytes pcm(6 * 2 * 2000);
	for (auto& b : pcm) b = (uint8_t)rng();
	// a WAV file that names its loudspeakers: FL FR FC LFE SL SR
	Bytes file;
	test_files::put_text(file, "RIFF");
	test_files::put_le(file, 60 + pcm.size(), 4);
	test_files::put_text(file, "WAVEfmt ");
	test_files::put_le(file, 40, 4);
	test_files::put_le(file, 0xFFFE, 2);
	test_files::put_le(file, 6, 2);
	test_files::put_le(file, 48000, 4);
	test_files::put_le(file, 48000 * 12, 4);
	test_files::put_le(file, 12, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 22, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 0x60F, 4);
	const uint8_t guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
	file.insert(file.end(), guid, guid + 16);
	test_files::put_text(file, "data");
	test_files::put_le(file, pcm.size(), 4);
	file.insert(file.end(), pcm.begin(), pcm.end());
	const std::vector<Track> q = {{{test_files::write_file("six.wav", file)}, pcm}};

	Rig rig;
	rig.out->caps.layouts = {{2, {Channel::FL, Channel::FR}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.channels, 2u);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
	ASSERT_EQ(streams[0].heard.size(), 2000u * 2 * 4);
	const double s = 1.0 / (1.0 + 2 * 0.70710678118654752), h = 0.70710678118654752 * s;
	for (size_t f = 0; f < 2000; ++f) {
		int16_t in[6];
		std::memcpy(in, pcm.data() + f * 12, 12);
		float out[2];
		std::memcpy(out, streams[0].heard.data() + f * 8, 8);
		ASSERT_NEAR(out[0], (in[0] * s + in[2] * h + in[4] * h) / 32768.0, 1e-6) << f;
		ASSERT_NEAR(out[1], (in[1] * s + in[2] * h + in[5] * h) / 32768.0, 1e-6) << f;
	}
	ASSERT_EQ(rig.notices.size(), 1u);
	EXPECT_NE(rig.notices[0].find("no loudspeakers for all the channels of this audio (5.1); Arietta mixes it down to stereo itself"), std::string::npos) << rig.notices[0];
	EXPECT_NE(rig.now_playing[0].output_path.find("5.1 mixed down to stereo by Arietta"), std::string::npos) << rig.now_playing[0].output_path;
	EXPECT_EQ(rig.now_playing[0].source_format.channels, 6u);

	// Told not to: the audio goes on as it is, for the sound system to mix or the device to refuse.
	Rig as_it_is;
	as_it_is.out->caps.layouts = {{2, {Channel::FL, Channel::FR}}};
	as_it_is.player.set_downmix_mode(Player::DownmixMode::Off);
	as_it_is.run(q);
	ASSERT_EQ(as_it_is.out->snapshot().size(), 1u);
	EXPECT_EQ(as_it_is.out->snapshot()[0].format.channels, 6u);
	EXPECT_EQ(as_it_is.out->snapshot()[0].heard, pcm);
	ASSERT_EQ(as_it_is.notices.size(), 1u);
	EXPECT_EQ(as_it_is.notices[0].find("mixes it down"), std::string::npos) << as_it_is.notices[0];
}

// The listener's levels: the centre at -6 dB, the surrounds left out, the bass channel mixed in.
// The samples are what that matrix makes of them, and the path line says so.
TEST(Player, MixesDownAtTheLevelsChosen) {
	std::mt19937 rng(74);
	Bytes pcm(6 * 2 * 2000);
	for (auto& b : pcm) b = (uint8_t)rng();
	Bytes file;
	test_files::put_text(file, "RIFF");
	test_files::put_le(file, 60 + pcm.size(), 4);
	test_files::put_text(file, "WAVEfmt ");
	test_files::put_le(file, 40, 4);
	test_files::put_le(file, 0xFFFE, 2);
	test_files::put_le(file, 6, 2);
	test_files::put_le(file, 48000, 4);
	test_files::put_le(file, 48000 * 12, 4);
	test_files::put_le(file, 12, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 22, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 0x60F, 4);                  // FL FR FC LFE SL SR
	const uint8_t guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
	file.insert(file.end(), guid, guid + 16);
	test_files::put_text(file, "data");
	test_files::put_le(file, pcm.size(), 4);
	file.insert(file.end(), pcm.begin(), pcm.end());
	const std::vector<Track> q = {{{test_files::write_file("six-levels.wav", file)}, pcm}};

	Rig rig;
	rig.out->caps.layouts = {{2, {Channel::FL, Channel::FR}}};
	MixLevels levels;
	levels.centre_db = -6;
	levels.surround_db = -100;
	levels.lfe = true;
	rig.player.set_downmix_levels(levels);
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	ASSERT_EQ(streams[0].heard.size(), 2000u * 2 * 4);
	// Left = left + centre at -6 dB + the bass channel at -3 dB, lowered by the sum of those.
	const double c = 0.5, l = 0.70710678118654752, s = 1.0 / (1.0 + c + l);
	for (size_t f = 0; f < 2000; ++f) {
		int16_t in[6];
		std::memcpy(in, pcm.data() + f * 12, 12);
		float out[2];
		std::memcpy(out, streams[0].heard.data() + f * 8, 8);
		ASSERT_NEAR(out[0], (in[0] + in[2] * c + in[3] * l) * s / 32768.0, 1e-6) << f;
		ASSERT_NEAR(out[1], (in[1] + in[2] * c + in[3] * l) * s / 32768.0, 1e-6) << f;
	}
	const std::string path = rig.now_playing[0].output_path;
	EXPECT_NE(path.find("5.1 mixed down to stereo by Arietta (with the bass effects channel, the centre at -6.0 dB, the surrounds left out"), std::string::npos) << path;
}

// A card with four line outputs, the first two a left and a right: surround is mixed to those
// two, and the other two outputs get silence.
TEST(Player, SurroundToACardWithLineOutputsIsMixedToItsFirstTwo) {
	std::mt19937 rng(74);
	Bytes pcm(6 * 2 * 1000);
	for (auto& b : pcm) b = (uint8_t)rng();
	Bytes file;
	test_files::put_text(file, "RIFF");
	test_files::put_le(file, 60 + pcm.size(), 4);
	test_files::put_text(file, "WAVEfmt ");
	test_files::put_le(file, 40, 4);
	test_files::put_le(file, 0xFFFE, 2);
	test_files::put_le(file, 6, 2);
	test_files::put_le(file, 48000, 4);
	test_files::put_le(file, 48000 * 12, 4);
	test_files::put_le(file, 12, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 22, 2);
	test_files::put_le(file, 16, 2);
	test_files::put_le(file, 0x60F, 4);
	const uint8_t guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
	file.insert(file.end(), guid, guid + 16);
	test_files::put_text(file, "data");
	test_files::put_le(file, pcm.size(), 4);
	file.insert(file.end(), pcm.begin(), pcm.end());
	const std::vector<Track> q = {{{test_files::write_file("six-to-lines.wav", file)}, pcm}};

	Rig rig;
	rig.out->caps.layouts = {{4, {Channel::FL, Channel::FR}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.channels, 4u);
	ASSERT_EQ(streams[0].heard.size(), 1000u * 4 * 4);
	const double s = 1.0 / (1.0 + 2 * 0.70710678118654752), h = 0.70710678118654752 * s;
	for (size_t f = 0; f < 1000; ++f) {
		int16_t in[6];
		std::memcpy(in, pcm.data() + f * 12, 12);
		float out[4];
		std::memcpy(out, streams[0].heard.data() + f * 16, 16);
		ASSERT_NEAR(out[0], (in[0] * s + in[2] * h + in[4] * h) / 32768.0, 1e-6) << f;
		ASSERT_NEAR(out[1], (in[1] * s + in[2] * h + in[5] * h) / 32768.0, 1e-6) << f;
		ASSERT_EQ(out[2], 0.0f) << f;
		ASSERT_EQ(out[3], 0.0f) << f;
	}
	ASSERT_EQ(rig.notices.size(), 1u);
	EXPECT_NE(rig.notices[0].find("Arietta mixes it down to stereo itself"), std::string::npos) << rig.notices[0];
}

// --- Coded audio for a receiver (bitstream.h) ---

Track dolby_track(const std::string& name, bool plus, double seconds, unsigned seed) {
	const std::vector<Bytes> frames = dolby_test::frames(plus, seconds, seed);
	return {{test_files::write_file(name, dolby_test::joined(frames))}, dolby_test::bursts(plus, frames)};
}

// An output whose receiver says it decodes the stream gets it as the file has it: the frames in
// their bursts, nothing decoded, nothing between the file and the output; two tracks of an
// album are one stream.
TEST(Player, ACodedStreamGoesToAReceiverAsTheFileHasIt) {
	DOLBY_TEST_NEEDS("eac3");
	const std::vector<Track> q = {dolby_track("plus-1.eac3", true, 1.0, 21), dolby_track("plus-2.eac3", true, 0.8, 22)};
	Rig rig;
	rig.out->caps.streams = {{Coding::Eac3, 8, {44100, 48000}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::Coded);
	EXPECT_EQ(streams[0].format.coding, Coding::Eac3);
	EXPECT_EQ(streams[0].format.rate, 192000u);
	EXPECT_EQ(streams[0].format.channels, 2u);
	EXPECT_EQ(streams[0].heard, q[0].audio + q[1].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
	EXPECT_TRUE(rig.notices.empty()) << rig.notices[0];
	EXPECT_TRUE(rig.errors.empty());
	ASSERT_EQ(rig.now_playing.size(), 2u);
	EXPECT_EQ(rig.now_playing[0].source_format.kind, SampleKind::Coded);
	EXPECT_EQ(rig.now_playing[0].source_format.coded_channels, 6u);
	EXPECT_NEAR(rig.now_playing[0].duration, 1.0, 0.1);                 // whole frames of 32 ms
	EXPECT_EQ(rig.out->gain, 1.0);
}

// DTS and Dolby TrueHD go the same way: DTS in two channels at its own rate, TrueHD in the eight
// channels at 192 kHz that HDMI has for it, as the packer makes them; tracks of one coding and
// rate are one stream, another rate is another.
TEST(Player, DtsAndTrueHdGoToAReceiverAsTheFilesHaveThem) {
	const auto packed = [](Coding coding, const Bytes& stream) {
		BurstPacker packer(coding);
		Bytes out;
		packer.put(stream.data(), stream.size(), out);
		packer.finish(out);
		return out;
	};
	const Bytes dts = dolby_test::joined(dolby_test::dts_frames(0.6, 51));
	const Bytes thd1 = dolby_test::joined(dolby_test::truehd_units(0.7, 52));
	const Bytes thd2 = dolby_test::joined(dolby_test::truehd_units(0.5, 53));
	const Bytes thd3 = dolby_test::joined(dolby_test::truehd_units(0.5, 54, 96000));
	const std::vector<Track> q = {{{test_files::write_file("one.dts", dts)}, packed(Coding::Dts, dts)},
	                              {{test_files::write_file("two.thd", thd1)}, packed(Coding::TrueHd, thd1)},
	                              {{test_files::write_file("three.thd", thd2)}, packed(Coding::TrueHd, thd2)},
	                              {{test_files::write_file("four.thd", thd3)}, packed(Coding::TrueHd, thd3)}};
	Rig rig;
	rig.out->caps.channels = 8;
	rig.out->caps.rates = {44100, 48000, 96000, 176400, 192000};
	rig.out->caps.streams = {{Coding::Dts, 6, {48000}}, {Coding::TrueHd, 8, {48000, 96000}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 3u);
	EXPECT_EQ(streams[0].format.coding, Coding::Dts);
	EXPECT_EQ(streams[0].format.rate, 48000u);
	EXPECT_EQ(streams[0].format.channels, 2u);
	EXPECT_EQ(streams[0].heard, q[0].audio);
	EXPECT_EQ(streams[1].format.coding, Coding::TrueHd);
	EXPECT_EQ(streams[1].format.rate, 192000u);
	EXPECT_EQ(streams[1].format.channels, 8u);
	EXPECT_EQ(streams[1].heard, q[1].audio + q[2].audio);
	EXPECT_EQ(streams[2].format.coding, Coding::TrueHd);
	EXPECT_EQ(streams[2].format.coded_rate, 96000u);
	EXPECT_EQ(streams[2].heard, q[3].audio);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2, 3}));
	EXPECT_TRUE(rig.errors.empty());
	EXPECT_TRUE(rig.notices.empty()) << rig.notices[0];
	// An output that takes two channels only: TrueHD cannot be carried, and is decoded here.
	Rig two;
	two.out->caps.channels = 2;
	two.out->caps.streams = {{Coding::TrueHd, 8, {48000}}};
	two.run({q[1]});
	const auto decoded = two.out->snapshot();
	ASSERT_EQ(decoded.size(), 1u);
	EXPECT_EQ(decoded[0].format.kind, SampleKind::PCM);
}

// A DTS CD ripped to FLAC: its DTS goes to a receiver that takes it, as bursts, and is decoded
// for any other output; never are its samples played as they stand.
TEST(Player, TheDtsOfADtsCdInAFlac) {
	const std::vector<Bytes> cd = dolby_test::dts_cd_frames(1.0, 55);
	const Bytes samples = dolby_test::dts_cd(cd);
	const Track track{{test_files::write_file("dts-cd-player.flac", test_files::flac_verbatim(2, 44100, samples))}, {}};
	BurstPacker packer(Coding::Dts);
	Bytes bursts;
	for (const Bytes& f : cd) packer.put(f.data(), f.size(), bursts);
	packer.finish(bursts);
	Rig rig;
	rig.out->caps.rates = {44100, 48000};
	rig.out->caps.streams = {{Coding::Dts, 6, {44100, 48000}}};
	rig.run({track});
	auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::Coded);
	EXPECT_EQ(streams[0].format.coding, Coding::Dts);
	EXPECT_EQ(streams[0].format.rate, 44100u);
	EXPECT_EQ(streams[0].heard, bursts);
	EXPECT_TRUE(rig.errors.empty());
	const std::unique_ptr<Source> reference = open_source({test_files::write_file("dts-cd-player.dts", dolby_test::joined(cd))});
	Bytes expected;
	uint8_t piece[8192];
	for (size_t n; (n = reference->read(piece, sizeof piece)) > 0;) expected.insert(expected.end(), piece, piece + n);
	Rig plain;
	plain.run({track});
	streams = plain.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
	EXPECT_EQ(streams[0].format.channels, 6u);
	EXPECT_EQ(streams[0].heard, expected);
	EXPECT_TRUE(plain.errors.empty());
}

// A DTS CD as one WAV with a cue sheet: its tracks go to the receiver one after the other in one
// stream, every frame once, as the whole image would.
TEST(Player, TheTracksOfADtsCdImageGoToAReceiverInOneStream) {
	const std::vector<Bytes> cd = dolby_test::dts_cd_frames(2.0, 56);
	const std::string path = test_files::write_file("dts-cd-image.wav", test_files::wav(2, 44100, 16, dolby_test::dts_cd(cd)));
	BurstPacker packer(Coding::Dts);
	Bytes bursts;
	for (const Bytes& f : cd) packer.put(f.data(), f.size(), bursts);
	packer.finish(bursts);
	std::vector<Track> q;
	const double cuts[] = {0, 50 * 588 / 44100.0, 100 * 588 / 44100.0, 0};
	for (int i = 0; i < 3; ++i) {
		Track t{{path, i}, {}};
		t.ref.from = cuts[i];
		t.ref.to = cuts[i + 1];
		q.push_back(t);
	}
	Rig rig;
	rig.out->caps.rates = {44100, 48000};
	rig.out->caps.streams = {{Coding::Dts, 6, {44100, 48000}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.coding, Coding::Dts);
	EXPECT_EQ(streams[0].heard, bursts);
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
	EXPECT_TRUE(rig.errors.empty());
}

// Decoded here as ever: where the receiver does not say it takes the stream, where the listener
// wants it so, and where something is to be done to the sound (the volume turned down), which is
// said once and not for every track.
TEST(Player, ACodedStreamIsDecodedWhereItCannotBeHandedOver) {
	const std::vector<Track> q = {dolby_track("dd-1.ac3", false, 0.6, 31), dolby_track("dd-2.ac3", false, 0.6, 32)};
	const auto decoded = [](Rig& rig) {
		const auto streams = rig.out->snapshot();
		return streams.size() == 1 && streams[0].format.kind == SampleKind::PCM && streams[0].format.channels == 6 && streams[0].format.rate == 48000;
	};
	{
		Rig rig;                                                   // an output that says nothing of streams
		rig.run(q);
		EXPECT_TRUE(decoded(rig));
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		Rig rig;                                                   // a receiver that takes other streams
		rig.out->caps.streams = {{Coding::Dts, 6, {48000}}, {Coding::Eac3, 8, {48000}}};
		rig.run(q);
		EXPECT_TRUE(decoded(rig));
	}
	{
		Rig rig;                                                   // the listener's word
		rig.out->caps.streams = {{Coding::Ac3, 6, {32000, 44100, 48000}}};
		rig.player.set_stream_mode(Player::StreamMode::Off);
		rig.run(q);
		EXPECT_TRUE(decoded(rig));
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		Rig rig;                                                   // the volume turned down
		rig.out->caps.streams = {{Coding::Ac3, 6, {32000, 44100, 48000}}};
		rig.player.set_volume_db(-10);
		rig.run(q);
		EXPECT_TRUE(decoded(rig));
		ASSERT_EQ(rig.notices.size(), 1u);
		EXPECT_NE(rig.notices[0].find("the volume is turned down"), std::string::npos) << rig.notices[0];
		EXPECT_NE(rig.notices[0].find("Dolby Digital stream is decoded here"), std::string::npos) << rig.notices[0];
	}
	{
		Rig rig;                                                   // an output that offers and then refuses
		rig.out->caps.streams = {{Coding::Ac3, 6, {32000, 44100, 48000}}};
		rig.out->refuse_coded = true;
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_FALSE(streams.empty());
		for (const auto& s : streams) EXPECT_EQ(s.format.kind, SampleKind::PCM);
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("decoding it here instead"), std::string::npos) << rig.notices[0];
		EXPECT_TRUE(rig.errors.empty());
	}
}

// The volume turned down while a stream is handed over: it is decoded from the place heard on,
// and handed over again when the volume is back at full.
TEST(Player, TheVolumeTakesACodedStreamBackToTheDecoder) {
	const std::vector<Track> q = {dolby_track("dd-long.ac3", false, 4.0, 41)};
	Rig rig;
	rig.out->manual = true;
	rig.out->caps.streams = {{Coding::Ac3, 6, {48000}}};
	rig.start(q);
	ASSERT_TRUE(rig.written(48000 * 4));                          // a second of the stream
	rig.out->play(48000 * 4 / 2);                                  // half a second heard
	rig.player.set_volume_db(-6);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	EXPECT_EQ(rig.out->snapshot()[1].format.kind, SampleKind::PCM);
	rig.player.set_volume_db(0);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
	EXPECT_EQ(rig.out->snapshot()[2].format.kind, SampleKind::Coded);
	rig.play_to_the_end();
	EXPECT_TRUE(rig.errors.empty());
}

// The volume changed while the track before such a stream plays out: whether it is handed over or
// decoded was settled before that wait, so a volume turned down (or muted) in the last seconds of
// a PCM track let the next one out at full level, and one put back to full left it decoded.
TEST(Player, TheVolumeChangedWhileTheTrackBeforeACodedOnePlaysOut) {
	const std::vector<Track> q = {wav_track("volume-1.wav", 0.6, 1), dolby_track("volume-2.ac3", false, 0.6, 41)};
	struct Change {
		double before, then;
		SampleKind expected;                                       // how the second track goes out
	};
	for (const Change& c : {Change{0, -100, SampleKind::PCM}, Change{-10, 0, SampleKind::Coded}, Change{-10, -12, SampleKind::PCM}, Change{0, 0, SampleKind::Coded}}) {
		SCOPED_TRACE(std::to_string(c.before) + " dB, then " + std::to_string(c.then));
		Rig rig;
		rig.out->manual = true;
		rig.out->caps.streams = {{Coding::Ac3, 6, {48000}}};
		rig.player.set_volume_db(c.before);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(q[0].audio.size()));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_finishing(); }));   // the second waits for the first to play out
		rig.out->play(kSecond / 4);
		rig.player.set_volume_db(c.then);
		const double gain = c.then <= -100 ? 0.0 : std::pow(10.0, c.then / 20);
		ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.out->gain_now() - gain) < 1e-6; }));
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].heard, q[0].audio);
		EXPECT_EQ(streams[1].format.kind, c.expected);
		if (c.expected == SampleKind::Coded) EXPECT_EQ(streams[1].heard, q[1].audio);
		EXPECT_NEAR(rig.out->gain_now(), gain, 1e-6);
		EXPECT_EQ(rig.id_order(), (std::vector<uint64_t>{10, 20}));
		EXPECT_TRUE(rig.errors.empty());
	}
}

// The same where the stream it is decoded into was opened for the track before it, which this
// receiver takes in no form but PCM.
TEST(Player, ACodedStreamDecodedForTheVolumeInTheStreamOfTheTrackBefore) {
	DOLBY_TEST_NEEDS("eac3");
	const std::vector<Track> q = {dolby_track("volume-3.eac3", true, 0.5, 42), dolby_track("volume-4.ac3", false, 2.0, 43)};
	Rig rig;
	rig.out->manual = true;
	rig.out->caps.streams = {{Coding::Ac3, 6, {48000}}};
	rig.player.set_volume_db(-10);
	rig.start(q);
	const size_t second = 48000 * 6 * 4;                           // six channels in float
	ASSERT_TRUE(rig.written(2 * second));
	rig.out->play(second);                                         // into the second track
	ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
	ASSERT_EQ(rig.out->snapshot().size(), 1u);
	rig.player.set_volume_db(0);
	EXPECT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	EXPECT_EQ(rig.out->snapshot().back().format.kind, SampleKind::Coded);
	rig.play_to_the_end();
	EXPECT_TRUE(rig.errors.empty());
}

// DSD can only be mixed as PCM: it is converted for that, and the notice says so.
TEST(Player, DsdIsConvertedToBeMixedDown) {
	const std::vector<Track> q = {dsd_track("lack.dff", 10, 72)};
	Rig rig;
	rig.out->caps.dsd_rates = {2822400};
	rig.out->caps.layouts = {{1, {Channel::Mono}}};
	rig.run(q);
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
	EXPECT_EQ(streams[0].format.channels, 1u);
	EXPECT_EQ(rig.out->dsd_open_attempts, 0);                           // DSD as DSD was not even tried
	ASSERT_FALSE(rig.notices.empty());
	EXPECT_NE(rig.notices[0].find("Arietta mixes it down to mono itself, for which the DSD is converted to PCM"), std::string::npos) << rig.notices[0];
	EXPECT_TRUE(rig.now_playing[0].converted_from_dsd);
}

// The volume is the output's to apply (so that it is heard at once); the player hands it over.
TEST(Player, VolumeGoesToTheOutput) {
	const std::vector<Track> q = {wav_track("vol.wav", 3, 80)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(3 * kSecond));
	rig.player.set_volume_db(-12);
	ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.out->gain_now() - 0.251189) < 1e-5; }));
	EXPECT_DOUBLE_EQ(rig.player.volume_db(), -12.0);
	rig.player.change_volume_db(+2);
	ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.out->gain_now() - 0.316228) < 1e-5; }));
	rig.player.set_volume_db(-75);                             // below -60 dB: silence
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->gain_now() == 0.0; }));
	rig.player.change_volume_db(+1);                           // one step up from silence is -60
	ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.out->gain_now() - 0.001) < 1e-9; }));
	rig.player.set_volume_db(+6);                              // there is nothing above full volume
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->gain_now() == 1.0; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), q[0].audio);                        // the queue was never touched for it
	EXPECT_EQ(rig.out->discard_count(), 0);
	std::lock_guard lock(rig.mutex);
	EXPECT_EQ(rig.volumes, (std::vector<double>{-12, -10, -100, -60, 0}));
}

// DSD that goes out as DSD has no volume. Turn the volume down and the DSD is converted to PCM, at
// the place the listener is; back at full volume it is DSD again.
TEST(Player, DsdIsConvertedWhileTheVolumeIsDown) {
	const std::vector<Track> q = {dsd_track("voldsd.dff", 300, 81)};     // four seconds
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.queued(4704 * 2 * 75));                    // a second is queued
	rig.out->play(4704 * 2 * 30);
	rig.player.set_volume_db(-6);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	EXPECT_EQ(rig.out->snapshot()[1].format.kind, SampleKind::PCM);
	EXPECT_NEAR(rig.out->gain_now(), 0.501187, 1e-5);
	ASSERT_TRUE(Rig::wait_for([&] {
		rig.out->play(20000);
		return rig.out->snapshot()[1].heard.size() > 100000;
	}));
	rig.player.set_volume_db(0);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
	EXPECT_EQ(rig.out->snapshot()[2].format.kind, SampleKind::DSD);
	EXPECT_EQ(rig.out->gain_now(), 1.0);
	rig.play_to_the_end();
	const auto streams = rig.out->snapshot();
	EXPECT_EQ(streams[0].heard, part(q[0].audio, 0, 4704 * 2 * 30));
	// The last stream ends with the end of the file, and starts where the PCM stream had got to.
	ASSERT_LT(streams[2].heard.size(), q[0].audio.size());
	EXPECT_EQ(streams[2].heard, part(q[0].audio, q[0].audio.size() - streams[2].heard.size()));
	bool said = false;
	for (const auto& n : rig.notices) said = said || n.find("converting DSD to PCM meanwhile") != std::string::npos;
	EXPECT_TRUE(said);
}

// Where native DSD was demanded, it stays: the volume goes back to full and a notice says why.
TEST(Player, NativeDsdOnDemandKeepsFullVolume) {
	const std::vector<Track> q = {dsd_track("volnat.dff", 150, 82)};
	Rig rig;
	rig.out->manual = true;
	rig.player.set_dsd_mode(Player::DsdMode::Native);
	rig.start(q);
	ASSERT_TRUE(rig.queued(4704 * 2 * 20));
	rig.player.set_volume_db(-6);
	ASSERT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return !rig.notices.empty();
	}));
	EXPECT_NE(rig.notices[0].find("native DSD has no volume in the player"), std::string::npos) << rig.notices[0];
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->gain_now() == 1.0; }));
	EXPECT_DOUBLE_EQ(rig.player.volume_db(), 0.0);
	rig.play_to_the_end();
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].heard, q[0].audio);
}

// After a seek the audio starts in mid-music: the output is asked to let it come up softly. A track
// that starts at its first sample (the first one, the next one, a skip) is left as it is.
TEST(Player, OnlyAudioEnteredInTheMiddleStartsSoftly) {
	const std::vector<Track> q = {wav_track("soft0.wav", 4, 90), wav_track("soft1.wav", 2, 91)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(6 * kSecond));
	rig.out->play(kSecond);
	rig.player.next();                                         // to the start of the second track
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(rig.queued(kSecond));
	{
		std::lock_guard lock(rig.out->mutex);
		EXPECT_EQ(rig.out->soft_starts, 0);
	}
	rig.out->play(kSecond);
	rig.player.seek_by(-0.5);                                  // into the middle of it
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 2; }));
	ASSERT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.out->mutex);
		return rig.out->soft_starts == 1;
	}));
	rig.player.seek_by(-60);                                   // back to its very start: a beginning again
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 3; }));
	rig.play_to_the_end();
	std::lock_guard lock(rig.out->mutex);
	EXPECT_EQ(rig.out->soft_starts, 1);
}

TEST(Player, DamagedAudioIsReported) {
	dst_test::FrameParams fp;
	fp.channels = 2;
	fp.bytes_per_channel = 4704;
	fp.filters = {{0, 0, 0, 0, 0, 0, 0, 80}};
	fp.probabilities = {{100, 50, 20, 8, 3, 1}};
	std::vector<Bytes> frames;
	const Bytes dsd(4704 * 2, 0x69);
	for (int i = 0; i < 6; ++i) frames.push_back(dst_test::encode_frame(fp, dsd.data()));
	frames[3].assign(100, 0x80);
	const Track t{{test_files::write_file("dmg.dff", test_files::dsdiff_dst(2, frames, true))}, {}};
	Rig rig;
	rig.run({t});
	ASSERT_EQ(rig.errors.size(), 1u);
	EXPECT_NE(rig.errors[0].find("damaged or missing"), std::string::npos);
	EXPECT_EQ(rig.heard().size(), 6u * 4704 * 2);              // the damaged frame still takes its time, as silence
}

// ---------------------------------------------------------------------------------------------
// What a program with a window needs: going to a place, an editable queue, repeating, staying

TEST(Player, PlayAtAndSeekToGoToAPlace) {
	const std::vector<Track> q = {wav_track("pa0.wav", 2, 200), wav_track("pa1.wav", 2, 201), wav_track("pa2.wav", 2, 202)};
	Rig rig;
	rig.out->manual = true;
	rig.start(q);
	ASSERT_TRUE(rig.written(6 * kSecond));
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
	rig.player.play_at(2, 0.5);                                   // the third track, from half a second in
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(rig.queued(kSecond));
	ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);           // 0.5 s .. 1.0 s of it
	rig.player.seek_to(0.25);                                     // a place, not a distance
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 2; }));
	rig.play_to_the_end();
	EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond / 2) + part(q[2].audio, kSecond / 2, kSecond) + part(q[2].audio, kSecond / 4));
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 2, 2}));

	// Starting somewhere in the queue, and pausing by saying so.
	Rig other;
	other.out->manual = true;
	other.start(Rig::entries(q), 1, 1.5);
	ASSERT_TRUE(other.written(kSecond / 2 + 2 * kSecond));
	other.player.set_paused(true);
	other.player.set_paused(true);                                // twice is still paused
	ASSERT_TRUE(Rig::wait_for([&] { return other.out->is_paused(); }));
	EXPECT_EQ(other.out->play(1000), 0u);
	other.player.set_paused(false);
	ASSERT_TRUE(Rig::wait_for([&] { return !other.out->is_paused(); }));
	other.play_to_the_end();
	EXPECT_EQ(other.heard(), part(q[1].audio, 3 * kSecond / 2) + q[2].audio);
	EXPECT_EQ(other.id_order(), (std::vector<uint64_t>{20, 30}));
}

// The queue is edited while it plays. Where what is being heard and what is already decoded behind
// it stay as they are, the music is not touched at all.
TEST(Player, TheQueueCanBeEditedWithoutTouchingTheMusic) {
	const std::vector<Track> q = {wav_track("qe0.wav", 2, 210), wav_track("qe1.wav", 1, 211), wav_track("qe2.wav", 1, 212), wav_track("qe3.wav", 1, 213)};
	const QueueEntry a{q[0].ref, 1}, b{q[1].ref, 2}, c{q[2].ref, 3}, d{q[3].ref, 4};
	{
		// More behind what is decoded: nothing is cut, nothing dropped.
		Rig rig;
		rig.out->manual = true;
		rig.start({a, b});
		ASSERT_TRUE(rig.written(3 * kSecond));                    // both are decoded and queued
		ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
		rig.player.set_queue({a, b, c, d});
		ASSERT_TRUE(rig.written(5 * kSecond));
		rig.play_to_the_end();
		EXPECT_EQ(rig.out->discard_count(), 0);
		EXPECT_EQ(rig.heard(), q[0].audio + q[1].audio + q[2].audio + q[3].audio);
		EXPECT_EQ(rig.id_order(), (std::vector<uint64_t>{1, 2, 3, 4}));
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2, 3}));
	}
	{
		// The decoder is still in the track being heard (the buffer is short): what follows can be
		// anything, and entries may be put in front. The places are counted anew.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = kSecond / 2;
		rig.start({a, b, c});
		ASSERT_TRUE(rig.written(kSecond / 2));
		ASSERT_EQ(rig.out->play(4000), 4000u);
		rig.player.set_queue({d, c, a, d, b});                    // the same file twice is two entries
		rig.player.set_queue({QueueEntry{q[3].ref, 9}, c, a, QueueEntry{q[3].ref, 8}});
		rig.play_to_the_end();
		EXPECT_EQ(rig.out->discard_count(), 0);
		EXPECT_EQ(rig.heard(), q[0].audio + q[3].audio);
		EXPECT_EQ(rig.id_order(), (std::vector<uint64_t>{1, 8}));
		EXPECT_EQ(rig.track_order().back(), 3u);
	}
}

// Requests that reach the loop in one look are carried out in the order they came: "play this",
// "stop", "play that" plays that. The queue changes used to share one slot ("the last change is
// the queue"), so the last queue was carried out before the stop, which then stopped it: found in
// the app, where a play right after a stop now and then did nothing.
TEST(Player, AQueueChangeKeepsItsPlaceAmongTheRequests) {
	const std::vector<Track> q = {wav_track("qo0.wav", 2, 230), wav_track("qo1.wav", 1, 231), wav_track("qo2.wav", 1, 232)};
	const QueueEntry a{q[0].ref, 1}, b{q[1].ref, 2}, c{q[2].ref, 3};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = kSecond / 2;
	rig.start({a});
	// The output is full and nothing plays: the loop waits to write, and looks at none of this yet.
	ASSERT_TRUE(rig.queued(kSecond / 2));
	rig.player.play_queue({b, c}, 0);
	rig.player.halt();
	rig.player.play_queue({QueueEntry{q[1].ref, 4}, QueueEntry{q[2].ref, 5}}, 1);
	// And a change of the queue behind a jump that has not been carried out yet keeps the jump.
	rig.player.set_queue({QueueEntry{q[0].ref, 6}, QueueEntry{q[1].ref, 4}, QueueEntry{q[2].ref, 5}});
	rig.play_to_the_end();
	ASSERT_FALSE(rig.id_order().empty());
	EXPECT_EQ(rig.id_order().back(), 5u);
	const Bytes heard = rig.out->snapshot().back().heard;
	ASSERT_GE(heard.size(), q[2].audio.size());
	EXPECT_TRUE(std::equal(q[2].audio.begin(), q[2].audio.end(), heard.end() - (long)q[2].audio.size()));
}

// Where what was already decoded no longer follows, the track being heard goes on from where it
// is (queued audio is dropped and made anew), and what is gone from the queue is not played.
TEST(Player, EditingTheQueueBehindOrUnderTheMusic) {
	const std::vector<Track> q = {wav_track("qf0.wav", 2, 220), wav_track("qf1.wav", 1, 221), wav_track("qf2.wav", 1, 222)};
	const QueueEntry a{q[0].ref, 1}, b{q[1].ref, 2}, c{q[2].ref, 3};
	{
		// The next track was decoded already and is taken out.
		Rig rig;
		rig.out->manual = true;
		rig.start({a, b, c});
		ASSERT_TRUE(rig.written(4 * kSecond));
		ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
		rig.player.set_queue({a, c});
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard(), q[0].audio + q[2].audio);          // the first track whole, to the sample
		EXPECT_EQ(rig.id_order(), (std::vector<uint64_t>{1, 1, 3}));
	}
	{
		// The track being heard is taken out: on with the one named for that case.
		Rig rig;
		rig.out->manual = true;
		rig.start({a, b, c});
		ASSERT_TRUE(rig.written(4 * kSecond));
		ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
		rig.player.set_queue({b, c}, 1);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond / 2) + q[2].audio);
	}
	{
		// ... or, with no such track named, the end. An empty queue is a queue.
		Rig rig;
		rig.out->manual = true;
		rig.start({a, b, c});
		ASSERT_TRUE(rig.written(4 * kSecond));
		ASSERT_EQ(rig.out->play(kSecond / 2), kSecond / 2);
		rig.player.set_queue({});
		ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
		EXPECT_EQ(rig.heard(), part(q[0].audio, 0, kSecond / 2));
	}
}

// An output that says no (a device busy or gone, a receiver that refuses): one word of it, and
// playing stops at that entry, which is where "play" goes on. Running on through the queue said
// so once a track, in a moment (an AirPlay receiver, 2026-12-10).
// While an output is being opened that does not answer (an endpoint whose computer is off; each
// wait is five seconds there, and there are several), the player can be ended, told to stop, or
// sent to another entry at once. That is no refusal: nothing is said, and the entry asked for is
// what plays once it answers. What only adds to the queue does not begin the opening anew.
TEST(Player, AnOutputThatDoesNotAnswerIsGivenUpWhenTheListenerGoesElsewhere) {
	const std::vector<Track> q = {wav_track("ua0.wav", 0.2, 350), wav_track("ua1.wav", 0.2, 351), dsd_track("ua2.dff", 15, 352)};
	using Clock = std::chrono::steady_clock;
	const auto seconds_since = [](Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); };
	for (const size_t first : {0u, 2u}) {        // (DSD is tried as DSD first, then as PCM)
		SCOPED_TRACE(first);
		{
			Rig rig;                                  // ended
			rig.out->unanswered = 3000;
			rig.start(Rig::entries(q), first);
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			const auto from = Clock::now();
			rig.player.stop();
			rig.thread.join();
			EXPECT_LT(seconds_since(from), 0.5);
			EXPECT_TRUE(rig.errors.empty() && rig.notices.empty());
		}
		{
			Rig rig;                                  // told to stop
			rig.out->unanswered = 3000;
			rig.player.set_stay(true);
			rig.start(Rig::entries(q), first);
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			const auto from = Clock::now();
			rig.player.halt();
			ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }, 12000));
			EXPECT_LT(seconds_since(from), 0.5);
			EXPECT_TRUE(rig.errors.empty() && rig.notices.empty());
			EXPECT_EQ(rig.stops_after.load(), 0);
		}
		{
			Rig rig;                                  // another entry
			rig.out->unanswered = 3000;
			rig.start(Rig::entries(q), first);
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			const auto from = Clock::now();
			rig.out->unanswered = 0;
			rig.player.play_at(1);
			ASSERT_TRUE(Rig::wait_for([&] { return !rig.id_order().empty(); }, 12000));
			EXPECT_LT(seconds_since(from), 0.5);
			EXPECT_EQ(rig.id_order()[0], 20u);
			EXPECT_TRUE(rig.errors.empty() && rig.notices.empty());
		}
	}
	{
		Rig rig;                                     // something put behind it
		rig.out->unanswered = 700;
		rig.start(Rig::entries({q[0]}));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		rig.player.set_queue(Rig::entries({q[0], q[1]}));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
		EXPECT_EQ(rig.out->opens, 1);
		EXPECT_EQ(rig.errors.size(), 1u);           // it was waited for, and did not answer
	}
}

TEST(Player, AnOutputThatSaysNoStopsThere) {
	const std::vector<Track> q = {wav_track("no0.wav", 0.2, 340), wav_track("no1.wav", 0.2, 341, 48000), wav_track("no2.wav", 0.2, 342)};
	{
		Rig rig;
		rig.out->refuse_all = true;
		rig.start(Rig::entries(q));
		rig.thread.join();
		EXPECT_EQ(rig.errors.size(), 1u);
		ASSERT_FALSE(rig.errors.empty());
		EXPECT_NE(rig.errors[0].find("the test output says no"), std::string::npos) << rig.errors[0];
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 10u);
		EXPECT_TRUE(rig.tracks.empty());
		EXPECT_EQ(rig.out->opens, 1);
	}
	{
		// In mid-queue: the first track is heard to its end, the second (of another rate, so a
		// stream of its own) is refused, and the third is never opened.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.queued(q[0].audio.size()));
		rig.out->refuse_all = true;
		rig.out->play(q[0].audio.size());
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		EXPECT_EQ(rig.out->snapshot()[0].heard, q[0].audio);
		EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({10}));
		EXPECT_EQ(rig.errors.size(), 1u);
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 20u);
		EXPECT_EQ(rig.seconds_after_stop.load(), 0.0);              // from its beginning
	}
	{
		// Asked to begin at a place (going on where a long track was left): "play" goes on there.
		Rig rig;
		rig.out->refuse_all = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q), 0, 0.12);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 10u);
		EXPECT_NEAR(rig.seconds_after_stop.load(), 0.12, 0.001);
	}
}

// An output that fails and cannot be carried on another way (a USB DAC unplugged on the direct
// output, "the output stopped taking audio") stops a player that stays at what was being heard,
// as an output that says no at open does; "play" tries it again. Until 2026-12-11 the player's
// thread ended there, and play, pause and every change of the queue went nowhere until the
// output was chosen anew or Arietta was started again.
TEST(Player, AStayingPlayerLivesThroughAnOutputThatFails) {
	const std::vector<Track> q = {wav_track("of0.wav", 1.0, 350), wav_track("of1.wav", 1.0, 351)};
	// Waiting for the stream to play out (both tracks handed over), or in the middle of a write.
	for (const bool in_a_write : {false, true}) {
		SCOPED_TRACE(in_a_write ? "in a write" : "playing out");
		Rig rig;
		rig.out->manual = true;
		if (in_a_write) rig.out->capacity = q[0].audio.size() / 2;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.queued(in_a_write ? q[0].audio.size() / 2 : q[0].audio.size() + q[1].audio.size()));
		ASSERT_EQ(rig.out->play(4000), 4000u);
		ASSERT_TRUE(Rig::wait_for([&] { return !rig.track_order().empty(); }));
		rig.out->fail();
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		EXPECT_FALSE(rig.out->snapshot_open());
		{
			std::lock_guard lock(rig.mutex);
			ASSERT_EQ(rig.errors.size(), 1u);
			EXPECT_NE(rig.errors[0].find("the test output was told to fail"), std::string::npos) << rig.errors[0];
			ASSERT_EQ(rig.lefts.size(), 1u);                        // the entry heard was left, not ended
			EXPECT_EQ(rig.lefts[0].id, 10u);
			EXPECT_FALSE(rig.lefts[0].ended);
		}
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 10u);                 // "play" goes on there,
		EXPECT_NEAR(rig.seconds_after_stop.load(), 4000.0 / (2.0 * kRate), 0.001);   // where it was heard
		// The output works again (opened anew), and the player is still there to play to it.
		rig.player.play_at(0, 0);
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(4000);
			return rig.out->snapshot().size() == 2 && rig.heard(1).size() >= q[0].audio.size();
		}));
		EXPECT_EQ(part(rig.heard(1), 0, q[0].audio.size()), q[0].audio);
	}
	// A player that does not stay (the command line) ends there, as before.
	Rig rig;
	rig.out->manual = true;
	rig.start(Rig::entries(q));
	ASSERT_TRUE(rig.queued(q[0].audio.size()));
	rig.out->fail();
	rig.thread.join();
	EXPECT_EQ(rig.errors.size(), 1u);
	EXPECT_EQ(rig.idles.load(), 0);
}

// Whatever the player is waiting for (the device to take more, the last of the queue to play
// out, a pause, the old stream to play out before a stream of another format, the end of a track
// to be stopped after), a request is carried out within a tenth of a second of the device's going
// on (what it had and what the player waits on is heard that long at most, as a device's period
// and the player's rounds go), and then what is heard is what was asked for, and nothing of what
// was waited for. Each wait with each request: a place in the track, another entry at a place,
// a new queue, stop.
TEST(Player, ARequestDuringEachOfThePlayersWaits) {
	const Track a = wav_track("waits-a.wav", 0.6, 41), b = wav_track("waits-b.wav", 0.4, 42);
	const Track c = wav_track("waits-c.wav", 0.4, 43, 2 * kRate);         // another rate: a stream of its own
	const Track d = wav_track("waits-d.wav", 0.3, 44);
	const auto from = [](const Track& t, double seconds, unsigned rate = kRate) { return Bytes(t.audio.begin() + (long)(seconds * rate) * 2, t.audio.end()); };
	struct Wait {
		const char* name;
		std::vector<Track> queue;
		Bytes after_a;                         // what follows the first track by itself
	};
	const std::vector<Wait> waits = {
	    {"the device to take more", {a, b}, b.audio},
	    {"the last of the queue to play out", {a}, {}},
	    {"a pause", {a, b}, b.audio},
	    {"the old stream to play out before another format", {a, c}, c.audio},
	    {"the end of a track to stop after", {a, b}, {}},
	};
	enum class Ask { Place, Entry, Queue, Stop };
	for (size_t w = 0; w < waits.size(); ++w)
		for (const Ask ask : {Ask::Place, Ask::Entry, Ask::Queue, Ask::Stop}) {
			const Wait& wait = waits[w];
			SCOPED_TRACE(std::string("waiting for ") + wait.name + ", asked for " +
			             (ask == Ask::Place ? "a place" : ask == Ask::Entry ? "another entry" : ask == Ask::Queue ? "a new queue" : "stop"));
			Rig rig;
			rig.out->manual = true;
			if (w == 0) rig.out->capacity = kSecond / 4;
			if (w == 4) rig.player.set_stop_after(true);
			rig.start(Rig::entries(wait.queue));
			if (w == 0) {
				ASSERT_TRUE(rig.queued(kSecond / 4));
			} else if (w == 2) {
				ASSERT_TRUE(rig.queued(kSecond / 5));
				ASSERT_EQ(rig.out->play(kSecond / 5), kSecond / 5);
				rig.player.set_paused(true);
				ASSERT_TRUE(Rig::wait_for([&] { return rig.last_progress().paused; }));
			} else {
				ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_finishing(); })) << "the player did not come to the wait";
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));    // into the wait
			size_t heard_before = 0;
			for (const auto& stream : rig.out->snapshot()) heard_before += stream.heard.size();
			const Track& last = wait.queue.back();
			Bytes expected;
			switch (ask) {
			case Ask::Place:
				rig.player.seek_to(0.3);
				expected = from(a, 0.3) + wait.after_a;
				break;
			case Ask::Entry:
				rig.player.play_at(wait.queue.size() - 1, 0.2);
				expected = from(last, 0.2, &last == &wait.queue[0] || w != 3 ? kRate : 2 * kRate);
				break;
			case Ask::Queue:
				rig.player.play_queue(Rig::entries({d}, {70}), 0);
				expected = d.audio;
				break;
			case Ask::Stop:
				rig.player.halt();
				break;
			}
			if (w == 2 && ask != Ask::Stop) rig.player.set_paused(false);
			// The device goes on, at the pace of the music.
			const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(std::getenv("ARIETTA_TEST_EMULATED") ? 100 : 10);
			while (!rig.done.load() && std::chrono::steady_clock::now() < until) {
				rig.out->play(kSecond / 50);
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			ASSERT_TRUE(rig.done.load()) << "the player did not end";
			Bytes heard;
			for (const auto& stream : rig.out->snapshot()) heard = heard + stream.heard;
			ASSERT_GE(heard.size(), heard_before);
			const Bytes after(heard.begin() + (long)heard_before, heard.end());
			if (after.size() < expected.size()) {
				ADD_FAILURE() << "less was heard than was asked for";
				continue;
			}
			EXPECT_LE(after.size() - expected.size(), kSecond / 10) << "the request was carried out late";
			EXPECT_TRUE(std::equal(expected.begin(), expected.end(), after.end() - (long)expected.size()))
			    << "what was heard after the request is not what was asked for";
			EXPECT_TRUE(rig.errors.empty()) << rig.errors.front();
		}
}

// The next track needs a stream of its own (another rate), so the player waits for the old stream
// to play out, still doing what is asked. A change of the queue in that wait that puts another
// entry where the next one stood (play next, a move, a removal) must be what opens: until
// 2026-12-11 the track opened before the wait went into the stream under the new entry's id, and
// with the last entry taken out the player read past the queue's end.
TEST(Player, AQueueChangedWhileTheOldStreamPlaysOut) {
	const std::vector<Track> q = {wav_track("qp0.wav", 0.3, 360), wav_track("qp1.wav", 0.3, 361, 48000), wav_track("qp2.wav", 0.3, 362, 32000)};
	const auto playing_out = [](Rig& rig) {
		return Rig::wait_for([&] {
			std::lock_guard lock(rig.out->mutex);
			return rig.out->finishing;
		});
	};
	{
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		const std::vector<QueueEntry> e = Rig::entries(q);
		rig.start({e[0], e[1]});
		ASSERT_TRUE(rig.queued(q[0].audio.size()));
		ASSERT_TRUE(playing_out(rig));
		std::this_thread::sleep_for(std::chrono::milliseconds(50));     // the next track opened meanwhile
		rig.player.set_queue({e[0], e[2], e[1]});                       // another one played next
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(4000);
			return rig.idles.load() == 1;
		}));
		EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({10, 30, 20}));
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[0].heard, q[0].audio);
		EXPECT_EQ(streams[1].heard, q[2].audio);
		EXPECT_EQ(streams[2].heard, q[1].audio);
	}
	{
		// The entry that was to come taken out, and nothing behind it: the player goes idle after
		// the first.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		const std::vector<QueueEntry> e = Rig::entries(q);
		rig.start({e[0], e[1]});
		ASSERT_TRUE(rig.queued(q[0].audio.size()));
		ASSERT_TRUE(playing_out(rig));
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		rig.player.set_queue({e[0]});
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(4000);
			return rig.idles.load() == 1;
		}));
		EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({10}));
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].heard, q[0].audio);
	}
}

// A click on another entry while the output is still saying no to one: the other one plays.
TEST(Player, AClickWhileTheOutputSaysNoIsNotLost) {
	const std::vector<Track> q = {wav_track("cl0.wav", 0.3, 433, 48000), wav_track("cl1.wav", 0.3, 434)};
	Rig rig;
	rig.out->refuse_rate_slowly = 48000;
	rig.player.set_stay(true);
	rig.start(Rig::entries(q));
	ASSERT_TRUE(Rig::wait_for([&] { return rig.out->refusing.load() == 1; }));
	rig.player.play_at(1, 0);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
	EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({20}));
	EXPECT_EQ(rig.stops_after.load(), 0);
	rig.player.stop();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
}

// Repeat switched while the end of what is heard is decoded already: it counts for that end too.
TEST(Player, RepeatSwitchedInATracksLastMomentsCounts) {
	const std::vector<Track> q = {wav_track("rl0.wav", 0.5, 440), wav_track("rl1.wav", 0.5, 441)};
	const size_t both = q[0].audio.size() + q[1].audio.size();
	const auto play_until = [&](Rig& rig, size_t announced) {
		// The second track is played to its middle at most until it is announced: a player that comes to look late
		// on a busy machine finds it still playing.
		const size_t most = announced == 2 ? q[0].audio.size() + q[1].audio.size() / 2 / 4 * 4 : SIZE_MAX;
		return Rig::wait_for([&] {
			if (const uint64_t played = rig.out->played_bytes(); played < most) rig.out->play(std::min<size_t>(500, most - played));
			return rig.id_order().size() >= announced || rig.idles.load() > 0;
		});
	};
	// (Repeated, a track is announced again and again: on a busy machine once more before it is looked at here.)
	const auto first = [](Rig& rig, size_t n) {
		std::vector<uint64_t> ids = rig.id_order();
		if (ids.size() > n) ids.resize(n);
		return ids;
	};
	// The player looks fifty times a second; this output plays a track in less than that unless it waits.
	const auto look = [] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); };
	{
		// The queue, in the middle of its last track.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(both));
		ASSERT_TRUE(play_until(rig, 2));
		rig.player.set_repeat(Player::Repeat::All);
		look();
		ASSERT_TRUE(play_until(rig, 3));
		EXPECT_EQ(first(rig, 3), (std::vector<uint64_t>{10, 20, 10}));
		EXPECT_EQ(rig.idles.load(), 0);
	}
	{
		// The last track itself.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(both));
		ASSERT_TRUE(play_until(rig, 2));
		rig.player.set_repeat(Player::Repeat::One);
		look();
		ASSERT_TRUE(play_until(rig, 4));
		EXPECT_EQ(first(rig, 4), (std::vector<uint64_t>{10, 20, 20, 20}));
	}
	{
		// A track with the next one queued behind it: that one is not heard.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(both));
		ASSERT_TRUE(play_until(rig, 1));
		rig.player.set_repeat(Player::Repeat::One);
		look();
		ASSERT_TRUE(play_until(rig, 3));
		EXPECT_EQ(first(rig, 3), (std::vector<uint64_t>{10, 10, 10}));
	}
	{
		// Switched off in the last track, with the first queued again behind it: it ends there.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = both + q[0].audio.size() / 2;
		rig.player.set_stay(true);
		rig.player.set_repeat(Player::Repeat::All);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(both + 1000));
		ASSERT_TRUE(play_until(rig, 2));
		rig.player.set_repeat(Player::Repeat::Off);
		look();
		ASSERT_TRUE(play_until(rig, 9));
		EXPECT_EQ(rig.idles.load(), 1);
		// (The rest of it is decoded once more, as for "stop after this", and announced again.)
		EXPECT_EQ(rig.id_order(), (std::vector<uint64_t>{10, 20, 20}));
		const Bytes heard = rig.heard();
		ASSERT_EQ(heard.size(), both) << "each track once, to its end";
		EXPECT_EQ(part(heard, both - 1000, both), part(q[1].audio, q[1].audio.size() - 1000, q[1].audio.size()));
	}
	{
		// Switched on where it changes nothing yet: what plays goes on untouched.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(both));
		ASSERT_TRUE(play_until(rig, 1));
		rig.player.set_repeat(Player::Repeat::All);
		look();
		ASSERT_TRUE(play_until(rig, 3));
		EXPECT_EQ(first(rig, 3), (std::vector<uint64_t>{10, 20, 10}));
		EXPECT_EQ(part(rig.heard(), 0, both), q[0].audio + q[1].audio);
	}
}

TEST(Player, NextTwiceAtTheEndOfARepeatedQueueGoesRound) {
	const std::vector<Track> q = {wav_track("nt0.wav", 0.5, 430), wav_track("nt1.wav", 0.5, 431), wav_track("nt2.wav", 0.5, 432)};
	Rig rig;
	rig.out->manual = true;
	rig.player.set_stay(true);
	rig.player.set_repeat(Player::Repeat::All);
	rig.start(Rig::entries(q), 2);
	ASSERT_TRUE(rig.written(kSecond / 4));
	ASSERT_EQ(rig.out->play(3000), 3000u);
	rig.player.next();
	rig.player.next();
	EXPECT_TRUE(Rig::wait_for([&] {
		rig.out->play(2000);
		const auto ids = rig.id_order();
		return !ids.empty() && ids.back() == 20;
	})) << "from the last round to the first, and on to the second";
	EXPECT_EQ(rig.idles.load(), 0);
	rig.player.stop();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
}

TEST(Player, Repeats) {
	const std::vector<Track> q = {wav_track("rp0.wav", 0.5, 230), wav_track("rp1.wav", 0.25, 231)};
	{
		// Told to stop while the queue is repeated: it stops. (The end of a repeated queue is
		// where it begins again, and "stop" is a jump to no place in the queue: it used to
		// come out as "from the top".) Told to play again, it plays, and repeats as before.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.player.set_repeat(Player::Repeat::All);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(kSecond / 4));
		ASSERT_EQ(rig.out->play(3000), 3000u);
		rig.player.halt();
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		EXPECT_FALSE(rig.out->snapshot_open());
		EXPECT_EQ(rig.heard(), part(q[0].audio, 0, 3000));
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		EXPECT_FALSE(rig.out->snapshot_open());                    // and stays stopped
		EXPECT_EQ(rig.idles.load(), 1);
		// Told to play again, it plays, and the queue goes round as before.
		rig.player.play_at(1, 0);
		const size_t wanted = q[1].audio.size() + 4000;
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(2000);
			return rig.out->snapshot().size() == 2 && rig.heard(1).size() >= wanted;
		}));
		const Bytes after = rig.heard(1);                          // a stream of its own, after the stop
		EXPECT_EQ(part(after, 0, q[1].audio.size()), q[1].audio);
		EXPECT_EQ(part(after, q[1].audio.size(), q[1].audio.size() + 4000), part(q[0].audio, 0, 4000)) << "after the last track comes the first";
		rig.player.stop();
		ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
	}
	{
		// The whole queue, round and round, without a gap; until told otherwise.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = kSecond / 4;
		rig.player.set_repeat(Player::Repeat::All);
		rig.start(q);
		const size_t round = q[0].audio.size() + q[1].audio.size();
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(2000);
			return rig.out->written_bytes() >= 2 * round + 4000;
		}));
		rig.player.set_repeat(Player::Repeat::Off);
		rig.play_to_the_end();
		const Bytes heard = rig.heard();
		ASSERT_EQ(heard.size(), 3 * round);                        // the third round was begun, and is played to its end
		const Bytes once = q[0].audio + q[1].audio;
		EXPECT_EQ(heard, once + once + once);
		EXPECT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 0, 1, 0, 1}));
	}
	{
		// One track again and again; "next" still goes to the next.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = kSecond / 4;
		rig.player.set_repeat(Player::Repeat::One);
		rig.start(q);
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(2000);
			return rig.out->written_bytes() >= 2 * q[0].audio.size() + 4000;
		}));
		rig.player.set_repeat(Player::Repeat::Off);
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard(), q[0].audio + q[0].audio + q[0].audio + q[1].audio);
	}
	{
		// A queue of which nothing can be played does not go round for ever.
		Rig rig;
		rig.player.set_repeat(Player::Repeat::All);
		rig.run({{{(test_files::temp_dir() / "gone1.wav").generic_string()}, {}}, {{(test_files::temp_dir() / "gone2.wav").generic_string()}, {}}});
		EXPECT_GE(rig.errors.size(), 2u);
		EXPECT_LE(rig.errors.size(), 4u);
	}
}

// What the listener asks for is about the track that is heard at that moment, also in its very
// first moments, before the player has taken note that it began.
TEST(Player, ARequestRightAfterATrackBeganIsAboutThatTrack) {
	const std::vector<Track> q = {wav_track("rb0.wav", 1.0, 260), wav_track("rb1.wav", 1.0, 261)};
	for (int round = 0; round < 5; ++round) {
		Rig rig;
		rig.out->manual = true;
		rig.start(q);
		ASSERT_TRUE(rig.written(q[0].audio.size() + q[1].audio.size()));
		// The whole first track and a tenth of a second of the next are heard, and at once ...
		rig.out->play(q[0].audio.size() + kSecond / 10);
		rig.player.seek_to(0.5);                                  // ... "to half a second": of the track that plays, the second
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard(), q[0].audio + part(q[1].audio, 0, kSecond / 10) + part(q[1].audio, kSecond / 2)) << "round " << round;
	}
}

// "Stop after this track": the track being heard plays to its last sample, and not one sample of
// the next one is heard, also when the next one was decoded behind it already.
TEST(Player, StopsAfterTheTrackBeingHeard) {
	const std::vector<Track> q = {wav_track("sa0.wav", 1.0, 250), wav_track("sa1.wav", 1.0, 251), wav_track("sa2.wav", 0.5, 252)};
	const auto play_until_idle = [](Rig& rig, int idles) {
		return Rig::wait_for([&] {
			rig.out->play(SIZE_MAX);
			return rig.idles.load() == idles;
		});
	};
	{
		// Asked while the decoder is still in the track: nothing is dropped, it simply ends there.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = kSecond / 4;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.queued(kSecond / 8));
		rig.out->play(kSecond / 10);
		rig.player.set_stop_after(true);
		ASSERT_TRUE(play_until_idle(rig, 1));
		EXPECT_EQ(rig.heard(0), q[0].audio);
		EXPECT_EQ(rig.out->discards, 0);
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 20u);               // the second entry is where "play" goes on
		EXPECT_FALSE(rig.out->snapshot_open());
		EXPECT_FALSE(rig.done.load());
		// It held for that one stop: from the next track on, the queue plays to its end.
		rig.player.play_at(1);
		ASSERT_TRUE(play_until_idle(rig, 2));
		EXPECT_EQ(rig.heard(1), q[1].audio + q[2].audio);
		EXPECT_EQ(rig.stops_after.load(), 1);
	}
	{
		// Asked when the whole queue is decoded and waits behind what is heard: what waits is
		// dropped, and the track is finished from where it is, to the sample.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(q[0].audio.size() + q[1].audio.size() + q[2].audio.size()));
		rig.out->play(kSecond / 2);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 1; }));
		rig.player.set_stop_after(true);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));   // what waited is dropped ...
		ASSERT_TRUE(play_until_idle(rig, 1));                                  // ... and what comes now is played
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.heard(0), q[0].audio);
		EXPECT_EQ(rig.out->discards, 1);
		EXPECT_EQ(rig.out->soft_starts, 1);                      // the track goes on in mid-music after the cut: softly
		EXPECT_EQ(rig.next_after_stop.load(), 20u);
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 0}));
	}
	{
		// Taken back in time: the music goes on as if nothing had been asked.
		Rig rig;
		rig.out->manual = true;
		rig.out->capacity = kSecond / 4;
		rig.player.set_stay(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.queued(kSecond / 8));
		rig.player.set_stop_after(true);
		rig.out->play(kSecond / 10);
		rig.player.set_stop_after(false);
		ASSERT_TRUE(play_until_idle(rig, 1));
		EXPECT_EQ(rig.heard(0), q[0].audio + q[1].audio + q[2].audio);
		EXPECT_EQ(rig.stops_after.load(), 0);
	}
	{
		// Taken back when the track is already playing out its last samples: the next one follows.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.player.set_stop_after(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(rig.written(q[0].audio.size()));
		std::this_thread::sleep_for(std::chrono::milliseconds(120));
		EXPECT_EQ(rig.out->written_bytes(), q[0].audio.size());   // nothing of the second track is decoded: the player holds
		rig.out->play(kSecond / 2);
		rig.player.set_stop_after(false);
		ASSERT_TRUE(play_until_idle(rig, 1));
		EXPECT_EQ(rig.heard(0), q[0].audio + q[1].audio + q[2].audio);
		EXPECT_EQ(rig.stops_after.load(), 0);
	}
	{
		// Asked while the next track, which needs a stream of its own, waits for this one to play
		// out: it was opened by then, and was heard whole before anything stopped.
		const std::vector<Track> rates = {wav_track("sa3.wav", 0.5, 253), wav_track("sa4.wav", 0.3, 254, 16000), wav_track("sa5.wav", 0.3, 255)};
		Rig rig;
		rig.out->manual = true;
		rig.player.set_stay(true);
		rig.start(Rig::entries(rates));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_finishing(); }));
		rig.out->play(kSecond / 4);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));     // into the wait
		rig.player.set_stop_after(true);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));     // (asked while the first is heard)
		ASSERT_TRUE(play_until_idle(rig, 1));
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.heard(0), rates[0].audio);
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 20u);
		EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({10}));
		// It held for that one stop.
		rig.player.play_at(1);
		ASSERT_TRUE(play_until_idle(rig, 2));
		EXPECT_EQ(rig.id_order(), std::vector<uint64_t>({10, 20, 30}));
	}
	{
		// At the last track there is nothing that would have come; with "repeat all" it is the first.
		Rig rig;
		rig.player.set_stay(true);
		rig.player.set_stop_after(true);
		rig.start(Rig::entries({q[2]}));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		EXPECT_EQ(rig.stops_after.load(), 1);
		EXPECT_EQ(rig.next_after_stop.load(), 0u);
		Rig round;
		round.player.set_stay(true);
		round.player.set_repeat(Player::Repeat::All);
		round.player.set_stop_after(true);
		round.start(Rig::entries({q[2], q[0]}), 1);
		ASSERT_TRUE(Rig::wait_for([&] { return round.idles.load() == 1; }));
		EXPECT_EQ(round.heard(0), q[0].audio);
		EXPECT_EQ(round.next_after_stop.load(), 10u);
		// "Repeat one": what would have come is the same track again.
		Rig same;
		same.player.set_stay(true);
		same.player.set_repeat(Player::Repeat::One);
		same.player.set_stop_after(true);
		same.start(Rig::entries({q[2], q[0]}));
		ASSERT_TRUE(Rig::wait_for([&] { return same.idles.load() == 1; }));
		EXPECT_EQ(same.heard(0), q[2].audio);
		EXPECT_EQ(same.next_after_stop.load(), 10u);
	}
	{
		// A player that does not stay ends there.
		Rig rig;
		rig.player.set_stop_after(true);
		rig.start(Rig::entries(q));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));
		EXPECT_EQ(rig.heard(0), q[0].audio);
		EXPECT_EQ(rig.stops_after.load(), 1);
	}
}

// Playing everything equally loud. What reaches the output is the file's samples times one number
// per track; a track nobody knows the loudness of is not touched at all.
namespace {

std::vector<float> as_floats(const Bytes& bytes) {
	std::vector<float> out(bytes.size() / 4);
	std::memcpy(out.data(), bytes.data(), out.size() * 4);
	return out;
}
// A 16-bit track as the float samples a levelled stream carries, at one factor.
std::vector<float> levelled(const Bytes& audio, double db) {
	const double factor = std::pow(10.0, db / 20.0);
	std::vector<float> out;
	for (size_t i = 0; i + 1 < audio.size(); i += 2) {
		int16_t v;
		std::memcpy(&v, audio.data() + i, 2);
		out.push_back((float)(v / 32768.0 * factor));
	}
	return out;
}
LoudnessValues loudness(double track_db, double album_db, const std::string& album = "", double peak = 0.25) {
	LoudnessValues l;
	l.has_track = l.has_album = true;
	l.track_gain_db = track_db;
	l.album_gain_db = album_db;
	l.track_peak = l.album_peak = peak;
	l.album = album;
	return l;
}

}  // namespace

// The listener's filter and level for DSD made into PCM: the samples are what the converter makes
// with them, the path line says so; and a levelled track is converted at 0 dB, for the level is
// worked out from numbers measured at 0 dB.
TEST(Player, DsdIsConvertedWithTheFilterAndLevelChosen) {
	const std::vector<Track> q = {dsd_track("fc0.dff", 6, 34)};
	DsdConversion choice;
	choice.filter = DsdFilter::Wide;
	choice.gain_db = kDsdReferenceGainDb;
	{
		Rig rig;
		rig.out->refuse_dsd = true;
		rig.player.set_dsd_to_pcm(choice);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		DsdToPcm reference(2, 2822400, DsdToPcm::Options::of(choice));
		std::vector<float> pcm;
		reference.process(q[0].audio.data(), q[0].audio.size(), pcm);
		reference.finish(pcm);
		const Bytes expected((const uint8_t*)pcm.data(), (const uint8_t*)pcm.data() + pcm.size() * sizeof(float));
		EXPECT_EQ(streams[0].heard, expected);
		EXPECT_NE(rig.now_playing[0].output_path.find("(flat to 40 kHz, nothing above 80 kHz, 6 dB up: the reference level at full scale)"), std::string::npos)
			<< rig.now_playing[0].output_path;
	}
	{
		Rig rig;
		rig.out->refuse_dsd = true;
		rig.player.set_dsd_to_pcm(choice);
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries(q);
		entries[0].loudness = loudness(-6.0, -6.0);
		rig.start(entries);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		DsdConversion at_zero = choice;
		at_zero.gain_db = 0;
		DsdToPcm reference(2, 2822400, DsdToPcm::Options::of(at_zero));
		std::vector<float> pcm;
		reference.process(q[0].audio.data(), q[0].audio.size(), pcm);
		reference.finish(pcm);
		const std::vector<float> heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), pcm.size());
		const double factor = std::pow(10.0, -6.0 / 20);
		for (size_t i = 0; i < pcm.size(); ++i) ASSERT_NEAR(heard[i], pcm[i] * factor, 1e-6) << i;
		const std::string path = rig.now_playing[0].output_path;
		EXPECT_EQ(path.find("6 dB up"), std::string::npos) << path;
		EXPECT_NE(path.find("flat to 40 kHz"), std::string::npos) << path;
		EXPECT_NE(path.find("6.0 dB lower by Arietta"), std::string::npos) << path;
	}
}

// Two files of 32-bit samples, one with 24 bits in them and one with more: each has a stream opened for what it has.
TEST(Player, TracksOfMoreAndOfFewerThan24BitsHaveStreamsOfTheirOwn) {
	std::mt19937 rng(77);
	Bytes some(kRate * 3), all(kRate * 4);
	for (auto& b : some) b = (uint8_t)rng();
	for (auto& b : all) b = (uint8_t)rng();
	const Track few{{test_files::write_file("deep24.wav", test_files::wav(1, kRate, 24, some))}, some};
	const Track many{{test_files::write_file("deep32.wav", test_files::wav(1, kRate, 32, all))}, all};
	for (const bool deep_first : {false, true}) {
		Rig rig;
		rig.run(deep_first ? std::vector<Track>{many, few, few} : std::vector<Track>{few, few, many});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.bits, deep_first ? 32u : 24u);
		EXPECT_EQ(streams[1].format.bits, deep_first ? 24u : 32u);
	}
}

// DSD made into PCM, one track levelled and the next one's loudness not known: each is at its own level, whichever
// comes first, also where the rate is changed and every stream has the level's stage.
TEST(Player, DsdBesideLevelledDsdKeepsItsOwnLevel) {
	const std::vector<Track> q = {dsd_track("lvd0.dff", 30, 35), dsd_track("lvd1.dff", 30, 36)};
	const auto heard = [](Rig& rig) {
		Bytes all;
		for (const auto& s : rig.out->snapshot()) all.insert(all.end(), s.heard.begin(), s.heard.end());
		return as_floats(all);
	};
	const auto level = [](const std::vector<float>& v, size_t from, size_t to) {
		double sum = 0;
		for (size_t i = from; i < to; ++i) sum += (double)v[i] * v[i];
		return 10 * std::log10(sum / (double)(to - from));
	};
	DsdConversion choice;
	choice.gain_db = kDsdReferenceGainDb;
	for (const bool resampled : {false, true})
		for (const size_t levelled_one : {(size_t)0, (size_t)1}) {
			SCOPED_TRACE((resampled ? "resampled, levelled: " : "levelled: ") + std::to_string(levelled_one));
			const auto run = [&](Rig& rig, const std::vector<size_t>& which) {
				rig.out->refuse_dsd = true;
				if (resampled) rig.out->caps.rates = {48000, 96000};
				rig.player.set_dsd_to_pcm(choice);
				rig.player.set_level(LevelMode::Track);
				std::vector<QueueEntry> entries;
				for (const size_t i : which) {
					entries.push_back({q[i].ref, (i + 1) * 10});
					if (i == levelled_one) entries.back().loudness = loudness(-6.0, -6.0);
				}
				rig.start(entries);
				rig.thread.join();
			};
			Rig together, first, second;
			run(together, {0, 1});
			run(first, {0});
			run(second, {1});
			const std::vector<float> both = heard(together), one = heard(first), two = heard(second);
			ASSERT_NEAR((double)both.size(), (double)(one.size() + two.size()), 4.0);
			const size_t n = one.size(), edge = n / 10;
			EXPECT_NEAR(level(both, edge, n - edge), level(one, edge, n - edge), 0.1);
			EXPECT_NEAR(level(both, n + edge, both.size() - edge), level(two, edge, two.size() - edge), 0.1);
		}
}

TEST(Player, PlaysTracksEquallyLoud) {
	const std::vector<Track> q = {wav_track("lv0.wav", 0.5, 270), wav_track("lv1.wav", 0.5, 271), wav_track("lv2.wav", 0.5, 272)};
	{
		// By tracks: each at its own level, in one stream, the level changing at the track's first sample.
		Rig rig;
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries(q);
		entries[0].loudness = loudness(-6.0, -4.0, "one album");
		entries[1].loudness = loudness(-9.0, -4.0, "one album");
		entries[2].loudness = loudness(3.0, -4.0, "one album");
		rig.start(entries);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		const std::vector<float> heard = as_floats(streams[0].heard);
		const std::vector<float> first = levelled(q[0].audio, -6.0), second = levelled(q[1].audio, -9.0), third = levelled(q[2].audio, 3.0);
		ASSERT_EQ(heard.size(), first.size() + second.size() + third.size());
		for (size_t i = 0; i < first.size(); ++i) ASSERT_EQ(heard[i], first[i]) << i;
		// The second track glides to its level over ten milliseconds (80 samples) and is then at it.
		const size_t at = first.size();
		EXPECT_EQ(heard[at], levelled(q[1].audio, -6.0)[0]);       // its first sample: still the level before
		for (size_t i = 80; i < second.size(); ++i) ASSERT_EQ(heard[at + i], second[i]) << i;
		for (size_t i = 80; i < third.size(); ++i) ASSERT_EQ(heard[at + second.size() + i], third[i]) << i;
		// And it is said, per track.
		ASSERT_EQ(rig.now_playing.size(), 3u);
		EXPECT_EQ(rig.now_playing[0].level, "6.0 dB lower by Arietta (the track's loudness)");
		EXPECT_DOUBLE_EQ(rig.now_playing[1].level_db, -9.0);
		EXPECT_EQ(rig.now_playing[2].level, "3.0 dB higher by Arietta (the track's loudness)");
		EXPECT_NE(rig.now_playing[0].output_path.find("6.0 dB lower by Arietta"), std::string::npos) << rig.now_playing[0].output_path;
	}
	{
		// By albums, and automatically among the album: one level for all three, nothing changes between them.
		for (const LevelMode mode : {LevelMode::Album, LevelMode::Auto}) {
			Rig rig;
			rig.player.set_level(mode);
			std::vector<QueueEntry> entries = Rig::entries(q);
			entries[0].loudness = loudness(-6.0, -4.0, "one album");
			entries[1].loudness = loudness(-9.0, -4.0, "one album");
			entries[2].loudness = loudness(3.0, -4.0, "one album");
			rig.start(entries);
			rig.thread.join();
			ASSERT_EQ(rig.out->snapshot().size(), 1u);
			EXPECT_EQ(as_floats(rig.heard()), levelled(q[0].audio + q[1].audio + q[2].audio, -4.0));
			EXPECT_EQ(rig.now_playing[1].level, "4.0 dB lower by Arietta (the album's loudness)");
		}
	}
	{
		// Automatically, tracks of different albums: each by itself.
		Rig rig;
		rig.player.set_level(LevelMode::Auto);
		std::vector<QueueEntry> entries = Rig::entries({q[0], q[1]});
		entries[0].loudness = loudness(-6.0, -4.0, "an album");
		entries[1].loudness = loudness(-9.0, -2.0, "another album");
		rig.start(entries);
		rig.thread.join();
		EXPECT_DOUBLE_EQ(rig.now_playing[0].level_db, -6.0);
		EXPECT_DOUBLE_EQ(rig.now_playing[1].level_db, -9.0);
	}
	{
		// Never up so far that it clips, and another loudness to aim at.
		Rig rig;
		rig.player.set_level(LevelMode::Track, -14.0);              // 4 dB louder than the usual aim
		std::vector<QueueEntry> entries = Rig::entries({q[0]});
		entries[0].loudness = loudness(1.0, 1.0, "", 0.75);         // 5 dB up are wanted; 2.5 dB of room
		rig.start(entries);
		rig.thread.join();
		EXPECT_NEAR(rig.now_playing[0].level_db, 2.4988, 1e-3);
		EXPECT_NE(rig.now_playing[0].level.find("5.0 dB would clip"), std::string::npos) << rig.now_playing[0].level;
	}
}

TEST(Player, LeavesAloneWhatItKnowsNoLoudnessOf) {
	const std::vector<Track> q = {wav_track("ll0.wav", 0.5, 275), wav_track("ll1.wav", 0.5, 276), wav_track("ll2.wav", 0.5, 277)};
	{
		// Nothing known about any of them: the file's samples, as they are, though levelling is on.
		Rig rig;
		rig.player.set_level(LevelMode::Album);
		rig.run(q);
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.pcm, PcmFormat::S16);
		EXPECT_EQ(rig.heard(), q[0].audio + q[1].audio + q[2].audio);
		EXPECT_EQ(rig.now_playing[0].level, "");
		EXPECT_EQ(rig.now_playing[0].not_levelled, "its loudness is not known");      // said, not silently left
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
	}
	{
		// Known for the first and the last: those are levelled, the one between is played untouched,
		// in a stream of its own.
		Rig rig;
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries(q);
		entries[0].loudness = loudness(-6.0, -6.0);
		entries[2].loudness = loudness(-3.0, -3.0);
		rig.start(entries);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(as_floats(streams[0].heard), levelled(q[0].audio, -6.0));
		EXPECT_EQ(streams[1].format.pcm, PcmFormat::S16);
		EXPECT_EQ(streams[1].heard, q[1].audio);
		EXPECT_EQ(as_floats(streams[2].heard), levelled(q[2].audio, -3.0));
		EXPECT_EQ(rig.now_playing[1].level, "");
		EXPECT_EQ(rig.now_playing[1].not_levelled, "its loudness is not known");
		EXPECT_EQ(rig.now_playing[0].not_levelled, "");
	}
	{
		// Off: what is known is of no account.
		Rig rig;
		std::vector<QueueEntry> entries = Rig::entries({q[0]});
		entries[0].loudness = loudness(-6.0, -6.0);
		rig.start(entries);
		rig.thread.join();
		EXPECT_EQ(rig.heard(), q[0].audio);
		EXPECT_EQ(rig.now_playing[0].not_levelled, "");
	}
	{
		// DSD that goes out as DSD keeps its level; if levelling is asked for DSD too, it is converted, and that is said.
		const Track dsd = dsd_track("ll.dff", 30, 278);
		Rig rig;
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries({dsd});
		entries[0].loudness = loudness(-6.0, -6.0);
		rig.start(entries);
		rig.thread.join();
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(rig.heard(), dsd.audio);
		EXPECT_EQ(rig.now_playing[0].level, "");
		EXPECT_EQ(rig.now_playing[0].not_levelled, "DSD goes out as DSD");
		Rig converting;
		converting.player.set_level(LevelMode::Track, -18.0, true);
		converting.start(entries);
		converting.thread.join();
		ASSERT_EQ(converting.out->snapshot().size(), 1u);
		EXPECT_EQ(converting.out->snapshot()[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(converting.now_playing[0].level, "6.0 dB lower by Arietta (the track's loudness)");
		EXPECT_EQ(converting.now_playing[0].not_levelled, "");
		ASSERT_FALSE(converting.notices.empty());
		EXPECT_NE(converting.notices[0].find("converting it to PCM"), std::string::npos) << converting.notices[0];
	}
}

// What the file's own tags say is used where the queue's maker says nothing; and levelling can be
// switched on and off while a track plays, which goes on from where it is.
TEST(Player, LevelsByTheFilesTagsAndWhileItPlays) {
	std::mt19937 rng(279);
	Bytes pcm(44100 * 4);                                          // a second of stereo at 44.1 kHz
	for (auto& b : pcm) b = (uint8_t)rng();
	const std::string tagged = test_files::write_file("lvt.flac", test_files::flac_with_block(test_files::flac_verbatim(2, 44100, pcm), 4,
	                                                                                           test_files::vorbis_comments({{"REPLAYGAIN_TRACK_GAIN", "-5.00 dB"},
	                                                                                                                        {"REPLAYGAIN_TRACK_PEAK", "0.999"}})));
	{
		Rig rig;
		rig.player.set_level(LevelMode::Track);
		rig.run({{{tagged}, pcm}});
		EXPECT_EQ(as_floats(rig.heard()), levelled(pcm, -5.0));
		EXPECT_EQ(rig.now_playing[0].level, "5.0 dB lower by Arietta (the track's loudness)");
	}
	{
		// What the queue's maker knows counts before the tags.
		Rig rig;
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = {{{tagged}, 10}};
		entries[0].loudness = loudness(-2.0, -2.0);
		rig.start(entries);
		rig.thread.join();
		EXPECT_DOUBLE_EQ(rig.now_playing[0].level_db, -2.0);
	}
	{
		// Switched on in the middle of the track, and off again.
		Rig rig;
		rig.out->manual = true;
		rig.start(std::vector<Track>{{{tagged}, pcm}});
		const size_t quarter = pcm.size() / 4;
		ASSERT_TRUE(rig.queued(quarter));
		rig.out->play(quarter);
		rig.player.set_level(LevelMode::Track);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		ASSERT_TRUE(rig.queued(quarter * 2));                      // float samples: twice the bytes for the same music
		rig.out->play(quarter * 2);
		rig.player.set_level(LevelMode::Off);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[0].heard, part(pcm, 0, quarter));
		EXPECT_EQ(as_floats(streams[1].heard), levelled(part(pcm, quarter, 2 * quarter), -5.0));
		EXPECT_EQ(streams[2].heard, part(pcm, 2 * quarter));
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 0, 0}));
	}
}

// The equaliser: everything that plays goes through it, in the order level, then filters; DSD is
// converted for it, and that is said.
namespace {

// 16-bit samples through a profile as the stream carries them: at a level first, then the filters.
std::vector<float> equalised(const Bytes& audio, const EqProfile& profile, uint32_t rate, uint32_t channels, double level_db = 0) {
	std::vector<double> work;
	const double factor = std::pow(10.0, level_db / 20.0);
	for (size_t i = 0; i + 1 < audio.size(); i += 2) {
		int16_t v;
		std::memcpy(&v, audio.data() + i, 2);
		work.push_back(level_db == 0 ? v / 32768.0 : v / 32768.0 * factor);   // handed on as doubles
	}
	Equaliser eq(profile, rate, channels);
	eq.process(work.data(), work.size() / channels);
	return std::vector<float>(work.begin(), work.end());
}

}  // namespace

// A profile in which one number is none ("Gain nan dB"), read from its file as the app and the
// command line read it: the music goes through the filters that are left, as PCM and made into DSD
// (where every sample was no number, the modulator's bits stood still: full scale into the DAC).
TEST(Player, AProfileWithANumberThatIsNoneStillPlaysMusic) {
	const std::string good = "Preamp: -5 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5 dB Q 0.7\n", broken = good + "Filter 2: ON PK Fc 1000 Hz Gain nan dB Q 1.0\n";
	const std::vector<Track> q = {wav_track("eq-none.wav", 0.5, 280)};
	const auto play = [&](const std::string& text, bool dsd) {
		auto profile = std::make_shared<EqProfile>();
		std::string why;
		EXPECT_TRUE(read_eq(test_files::write_file("ParametricEQ.txt", test_files::Bytes(text.begin(), text.end())), *profile, &why)) << why;
		Rig rig;
		rig.player.set_equaliser(profile);
		if (dsd) rig.player.set_dsd_output(2822400, 7);
		rig.run(q);
		return rig.out->snapshot();
	};
	for (const bool dsd : {false, true}) {
		const auto as_meant = play(good, dsd), heard = play(broken, dsd);
		ASSERT_EQ(heard.size(), 1u);
		ASSERT_EQ(as_meant.size(), 1u);
		EXPECT_EQ(heard[0].format.kind, dsd ? SampleKind::DSD : SampleKind::PCM);
		EXPECT_FALSE(heard[0].heard.empty());
		EXPECT_TRUE(heard[0].heard == as_meant[0].heard) << (dsd ? "as DSD" : "as PCM");
	}
}

TEST(Player, PlaysThroughAnEqualiser) {
	const std::vector<Track> q = {wav_track("eq0.wav", 0.5, 280), wav_track("eq1.wav", 0.5, 281)};
	const auto profile = std::make_shared<EqProfile>(parse_eq("Preamp: -5 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5 dB Q 0.7\nFilter 2: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Test Phones"));
	{
		// Two tracks in one stream: the filters run on across the change, as the music does.
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		EXPECT_EQ(as_floats(streams[0].heard), equalised(q[0].audio + q[1].audio, *profile, kRate, 1));
		EXPECT_NE(rig.now_playing[0].output_path.find("equalised by Arietta (\"Test Phones\", 2 filters, 5.0 dB lower so that what it raises cannot clip)"), std::string::npos)
			<< rig.now_playing[0].output_path;
	}
	{
		// With levelling: at its level first, then through the filters, and both are said.
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries({q[0]});
		entries[0].loudness = loudness(-6.0, -6.0);
		rig.start(entries);
		rig.thread.join();
		EXPECT_EQ(as_floats(rig.heard()), equalised(q[0].audio, *profile, kRate, 1, -6.0));
		const std::string& path = rig.now_playing[0].output_path;
		EXPECT_NE(path.find("equalised by Arietta"), std::string::npos) << path;
		EXPECT_NE(path.find("6.0 dB lower by Arietta (the track's loudness)"), std::string::npos) << path;
		// Each stage says its kind, at its place (a window leads from a step to its setting by it):
		// the level where the leveller stands, before the filters.
		const NowPlaying& np = rig.now_playing[0];
		ASSERT_EQ(np.stage_kinds.size(), np.stages.size());
		ASSERT_EQ(np.stages.size(), 2u);
		EXPECT_EQ(np.stage_kinds[0], "level");
		EXPECT_EQ(np.stages[0], "6.0 dB lower by Arietta (the track's loudness)");
		EXPECT_EQ(np.stage_kinds[1], "eq");
	}
	{
		// Switched on while a track plays, changed for another, and off: each time on from where it is.
		const auto other = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 800 Hz Gain -9 dB Q 2\n", "Other"));
		const Track track = wav_track("eq2.wav", 2.0, 282);
		Rig rig;
		rig.out->manual = true;
		rig.start(std::vector<Track>{track});
		const size_t quarter = track.audio.size() / 4;
		ASSERT_TRUE(rig.queued(quarter));
		rig.out->play(quarter);
		rig.player.set_equaliser(profile);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		ASSERT_TRUE(rig.queued(quarter * 2));
		rig.out->play(quarter * 2);
		rig.player.set_equaliser(other);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		ASSERT_TRUE(rig.queued(quarter * 2));
		rig.out->play(quarter * 2);
		rig.player.set_equaliser(nullptr);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 4; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 4u);
		EXPECT_EQ(streams[0].heard, part(track.audio, 0, quarter));
		EXPECT_EQ(as_floats(streams[1].heard), equalised(part(track.audio, quarter, 2 * quarter), *profile, kRate, 1));
		EXPECT_EQ(as_floats(streams[2].heard), equalised(part(track.audio, 2 * quarter, 3 * quarter), *other, kRate, 1));
		EXPECT_EQ(streams[3].format.pcm, PcmFormat::S16);
		EXPECT_EQ(streams[3].heard, part(track.audio, 3 * quarter));
	}
	{
		// A profile without filters is no equaliser.
		Rig rig;
		rig.player.set_equaliser(std::make_shared<EqProfile>());
		rig.run({q[0]});
		EXPECT_EQ(rig.heard(), q[0].audio);
	}
	{
		// DSD: converted to PCM for it, which is said; where native DSD was demanded, DSD goes past it, which is said too.
		const Track dsd = dsd_track("eq.dff", 30, 283);
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the equaliser is on"), std::string::npos) << rig.notices[0];
		EXPECT_NE(rig.now_playing[0].output_path.find("equalised by Arietta"), std::string::npos);
		Rig native;
		native.player.set_dsd_mode(Player::DsdMode::Native);
		native.player.set_equaliser(profile);
		native.run({dsd});
		EXPECT_EQ(native.heard(), dsd.audio);
		ASSERT_FALSE(native.notices.empty());
		EXPECT_NE(native.notices[0].find("does not reach DSD"), std::string::npos) << native.notices[0];
	}
}

// A player that stays: when the queue has played out it waits, with the output closed, for what
// comes next.
TEST(Player, StaysWhenToldTo) {
	const std::vector<Track> q = {wav_track("st0.wav", 0.5, 240), wav_track("st1.wav", 0.5, 241), wav_track("st2.wav", 1, 242)};
	Rig rig;
	rig.player.set_stay(true);
	rig.start(Rig::entries({q[0]}));
	ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
	EXPECT_FALSE(rig.done.load());
	EXPECT_EQ(rig.heard(0), q[0].audio);
	EXPECT_FALSE(rig.out->snapshot_open());
	// Keys that mean nothing now do nothing.
	rig.player.next();
	rig.player.seek_by(5);
	rig.player.toggle_pause();
	rig.player.set_volume_db(-6);
	// A new queue alone starts nothing; being told where to play does.
	rig.player.set_queue(Rig::entries({q[1], q[2]}));
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	EXPECT_EQ(rig.out->snapshot().size(), 1u);
	rig.player.set_paused(false);
	rig.player.play_at(0);
	ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 2; }));
	ASSERT_EQ(rig.out->snapshot().size(), 2u);
	EXPECT_EQ(rig.heard(1), q[1].audio + q[2].audio);
	EXPECT_NEAR(rig.out->gain_now(), std::pow(10.0, -6.0 / 20.0), 1e-9);   // the volume set meanwhile holds
	// "Next" and "previous" move the place it goes on from, and begin nothing.
	rig.player.next();
	rig.player.next();
	rig.player.previous();
	EXPECT_EQ(rig.player.standing().entry, Rig::entries({q[1], q[2]})[0].id);
	rig.player.next();
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	EXPECT_EQ(rig.idles.load(), 2);
	EXPECT_FALSE(rig.player.standing().going);
	rig.player.go_on();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 3; }));
	EXPECT_EQ(rig.heard(2), q[2].audio);
	EXPECT_FALSE(rig.done.load());
	rig.player.stop();
	ASSERT_TRUE(Rig::wait_for([&] { return rig.done.load(); }));

	// Halting in the middle of the music: silence at once, and waiting.
	Rig halted;
	halted.out->manual = true;
	halted.player.set_stay(true);
	halted.start(Rig::entries(q));
	ASSERT_TRUE(halted.written(2 * kSecond));
	ASSERT_EQ(halted.out->play(4000), 4000u);
	halted.player.halt();
	ASSERT_TRUE(Rig::wait_for([&] { return halted.idles.load() == 1; }));
	EXPECT_FALSE(halted.out->snapshot_open());
	EXPECT_EQ(halted.heard(), part(q[0].audio, 0, 4000));
	// Begun with nothing to play: waiting from the start.
	Rig empty;
	empty.player.set_stay(true);
	empty.start(Rig::entries(q), SIZE_MAX);
	ASSERT_TRUE(Rig::wait_for([&] { return empty.idles.load() == 1; }));
	EXPECT_TRUE(empty.out->snapshot().empty());
	empty.player.play_at(2, 0.5);
	ASSERT_TRUE(Rig::wait_for([&] { return empty.idles.load() == 2; }));
	EXPECT_EQ(empty.heard(), part(q[2].audio, kSecond / 2));
}

// A correction filter and crossfeed: stages like the equaliser, with two things of their own. A
// long filter holds audio back, and the player must still know which sample is whose; and
// crossfeed is for left and right only.
namespace {

std::vector<double> as_doubles(const Bytes& audio) {
	std::vector<double> out;
	for (size_t i = 0; i + 1 < audio.size(); i += 2) {
		int16_t v;
		std::memcpy(&v, audio.data() + i, 2);
		out.push_back(v / 32768.0);
	}
	return out;
}

// A filter in a file, as float samples, that raises nothing (the sum of its points is below one,
// whatever their signs), with its loudest point at `peak`. Returns the points as the file holds them.
std::vector<double> filter_points(size_t points, size_t peak, unsigned seed) {
	std::mt19937 rng(seed);
	std::uniform_real_distribution<double> d(-1, 1);
	std::vector<double> h(points);
	double sum = 0;
	for (size_t i = 0; i < points; ++i) {
		h[i] = d(rng) * std::exp(-(double)(i > peak ? i - peak : peak - i) / (double)(points / 6 + 1)) * 0.2;
		if (i == peak) h[i] = 1.0;
		sum += std::fabs(h[i]);
	}
	for (double& v : h) v = (double)(float)(v * 0.9 / sum);
	return h;
}
std::shared_ptr<Correction> correction_from(const std::string& name, uint32_t rate, const std::vector<std::vector<double>>& channels) {
	std::vector<float> samples(channels[0].size() * channels.size());
	for (size_t c = 0; c < channels.size(); ++c)
		for (size_t i = 0; i < channels[c].size(); ++i) samples[i * channels.size() + c] = (float)channels[c][i];
	auto correction = std::make_shared<Correction>();
	std::string why;
	EXPECT_TRUE(read_correction({test_files::write_file(name, test_files::wav_float((unsigned)channels.size(), rate, samples))}, *correction, &why)) << why;
	return correction;
}
Track stereo_track(const std::string& name, double seconds, unsigned seed, unsigned rate = kRate) {
	std::mt19937 rng(seed);
	Bytes audio((size_t)(seconds * rate) * 4);
	for (auto& b : audio) b = (uint8_t)rng();
	return {{test_files::write_file(name, test_files::wav(2, rate, 16, audio))}, audio};
}

// Separate encodes of one continuous tone. Check the actual output across
// the join as well as the decoded lengths, with no silent frames inserted.
TEST(Player, AdjacentLossyTracksKeepTheJoin) {
	const AudioFormat format{SampleKind::PCM, 44100, 2, PcmFormat::F32, 24};
	const size_t frames = 44100 + 333;
	for (const EncodeAs as : {EncodeAs::Mp3, EncodeAs::Aac}) {
		if (!can_encode(as)) continue;
		SCOPED_TRACE(encode_kind(as).name);
		std::vector<Track> tracks;
		for (size_t piece = 0; piece < 2; ++piece) {
			const auto file = test_files::temp_dir() / ("join-" + std::to_string(piece) + encode_kind(as).ending);
			std::vector<float> samples(frames * 2);
			for (size_t i = 0; i < frames; ++i)
				samples[2 * i] = samples[2 * i + 1] = (float)(0.5 * std::sin(6.283185307179586 * 997 * (piece * frames + i) / format.rate));
			Encoder encoder(file.generic_string(), format, {as});
			encoder.write(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(float));
			encoder.finish();
			tracks.push_back({{file.generic_string()}, {}});
		}
		Rig rig;
		rig.run(tracks);
		ASSERT_TRUE(rig.errors.empty()) << rig.errors.front();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		const auto& stream = streams.front();
		ASSERT_EQ(stream.format.rate, format.rate);
		ASSERT_EQ(stream.format.channels, 2u);
		std::vector<double> samples;
		ASSERT_EQ(pcm_to_doubles(stream.format, stream.heard.data(), stream.heard.size(), samples), frames * 4);
		// In each 64-frame slice around the boundary the tone is still there.
		for (size_t start = frames - 1024; start < frames + 1024; start += 64) {
			double energy = 0;
			for (size_t i = start; i < start + 64; ++i) energy += samples[2 * i] * samples[2 * i];
			ASSERT_GT(energy / 64, 0.04) << start;
		}
	}
}

}  // namespace

// An output that gives a device each track by itself is told of each before its audio comes: what it is called, how long it
// sounds, where in the stream it begins, and whether the music runs on into the ones behind it.
TEST(Player, AnOutputIsToldOfEachTrackBeforeItsAudio) {
	const auto pausing = [](Track t) {
		std::fill(t.audio.end() - kRate / 20 * 4, t.audio.end(), (uint8_t)0);
		t.ref = {test_files::write_file(std::filesystem::path(t.ref.path).filename().string(), test_files::wav(2, kRate, 16, t.audio))};
		return t;
	};
	// (Of one folder, and so of one album: the first two run on into the third, behind which there is a pause; the last one is of another kind, and so begins a stream of its own.)
	const Track a = stereo_track("told-a.wav", 1, 1), b = stereo_track("told-b.wav", 1.5, 2), c = pausing(stereo_track("told-c.wav", 2, 3)), d = stereo_track("told-d.wav", 1, 4);
	const Track fast = stereo_track("told-e.wav", 1, 5, 48000);
	using How = Output::Tracks;
	for (const How how : {How::UnlessTheyRunOn, How::ByThemselves, How::InOneStream}) {
		SCOPED_TRACE((int)how);
		Rig rig;
		rig.out->tracks = how;
		rig.run({a, b, c, d, fast});
		ASSERT_EQ(rig.out->coming.size(), 5u);
		const double seconds[] = {1, 1.5, 2, 1, 1};
		const uint64_t at[] = {0, 1, 5, 9, 0};
		for (size_t n = 0; n < 5; ++n) {
			const fake::State::Next& next = rig.out->coming[n];
			SCOPED_TRACE(n);
			EXPECT_NEAR(next.what.seconds, seconds[n], 1e-9);
			EXPECT_FALSE(next.what.guessed);
			EXPECT_FALSE(next.what.live);
			EXPECT_EQ(next.at, n == 2 ? (uint64_t)(2.5 * kRate) * 4 : n == 3 ? (uint64_t)(4.5 * kRate) * 4 : at[n] * kRate * 4);
			EXPECT_EQ(next.stream, n < 4 ? (n == 0 ? 0 : 1) : 1);
			EXPECT_NE(next.what.title.find("told-"), std::string::npos) << next.what.title;
			// Known to go together: up to the next pause, each from itself on.
			const bool asked = how == How::UnlessTheyRunOn;
			EXPECT_NEAR(next.what.run_seconds, !asked ? 0 : n == 0 ? 4.5 : n == 1 ? 3.5 : 0, 1e-9);
			EXPECT_EQ(next.what.run_titles.size(), !asked ? 0u : n == 0 ? 3u : n == 1 ? 2u : 0u);
			EXPECT_EQ(next.what.follows_on, asked && (n == 1 || n == 2));
		}
	}
	// One that is played at another level needs a stream of its own: it is not promised in this one.
	{
		Rig levelled;
		levelled.out->tracks = How::UnlessTheyRunOn;
		levelled.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = {{a.ref}, {b.ref}};
		entries[0].id = 1, entries[1].id = 2;
		entries[1].loudness.has_track = true, entries[1].loudness.track_gain_db = -6;
		levelled.player.run(entries, 0);
		ASSERT_EQ(levelled.out->coming.size(), 2u);
		EXPECT_EQ(levelled.out->coming[0].what.run_titles.size(), 0u);
	}
	// With a crossfade nobody knows where one ends.
	Rig rig;
	rig.out->tracks = How::ByThemselves;
	rig.player.set_crossfade({0.2, true});
	rig.run({a, b});
	ASSERT_EQ(rig.out->coming.size(), 2u);
	EXPECT_LT(rig.out->coming[0].what.run_seconds, 0);
	EXPECT_TRUE(rig.out->coming[1].what.follows_on);
}

// Two seconds of stereo, once as one file and once as 100 unequal tracks. Some
// are shorter than the filter delay. Each pair adds up to exactly 40 ms, but its
// first track generally ends between two frames at the new rate.
TEST(Player, GaplessAcrossOneHundredTracks) {
	const Track whole = stereo_track("whole.wav", 2, 710, 44100);
	std::vector<Track> split;
	size_t at = 0;
	for (size_t pair = 0; pair < 50; ++pair) {
		const size_t first = 1 + (pair * 317) % 1763;
		for (size_t frames : {first, 1764 - first}) {
			const auto audio = part(whole.audio, at, at + frames * 4);
			const auto name = "piece-" + std::to_string(split.size()) + ".wav";
			split.push_back({{test_files::write_file(name, test_files::wav(2, 44100, 16, audio))}, audio});
			at += frames * 4;
		}
	}
	ASSERT_EQ(at, whole.audio.size());

	enum class Mode { Native, Resampled, FiltersAndResampling };
	for (auto mode : {Mode::Native, Mode::Resampled, Mode::FiltersAndResampling}) {
		const bool resample = mode != Mode::Native;
		const bool filters = mode == Mode::FiltersAndResampling;
		SCOPED_TRACE(filters ? "EQ, convolution and resampling" : resample ? "resampling" : "native");
		Rig album, tracks;
		if (resample) album.out->system_rate = tracks.out->system_rate = 48000;
		if (filters) {
			const auto eq = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Gapless"));
			const auto room = correction_from("gapless-room.wav", 44100, {filter_points(4001, 2000, 711)});
			for (Rig* rig : {&album, &tracks}) {
				rig->player.set_equaliser(eq);
				rig->player.set_correction(room);
			}
		}
		album.run({whole});
		tracks.run(split);
		const auto order = tracks.track_order();
		EXPECT_EQ(order.size(), split.size());
		for (size_t i = 0; i < order.size(); ++i) EXPECT_EQ(order[i], i);
		for (Rig* rig : {&album, &tracks}) {
			ASSERT_TRUE(rig->errors.empty()) << rig->errors.front();
			const auto streams = rig->out->snapshot();
			ASSERT_EQ(std::count_if(streams.begin(), streams.end(), [](const auto& s) { return !s.heard.empty(); }), 1);
			ASSERT_EQ(streams.back().format.rate, resample ? 48000u : 44100u);
			ASSERT_EQ(streams.back().heard.size(), resample ? 96000u * 8 : whole.audio.size());
			if (filters) {
				ASSERT_FALSE(rig->now_playing.empty());
				const auto& path = rig->now_playing.front().output_path;
				EXPECT_NE(path.find("equalised"), std::string::npos) << path;
				EXPECT_NE(path.find("correction filter"), std::string::npos) << path;
			}
		}
		const auto expected = album.out->snapshot().back().heard;
		if (!resample) EXPECT_EQ(expected, whole.audio);
		const auto actual = tracks.out->snapshot().back().heard;
		const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin());
		EXPECT_TRUE(mismatch.first == expected.end()) << "first difference at frame " << (mismatch.first - expected.begin()) / (resample ? 8 : 4);
	}
}

TEST(Player, PlaysThroughACorrectionFilter) {
	const std::vector<Track> q = {wav_track("cv0.wav", 1.0, 290), wav_track("cv1.wav", 1.0, 291)};
	const std::vector<double> h = filter_points(4001, 2000, 292);
	const auto correction = correction_from("Test room.wav", kRate, {h});
	std::vector<double> plain;
	convolve_plainly(as_doubles(q[0].audio + q[1].audio), h, 2000, plain);
	{
		// Two tracks in one stream: the filter runs on across the change, and what comes out is
		// the plain sum of products with the numbers of the file, as long as what went in.
		Rig rig;
		rig.player.set_correction(correction);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		const std::vector<float> heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), plain.size());
		for (size_t i = 0; i < heard.size(); ++i) ASSERT_NEAR(heard[i], plain[i], 1e-7) << i;
		EXPECT_NE(rig.now_playing[0].output_path.find("correction filter applied by Arietta (\"Test room\", 4001 points)"), std::string::npos) << rig.now_playing[0].output_path;
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		// The filter holds audio back (its own delay of a quarter of a second here, and a block
		// it has not filled yet). The second track is still announced when its first sample is
		// heard, not when the decoder opened it.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_correction(correction);
		rig.start(q);
		const size_t boundary = q[0].audio.size() / 2 * 4;           // the first track as float samples
		ASSERT_TRUE(rig.written(boundary + 8000));
		rig.out->play(boundary - 400);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0}));
		rig.out->play(800);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
		rig.play_to_the_end();
		const std::vector<float> heard = as_floats(rig.heard());
		ASSERT_EQ(heard.size(), plain.size());
		for (size_t i = 0; i < heard.size(); ++i) ASSERT_NEAR(heard[i], plain[i], 1e-7) << i;
	}
	{
		// After a seek the filter starts anew with what is played from there.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_correction(correction);
		rig.start({q[0]});
		ASSERT_TRUE(rig.queued(8000));
		rig.out->play(4000);
		rig.player.seek_to(0.5);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
		rig.play_to_the_end();
		std::vector<double> rest;
		convolve_plainly(as_doubles(part(q[0].audio, kSecond / 2)), h, 2000, rest);
		const std::vector<float> heard = as_floats(rig.heard());
		ASSERT_EQ(heard.size(), 1000 + rest.size());
		for (size_t i = 0; i < rest.size(); ++i) ASSERT_NEAR(heard[1000 + i], rest[i], 1e-7) << i;
	}
	{
		// A filter for two channels has nothing for one: said, and the audio is played as it is.
		const auto two = correction_from("Pair.wav", kRate, {h, h});
		Rig rig;
		rig.player.set_correction(two);
		rig.run({q[0]});
		EXPECT_EQ(rig.heard(), q[0].audio);
		EXPECT_EQ(rig.out->snapshot()[0].format.pcm, PcmFormat::S16);
		ASSERT_EQ(rig.notices.size(), 1u);
		EXPECT_NE(rig.notices[0].find("made for 2 channels and this audio has 1"), std::string::npos) << rig.notices[0];
		EXPECT_EQ(rig.now_playing[0].output_path.find("correction"), std::string::npos);
	}
	{
		// But where the one channel is heard from both loudspeakers, each has its own filter, and the bars are dark.
		std::vector<double> right(h.size(), 0.0);
		right[2000] = 0.5;
		const auto two = correction_from("Pair-both.wav", kRate, {h, right});
		Rig rig;
		rig.out->caps.layouts = {{2, {Channel::FL, Channel::FR}}};
		rig.player.set_correction(two);
		rig.run({q[0]});
		EXPECT_TRUE(rig.notices.empty()) << rig.notices[0];
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.channels, 2u);
		const std::vector<double> in = as_doubles(q[0].audio);
		std::vector<double> left;
		convolve_plainly(in, h, 2000, left);
		const std::vector<float> heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), 2 * in.size());
		for (size_t i = 0; i < in.size(); ++i) {
			ASSERT_NEAR(heard[2 * i], left[i], 1e-6) << i;
			ASSERT_NEAR(heard[2 * i + 1], 0.5 * in[i], 1e-6) << i;
		}
		EXPECT_NE(rig.now_playing[0].output_path.find("correction filter"), std::string::npos) << rig.now_playing[0].output_path;
		EXPECT_FALSE(rig.now_playing[0].exact);
	}
	{
		// Switched on while it plays, and off again: each time on from where it is.
		const Track track = wav_track("cv2.wav", 2.0, 293);
		Rig rig;
		rig.out->manual = true;
		rig.start(std::vector<Track>{track});
		const size_t quarter = track.audio.size() / 4;
		ASSERT_TRUE(rig.queued(quarter));
		rig.out->play(quarter);
		rig.player.set_correction(correction);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		ASSERT_TRUE(rig.queued(quarter * 2));
		rig.out->play(quarter * 2);
		rig.player.set_correction(nullptr);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[0].heard, part(track.audio, 0, quarter));
		std::vector<double> middle;
		convolve_plainly(as_doubles(part(track.audio, quarter)), h, 2000, middle);
		const std::vector<float> heard = as_floats(streams[1].heard);
		ASSERT_EQ(heard.size(), quarter / 2);
		// (Compared where the filter no longer reaches back to before the place it was switched on at.)
		for (size_t i = 0; i < heard.size(); ++i) ASSERT_NEAR(heard[i], middle[i], 1e-7) << i;
		EXPECT_EQ(streams[2].heard, part(track.audio, 2 * quarter));
	}
}

TEST(Player, MixesStereoToMonoOnlyWhenAsked) {
	const auto stereo = stereo_track("mono.wav", 0.25, 490);
	Rig unchanged;
	unchanged.run({stereo});
	EXPECT_EQ(unchanged.heard(), stereo.audio);

	MixLevels levels;
	levels.mono = true;
	Rig rig;
	rig.player.set_downmix_levels(levels);
	rig.run({stereo});
	const auto source = as_doubles(stereo.audio);
	const auto heard = as_floats(rig.heard());
	ASSERT_EQ(heard.size(), source.size());
	ASSERT_FALSE(rig.now_playing.empty());
	const auto& now = rig.now_playing.front();
	EXPECT_FALSE(now.exact);
	ASSERT_FALSE(now.stage_kinds.empty());
	EXPECT_EQ(now.stage_kinds.front(), "mono");
	EXPECT_NE(now.output_path.find("stereo mixed to mono by Arietta"), std::string::npos);
	for (size_t i = 0; i < heard.size(); i += 2) {
		ASSERT_FLOAT_EQ(heard[i], (source[i] + source[i + 1]) / 2);
		ASSERT_EQ(heard[i], heard[i + 1]);
	}

	Rig dsd;
	dsd.player.set_downmix_levels(levels);
	dsd.run({dsd_track("mono.dff", 30, 491)});
	const auto streams = dsd.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams.front().format.kind, SampleKind::PCM);
	ASSERT_FALSE(dsd.notices.empty());
	EXPECT_NE(dsd.notices.front().find("the mono mix"), std::string::npos) << dsd.notices.front();
	ASSERT_FALSE(dsd.now_playing.empty());
	EXPECT_NE(dsd.now_playing.front().output_path.find("stereo mixed to mono"), std::string::npos);
}

TEST(Player, GivesHeadphonesCrossfeed) {
	const CrossfeedSetting medium = crossfeed_preset("medium");
	const std::vector<Track> q = {stereo_track("xf0.wav", 0.5, 300), stereo_track("xf1.wav", 0.5, 301)};
	{
		Rig rig;
		rig.player.set_crossfeed(medium);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		std::vector<double> work = as_doubles(q[0].audio + q[1].audio);
		Crossfeed feed(medium, kRate);
		feed.process(work.data(), work.size() / 2);
		EXPECT_EQ(as_floats(streams[0].heard), std::vector<float>(work.begin(), work.end()));
		EXPECT_NE(rig.now_playing[0].output_path.find("crossfeed by Arietta (medium: 700 Hz, 6.0 dB; played 0."), std::string::npos) << rig.now_playing[0].output_path;
	}
	{
		// One channel has no left and right: played as it is, and nothing claims otherwise.
		const Track mono = wav_track("xf-mono.wav", 0.5, 302);
		Rig rig;
		rig.player.set_crossfeed(medium);
		rig.run({mono});
		EXPECT_EQ(rig.heard(), mono.audio);
		EXPECT_EQ(rig.now_playing[0].output_path.find("crossfeed"), std::string::npos);
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		// With the equaliser: both, and both are said. DSD is converted for them, which is said too.
		const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Phones"));
		const Track dsd = dsd_track("xf.dff", 30, 303);
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.player.set_crossfeed(medium);
		rig.run({dsd, q[0]});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::PCM);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the equaliser and the crossfeed are on and work on PCM only: converting DSD to PCM meanwhile"), std::string::npos) << rig.notices[0];
		const std::string& path = rig.now_playing[1].output_path;
		EXPECT_LT(path.find("equalised by Arietta"), path.find("crossfeed by Arietta")) << path;
		std::vector<double> work = as_doubles(q[0].audio);
		Equaliser eq(*profile, kRate, 2);
		eq.process(work.data(), work.size() / 2);   // handed on to the crossfeed as doubles
		Crossfeed feed(medium, kRate);
		feed.process(work.data(), work.size() / 2);
		EXPECT_EQ(as_floats(streams[1].heard), std::vector<float>(work.begin(), work.end()));
	}
	{
		// Where native DSD is demanded, DSD goes past it, and that is said.
		const Track dsd = dsd_track("xf2.dff", 30, 304);
		Rig rig;
		rig.player.set_dsd_mode(Player::DsdMode::Native);
		rig.player.set_crossfeed(medium);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(rig.heard(), dsd.audio);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the crossfeed does not reach DSD that goes out as DSD"), std::string::npos) << rig.notices[0];
	}
	{
		// Switched off again: the stream that follows is the file's own samples.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_crossfeed(medium);
		rig.start(std::vector<Track>{q[0]});
		ASSERT_TRUE(rig.queued(2000 * 8));
		rig.out->play(2000 * 8);
		rig.player.set_crossfeed(CrossfeedSetting{});
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		rig.play_to_the_end();
		EXPECT_EQ(rig.out->snapshot()[1].format.pcm, PcmFormat::S16);
		EXPECT_EQ(rig.out->snapshot()[1].heard, part(q[0].audio, 2000 * 4));
	}
}

// Another speed: the place in the track goes on in the track's own seconds, the next track is
// announced when its first sample is heard, a seek lands where it should, and switched off in
// mid-track the file's own samples go on from the place heard.
TEST(Player, PlaysAtAnotherSpeed) {
	if (!speed_available()) GTEST_SKIP() << "this build has no Rubber Band";
	SpeedSetting twice;
	twice.speed = 2.0;
	const std::vector<Track> q = {wav_track("sp0.wav", 1.0, 320), wav_track("sp1.wav", 0.5, 321)};
	{
		Rig rig;
		rig.player.set_speed(twice);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);                                    // one stream for both
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		EXPECT_EQ(streams[0].heard.size(), (kRate + kRate / 2) / 2 * 4);   // half as long, to the frame
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1}));
		EXPECT_NE(rig.now_playing[0].output_path.find("played at 2 times its speed, at its own pitch (Rubber Band)"), std::string::npos) << rig.now_playing[0].output_path;
		EXPECT_NEAR(rig.now_playing[1].duration, 0.5, 1e-6);
		ASSERT_EQ(rig.lefts.size(), 2u);
		EXPECT_NEAR(rig.lefts[0].position, 1.0, 1e-9);                    // left at its end, in its own seconds
		EXPECT_TRUE(rig.lefts[0].ended);
		EXPECT_NEAR(rig.lefts[1].position, 0.5, 1e-9);
		EXPECT_TRUE(rig.errors.empty());
		EXPECT_TRUE(rig.notices.empty());
	}
	{
		Rig rig;
		rig.out->manual = true;
		rig.player.set_speed(twice);
		rig.start(q);
		const size_t boundary = kRate / 2 * 4;                             // the first track as float samples, at twice its speed
		ASSERT_TRUE(rig.written(boundary + 2000));
		rig.out->play(boundary / 2);                                       // a quarter of a second of the stream ...
		ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.last_progress().position - 0.5) < 0.01; })) << rig.last_progress().position;   // ... half a second of the track
		rig.out->play(boundary / 2 - 40);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0}));
		rig.out->play(80);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
		rig.play_to_the_end();
	}
	{
		// A seek to 0.5 s: what is heard from there is the rest of the track at twice its speed.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_speed(twice);
		rig.start({q[0]});
		ASSERT_TRUE(rig.queued(2000));
		rig.out->play(800);
		rig.player.seek_to(0.5);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->discard_count() == 1; }));
		ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.last_progress().position - 0.5) < 0.01; })) << rig.last_progress().position;
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard().size(), 800 + kRate / 2 / 2 * 4);
	}
	{
		// Switched off in the middle: from the place heard on, the file's own samples.
		Rig rig;
		rig.out->manual = true;
		rig.player.set_speed(twice);
		rig.start({q[0]});
		ASSERT_TRUE(rig.queued(4000));
		rig.out->play(4000);                                               // 1000 frames of the stream: 2000 of the track
		ASSERT_TRUE(Rig::wait_for([&] { return std::fabs(rig.last_progress().position - 0.25) < 0.01; })) << rig.last_progress().position;
		rig.player.set_speed(SpeedSetting{});
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[1].format.pcm, PcmFormat::S16);
		EXPECT_EQ(streams[1].heard, part(q[0].audio, 2000 * 2));
	}
	{
		// Another pitch alone: as long as it was, and the place goes on at the ordinary pace.
		SpeedSetting higher;
		higher.semitones = 3;
		Rig rig;
		rig.player.set_speed(higher);
		rig.run({q[0]});
		EXPECT_EQ(rig.heard().size(), (size_t)kRate * 4);
		ASSERT_EQ(rig.lefts.size(), 1u);
		EXPECT_NEAR(rig.lefts[0].position, 1.0, 1e-9);
		EXPECT_NE(rig.now_playing[0].output_path.find("3 semitones higher, at its own speed"), std::string::npos) << rig.now_playing[0].output_path;
	}
	{
		// DSD is converted for it, and that is said.
		const Track dsd = dsd_track("sp.dff", 30, 322);
		Rig rig;
		rig.player.set_speed(twice);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the change of speed is on and works on PCM only: converting DSD to PCM meanwhile"), std::string::npos) << rig.notices[0];
	}
}

// An entry heard to the end of its stream, with the next one in a stream of another format, is
// left at its end: the byte counts of two streams have nothing to do with each other (it was
// said to be left at 0 until 2026-12-09).
TEST(Player, AnEntryLeftAtTheEndOfItsStream) {
	const std::vector<Track> q = {wav_track("ls0.wav", 0.5, 340), wav_track("ls1.wav", 1.0, 341, 48000), wav_track("ls2.wav", 0.5, 342)};
	Rig rig;
	rig.run(q);
	ASSERT_EQ(rig.out->snapshot().size(), 3u);
	ASSERT_EQ(rig.lefts.size(), 3u);
	EXPECT_NEAR(rig.lefts[0].position, 0.5, 1e-9);
	EXPECT_NEAR(rig.lefts[1].position, 1.0, 1e-9);
	EXPECT_NEAR(rig.lefts[2].position, 0.5, 1e-9);
	for (const auto& left : rig.lefts) EXPECT_TRUE(left.ended);
}

// Talk has a speed of its own: an audiobook at twice its speed between music at its own, each in
// a stream of its own, and a change of the music's speed leaves the book as it plays.
TEST(Player, TalkHasASpeedOfItsOwn) {
	if (!speed_available()) GTEST_SKIP() << "this build has no Rubber Band";
	SpeedSetting twice;
	twice.speed = 2.0;
	const std::vector<Track> q = {wav_track("tk0.wav", 0.5, 330), wav_track("tk1.m4b", 1.0, 331), wav_track("tk2.wav", 0.5, 332)};
	{
		Rig rig;
		rig.player.set_speed(twice, true);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[0].heard, q[0].audio);
		EXPECT_EQ(streams[1].format.pcm, PcmFormat::F32);
		EXPECT_EQ(streams[1].heard.size(), (size_t)kRate / 2 * 4);
		EXPECT_EQ(streams[2].heard, q[2].audio);
		ASSERT_EQ(rig.now_playing.size(), 3u);
		EXPECT_FALSE(rig.now_playing[0].talk);
		EXPECT_TRUE(rig.now_playing[1].talk);
		ASSERT_EQ(rig.lefts.size(), 3u);
		EXPECT_NEAR(rig.lefts[1].position, 1.0, 1e-9);
		EXPECT_TRUE(rig.errors.empty());
	}
	{
		Rig rig;
		rig.out->manual = true;
		rig.player.set_speed(twice, true);
		rig.start({q[1]});
		ASSERT_TRUE(rig.queued(2000));
		rig.out->play(1000);
		SpeedSetting faster;
		faster.speed = 1.25;
		rig.player.set_speed(faster);                                      // the music's: not the book's
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		EXPECT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->discard_count(), 0);
		SpeedSetting slower;
		slower.speed = 1.5;
		rig.player.set_speed(slower, true);                                // the book's: on from where it is
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		rig.play_to_the_end();
		EXPECT_NEAR(rig.lefts.back().position, 1.0, 1e-9);
	}
}

// The way to the device is also told in its parts, for a window that draws it step by step.
TEST(Player, TellsTheWayStageByStage) {
	const Track track = stereo_track("way.wav", 0.5, 310);
	{
		// Nothing switched on: no stage, and the whole line is what the output says.
		Rig rig;
		rig.run({track});
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
		EXPECT_EQ(rig.now_playing[0].device_path, "test output");
		EXPECT_EQ(rig.now_playing[0].output_path, "test output");
	}
	{
		// Levelled, equalised and with crossfeed: a part for each, in the order they work in, and
		// the line is the parts put together.
		const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Phones"));
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.player.set_crossfeed(crossfeed_preset("light"));
		rig.player.set_level(LevelMode::Track);
		std::vector<QueueEntry> entries = Rig::entries({track});
		entries[0].loudness = loudness(-6.0, -6.0);
		rig.start(entries);
		rig.thread.join();
		ASSERT_EQ(rig.now_playing.size(), 1u);
		const NowPlaying& np = rig.now_playing[0];
		ASSERT_EQ(np.stages.size(), 3u);
		EXPECT_EQ(np.stages[0], "6.0 dB lower by Arietta (the track's loudness)");
		EXPECT_EQ(np.stages[1], "equalised by Arietta (\"Phones\", 1 filter)");
		EXPECT_EQ(np.stages[2].rfind("crossfeed by Arietta (light: 650 Hz, 9.5 dB; played 0.", 0), 0u) << np.stages[2];
		EXPECT_EQ(np.device_path, "test output");
		EXPECT_EQ(np.output_path, np.stages[0] + "; " + np.stages[1] + "; " + np.stages[2] + "; test output");
	}
	{
		// DSD converted here: that is the first part.
		const Track dsd = dsd_track("way.dff", 30, 311);
		Rig rig;
		rig.player.set_dsd_mode(Player::DsdMode::Pcm);
		rig.run({dsd});
		ASSERT_EQ(rig.now_playing.size(), 1u);
		ASSERT_EQ(rig.now_playing[0].stages.size(), 1u);
		EXPECT_EQ(rig.now_playing[0].stages[0].rfind("DSD64 converted to ", 0), 0u) << rig.now_playing[0].stages[0];
	}
}

// Everything as DSD: PCM is made into DSD on its way out; DSD that nothing is done to stays what
// it is; DSD that had to become PCM is made into DSD again; and where that cannot be, PCM plays.
namespace {

// What a stream of PCM comes out as: the converter of the engine, run by the test.
Bytes as_dsd(const std::vector<double>& samples, uint32_t channels, uint32_t rate, uint32_t dsd_rate = 2822400) {
	PcmToDsd converter(channels, rate, dsd_rate);
	Bytes out;
	converter.process(samples.data(), samples.size() / channels, out);
	converter.finish(out);
	return out;
}

}  // namespace

// The level of DSD as Arietta's converter hears it, in dB (RMS over all but the first and last tenth).
double dsd_level_db(const Bytes& dsd, unsigned channels) {
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.rate = 2822400;
	f.channels = channels;
	f.bits = 1;
	std::unique_ptr<Processor> to_pcm = make_dsd_to_pcm(f);
	std::vector<uint8_t> pcm;
	to_pcm->process(dsd.data(), dsd.size(), pcm);
	to_pcm->finish(pcm);
	std::vector<double> d;
	const size_t n = pcm_to_doubles(to_pcm->output_format(), pcm.data(), pcm.size(), d);
	double sum = 0;
	size_t count = 0;
	for (size_t i = n / 10; i < n - n / 10; ++i, ++count) sum += d[i] * d[i];
	return 10 * std::log10(sum / std::max<size_t>(1, count));
}

// A file that opens and holds nothing (cut off behind its header) is passed over as one that does not open:
// repeated, it was tried again for ever without a pause.
TEST(Player, AFileWithNothingInItIsNotTriedForEver) {
	const std::string empty = test_files::write_file("nothing.dff", test_files::dsdiff_plain(2, {}));
	std::vector<uint8_t> cut = test_files::dsf(2, std::vector<uint8_t>(4 * 4096, 0x69));
	cut.resize(92);
	const std::string dsf = test_files::write_file("cut.dsf", cut);
	for (const std::string& file : {empty, dsf})
		for (const Player::Repeat repeat : {Player::Repeat::Off, Player::Repeat::All, Player::Repeat::One}) {
			Rig rig;
			rig.player.set_repeat(repeat);
			rig.player.set_stay(true);
			rig.start(std::vector<QueueEntry>{{TrackRef{file}, 10}});
			EXPECT_TRUE(Rig::wait_for([&] { return rig.idles.load() > 0; })) << file << " repeated " << (int)repeat;
			std::lock_guard lock(rig.mutex);
			EXPECT_LE(rig.errors.size(), 2u) << file << " repeated " << (int)repeat;
		}
	// Beside one that plays, that one is repeated and the other passed over each time.
	const Track good = dsd_track("good.dff", 4, 17);
	Rig rig;
	rig.player.set_repeat(Player::Repeat::All);
	rig.start(std::vector<QueueEntry>{{TrackRef{empty}, 10}, {good.ref, 20}});
	EXPECT_TRUE(Rig::wait_for([&] {
		const std::vector<uint64_t> order = rig.id_order();
		return std::count(order.begin(), order.end(), 20u) >= 3;
	}));
}

// "DSD stays DSD" switched on while everything goes out as DSD, but as PCM just now because the volume is
// down: the DAC is to stay in DSD from then on.
TEST(Player, DsdStaysSwitchedOnWhileTheVolumeIsDown) {
	const Track pcm = stereo_track("tsv.wav", 3, 91, 44100);
	Rig rig;
	rig.out->manual = true;
	rig.player.set_dsd_output(2822400, 7);
	rig.player.set_volume_db(-6);
	rig.start(std::vector<Track>{pcm});
	ASSERT_TRUE(rig.queued(20000));
	ASSERT_EQ(rig.out->snapshot().back().format.kind, SampleKind::PCM);
	rig.out->play(20000);
	rig.player.set_dsd_stays(true);
	EXPECT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
	EXPECT_EQ(rig.out->snapshot().back().format.kind, SampleKind::DSD);
	ASSERT_TRUE(rig.queued(20000));
	rig.out->play(20000);
	rig.player.set_dsd_stays(false);
	EXPECT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
	EXPECT_EQ(rig.out->snapshot().back().format.kind, SampleKind::PCM);
}

TEST(Player, DsdStaysDsdWhereItWouldBecomePcm) {
	const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Phones"));
	{
		// Through an equaliser: PCM for that, and DSD at its own rate again behind it; said.
		const Track dsd = dsd_track("ts0.dff", 30, 331);
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.player.set_dsd_stays(true);
		rig.run({dsd});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(streams[0].format.rate, 2822400u);
		EXPECT_EQ(streams[0].heard.size(), dsd.audio.size());     // as long as the file, to the byte
		EXPECT_NE(streams[0].heard, dsd.audio);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the equaliser is on: the DSD is converted to PCM for that and made into DSD64 again"), std::string::npos) << rig.notices[0];
		const auto& stages = rig.now_playing[0].stages;
		ASSERT_EQ(stages.size(), 3u);
		EXPECT_EQ(stages[1].rfind("equalised by Arietta", 0), 0u) << stages[1];
		EXPECT_EQ(stages[2].rfind("176.4 kHz PCM made into DSD64 by Arietta", 0), 0u) << stages[2];
		EXPECT_FALSE(rig.now_playing[0].exact);
	}
	{
		// Not asked for: PCM, as before.
		const Track dsd = dsd_track("ts1.dff", 30, 332);
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
	}
	{
		// Nothing done to it: bit for bit, whatever is asked.
		const Track dsd = dsd_track("ts2.dff", 30, 333);
		Rig rig;
		rig.player.set_dsd_stays(true);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].heard, dsd.audio);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
	}
	{
		// The volume: DSD made anew, its volume before the modulator; a change below full goes on in
		// the same stream (the stage reads it as it plays), full volume is the file's own DSD again.
		const Track dsd = dsd_track("ts3.dff", 300, 334);
		Rig rig;
		rig.out->manual = true;
		rig.player.set_dsd_stays(true);
		rig.start(std::vector<Track>{dsd});
		ASSERT_TRUE(rig.queued(20000));
		rig.out->play(20000);
		rig.player.set_volume_db(-6);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		EXPECT_EQ(rig.out->snapshot()[1].format.kind, SampleKind::DSD);
		EXPECT_EQ(rig.out->snapshot()[1].format.rate, 2822400u);
		ASSERT_TRUE(rig.queued(20000));
		rig.out->play(20000);
		// The stream opened anew is announced with its way, the volume in it; a later change of the
		// volume changes the way's words.
		const auto path_says = [&](const std::string& words) {
			std::lock_guard lock(rig.mutex);
			for (const auto& p : rig.paths)
				if (p.find(words) != std::string::npos) return true;
			for (const auto& np : rig.now_playing)
				if (np.output_path.find(words) != std::string::npos) return true;
			return false;
		};
		ASSERT_TRUE(Rig::wait_for([&] { return path_says("the volume at -6.0 dB by Arietta, before the DSD is made anew"); }));
		rig.player.set_volume_db(-12);
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(2000);
			return path_says("the volume at -12.0 dB");
		}));
		EXPECT_EQ(rig.out->snapshot().size(), 2u);
		rig.player.set_volume_db(0);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		EXPECT_EQ(rig.out->snapshot()[2].format.kind, SampleKind::DSD);
		rig.play_to_the_end();
		bool said = false;
		for (const auto& n : rig.notices) said = said || n.find("the volume is turned down, which DSD as DSD cannot follow: the DSD is converted to PCM for that and made into DSD64 again") != std::string::npos;
		EXPECT_TRUE(said);
		EXPECT_TRUE(rig.errors.empty());
	}
	{
		// Made anew, DSD is as loud as it was, whatever level its conversion to PCM had: 6 dB down
		// is 6 dB below the file's own DSD (it was 12 until the level the conversion leaves out was
		// brought back), also with the conversion at +6 dB or levelling's 0 dB.
		std::vector<double> tone((size_t)kRate * 3 * 2);
		for (size_t i = 0; i < tone.size() / 2; ++i) tone[2 * i] = tone[2 * i + 1] = 0.4 * std::sin(2 * M_PI * 500.0 * (double)i / kRate);
		const Bytes bits = as_dsd(tone, 2, kRate);
		const Track dsd{{test_files::write_file("ts4.dff", test_files::dsdiff_plain(2, bits))}, bits};
		const double own = dsd_level_db(bits, 2);
		for (const double conversion_db : {0.0, kDsdReferenceGainDb}) {
			Rig rig;
			rig.player.set_dsd_stays(true);
			rig.player.set_dsd_to_pcm({DsdFilter::Standard, conversion_db});
			rig.player.set_volume_db(-6);
			rig.run({dsd});
			ASSERT_EQ(rig.out->snapshot().size(), 1u);
			ASSERT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
			EXPECT_NEAR(dsd_level_db(rig.out->snapshot()[0].heard, 2) - own, -6.0, 0.1) << "converted at " << conversion_db << " dB";
		}
		// "Everything as DSD" through an equaliser that does nothing: as loud as the file's own.
		const auto flat = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1000 Hz Gain 0 dB Q 1.0\nFilter 2: ON PK Fc 3000 Hz Gain -0.01 dB Q 1.0\n", "Flat"));
		Rig rig;
		rig.player.set_equaliser(flat);
		rig.player.set_dsd_output(2822400);
		rig.run({dsd});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		ASSERT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		EXPECT_NEAR(dsd_level_db(rig.out->snapshot()[0].heard, 2) - own, 0.0, 0.1);
	}
}

TEST(Player, DsdIsLoweredByTheDevicesOwnVolumeWhereTheOutputSaysItCan) {
	const Track dsd = dsd_track("tv0.dff", 300, 336);
	const auto gain = [](Rig& rig) {
		std::lock_guard lock(rig.out->mutex);
		return rig.out->gain;
	};
	{
		// The volume down from the start: DSD goes out as it is, and the output lowers it.
		Rig rig;
		rig.out->dsd_volume = rig.out->caps.dsd_volume = true;
		rig.player.set_volume_db(-6);
		rig.run({dsd});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(streams[0].heard, dsd.audio);
		EXPECT_NEAR(gain(rig), 0.501, 0.001);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
	}
	{
		// Turned down and up again while it plays: the same stream, every bit.
		Rig rig;
		rig.out->manual = true;
		rig.out->dsd_volume = rig.out->caps.dsd_volume = true;
		rig.start(std::vector<Track>{dsd});
		ASSERT_TRUE(rig.queued(20000));
		rig.out->play(20000);
		rig.player.set_volume_db(-12);
		ASSERT_TRUE(Rig::wait_for([&] { return std::abs(gain(rig) - 0.251) < 0.001; }));
		rig.player.set_volume_db(0);
		ASSERT_TRUE(Rig::wait_for([&] { return gain(rig) == 1.0; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].heard, dsd.audio);
	}
	{
		// Said it could, and cannot now (its control gone): PCM while the volume is down, and said.
		Rig rig;
		rig.out->dsd_volume = rig.out->caps.dsd_volume = rig.out->dsd_gain_fails = true;
		rig.player.set_volume_db(-6);
		rig.run({dsd});
		const auto streams = rig.out->snapshot();
		ASSERT_FALSE(streams.empty());
		EXPECT_EQ(streams.back().format.kind, SampleKind::PCM);
		bool said = false;
		for (const auto& n : rig.notices) said = said || n.find("the device's own volume cannot follow it now: converting DSD to PCM meanwhile") != std::string::npos;
		EXPECT_TRUE(said);
	}
}

TEST(Player, PlaysEverythingAsDsd) {
	const std::vector<Track> q = {stereo_track("td0.wav", 0.4, 320), stereo_track("td1.wav", 0.3, 321)};
	// At 8 kHz, ten frames of PCM are 441 bytes of DSD64 for each channel.
	const auto dsd_bytes = [](size_t frames) { return frames / 10 * 882; };
	{
		// Two tracks in one stream of DSD64: the converter runs on across the change, as the music does.
		Rig rig;
		rig.player.set_dsd_output(2822400);
		rig.run(q);
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(streams[0].format.rate, 2822400u);
		EXPECT_EQ(streams[0].format.channels, 2u);
		EXPECT_EQ(streams[0].heard, as_dsd(as_doubles(q[0].audio + q[1].audio), 2, kRate));
		ASSERT_EQ(rig.now_playing.size(), 2u);
		ASSERT_EQ(rig.now_playing[0].stages.size(), 1u);
		EXPECT_EQ(rig.now_playing[0].stages[0].rfind("8.0 kHz PCM made into DSD64 by Arietta (full scale at the DSD reference level", 0), 0u) << rig.now_playing[0].stages[0];
		// (The test's tracks are noise at full scale, far louder between its samples than DSD can
		// carry: that is rounded off and said, and the modulator is never driven too hard by it.)
		for (const auto& n : rig.notices) {
			EXPECT_NE(n.find("louder than DSD can carry and were rounded off"), std::string::npos) << n;
			EXPECT_EQ(n.find("driven too hard"), std::string::npos) << n;
		}
		EXPECT_TRUE(rig.errors.empty());
	}
	{
		// The second track is announced when its first bit is heard (the filters hold some of the first back).
		Rig rig;
		rig.out->manual = true;
		rig.player.set_dsd_output(2822400);
		rig.start(q);
		const size_t boundary = dsd_bytes(q[0].audio.size() / 4);
		ASSERT_TRUE(rig.written(boundary + 20000));
		rig.out->play(boundary - 2000);
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0}));
		rig.out->play(4000);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.track_order().size() == 2; }));
		rig.play_to_the_end();
		EXPECT_EQ(rig.heard(), as_dsd(as_doubles(q[0].audio + q[1].audio), 2, kRate));
	}
	{
		// Another rate, another order of the modulator.
		Rig rig;
		rig.player.set_dsd_output(5644800, 5);
		rig.run({q[1]});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.rate, 5644800u);
		EXPECT_NE(rig.now_playing[0].stages[0].find("made into DSD128 by Arietta"), std::string::npos);
		EXPECT_NE(rig.now_playing[0].stages[0].find("a modulator of order 5"), std::string::npos);
		EXPECT_EQ(rig.heard().size(), dsd_bytes(q[1].audio.size() / 4) * 2);
	}
	{
		// DSD512: eight times DSD64, with the plain modulator (looking ahead would take more than a
		// core for each channel there).
		Rig rig;
		rig.player.set_dsd_output(22579200);
		rig.run({q[1]});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.rate, 22579200u);
		EXPECT_NE(rig.now_playing[0].stages[0].find("made into DSD512 by Arietta"), std::string::npos) << rig.now_playing[0].stages[0];
		EXPECT_NE(rig.now_playing[0].stages[0].find("a modulator of order 7 that keeps its noise out of the band below 50 kHz"), std::string::npos) << rig.now_playing[0].stages[0];
		EXPECT_EQ(rig.heard().size(), dsd_bytes(q[1].audio.size() / 4) * 8);
		EXPECT_EQ(rig.heard(), as_dsd(as_doubles(q[1].audio), 2, kRate, 22579200));
	}
	{
		// An output that takes DSD only up to DSD256 is not given DSD512: PCM, and that is said.
		Rig rig;
		rig.out->caps.dsd_rates = {2822400, 5644800, 11289600};
		rig.out->refuse_dsd_above = 11289600;
		rig.player.set_dsd_output(22579200);
		rig.run({q[1]});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		bool said = false;
		for (const auto& n : rig.notices) said = said || n.find("this output does not take DSD512 now") != std::string::npos;
		EXPECT_TRUE(said);
	}
	{
		// DSD that nothing is done to goes out as it is, bit for bit, whatever rate was asked for.
		const Track dsd = dsd_track("td.dff", 30, 322);
		Rig rig;
		rig.player.set_dsd_output(5644800);
		rig.run({dsd, q[0]});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.rate, 2822400u);
		EXPECT_EQ(streams[0].heard, dsd.audio);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
		EXPECT_EQ(streams[1].format.rate, 5644800u);              // and the PCM behind it is made into what was asked for
	}
	{
		// DSD through an equaliser: PCM for that, and DSD again behind it. Said in a notice and in the path.
		const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1500 Hz Gain -4 dB Q 1.5\n", "Phones"));
		const Track dsd = dsd_track("td2.dff", 30, 323);
		Rig rig;
		rig.player.set_equaliser(profile);
		rig.player.set_dsd_output(2822400);
		rig.run({dsd});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.kind, SampleKind::DSD);
		EXPECT_EQ(streams[0].format.rate, 2822400u);
		EXPECT_EQ(streams[0].heard.size(), dsd.audio.size());     // as long as the file, to the byte
		EXPECT_NE(streams[0].heard, dsd.audio);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("the equaliser is on: the DSD is converted to PCM for that and made into DSD64 again"), std::string::npos) << rig.notices[0];
		const auto& stages = rig.now_playing[0].stages;
		ASSERT_EQ(stages.size(), 3u);
		EXPECT_EQ(stages[0].rfind("DSD64 converted to 176.4 kHz PCM by Arietta", 0), 0u) << stages[0];
		EXPECT_EQ(stages[1].rfind("equalised by Arietta", 0), 0u) << stages[1];
		EXPECT_EQ(stages[2].rfind("176.4 kHz PCM made into DSD64 by Arietta", 0), 0u) << stages[2];
	}
	{
		// An output that takes no DSD: PCM as it is, and that is said.
		Rig rig;
		rig.out->refuse_dsd = true;
		rig.player.set_dsd_output(2822400);
		rig.run({q[0]});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(rig.heard(), q[0].audio);
		ASSERT_EQ(rig.notices.size(), 1u);
		EXPECT_NE(rig.notices[0].find("this output does not take DSD64 now (the test output takes no DSD): playing PCM instead"), std::string::npos) << rig.notices[0];
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
	}
	{
		// "Always convert DSD to PCM" and "everything as DSD" at once: the first is the plainer wish.
		Rig rig;
		rig.player.set_dsd_mode(Player::DsdMode::Pcm);
		rig.player.set_dsd_output(2822400);
		rig.run({q[0]});
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::PCM);
		EXPECT_EQ(rig.heard(), q[0].audio);
	}
	{
		// The volume turned down: DSD cannot follow, so PCM plays meanwhile; at full volume it is DSD again.
		const Track track = stereo_track("td3.wav", 3.0, 324);
		Rig rig;
		rig.out->manual = true;
		rig.player.set_dsd_output(2822400);
		rig.start(std::vector<Track>{track});
		ASSERT_TRUE(rig.queued(dsd_bytes(4000)));
		rig.out->play(dsd_bytes(4000));
		rig.player.set_volume_db(-6);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		EXPECT_EQ(rig.out->snapshot()[1].format.kind, SampleKind::PCM);
		ASSERT_TRUE(rig.queued(4000 * 4));
		rig.out->play(4000 * 4);
		rig.player.set_volume_db(0);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		EXPECT_EQ(rig.out->snapshot()[2].format.kind, SampleKind::DSD);
		// Switched off while it plays: PCM from there on, the file's own samples.
		ASSERT_TRUE(rig.queued(dsd_bytes(4000)));
		rig.out->play(dsd_bytes(4000));
		rig.player.set_dsd_output(0);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 4; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		EXPECT_EQ(streams[0].heard.size(), dsd_bytes(4000));
		EXPECT_EQ(streams[1].heard, part(track.audio, 4000 * 4, 8000 * 4));
		EXPECT_EQ(streams[3].format.pcm, PcmFormat::S16);
		EXPECT_EQ(streams[3].heard, part(track.audio, 12000 * 4));
		bool said = false;
		for (const auto& n : rig.notices) said = said || n.find("the volume is turned down, which DSD cannot follow: playing PCM meanwhile") != std::string::npos;
		EXPECT_TRUE(said);
	}
}

// Upsampling, and the choice of the filter that does it.
// A rate whose ratio to the device's one table of the filter cannot hold (22254 Hz, old
// Macintosh sounds, to 192 kHz) is resampled by Arietta all the same, in two steps. It used to be
// opened at its own rate, which a direct device refuses: the entry did not play at all.
TEST(Player, AnOddRateIsResampledToTheOneTheDeviceTakes) {
	const Track track = wav_track("odd.wav", 0.5, 71, 22254);
	Rig rig;
	rig.out->caps.rates = {192000};
	rig.run({track});
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.rate, 192000u);
	Resampler r(1, 22254, 192000);
	ASSERT_TRUE(r.valid());
	std::vector<float> out;
	const std::vector<double> in = as_doubles(track.audio);
	r.process(in.data(), in.size(), out);
	r.finish(out);
	EXPECT_EQ(out.size(), 96000u);
	EXPECT_EQ(as_floats(streams[0].heard), out);
	ASSERT_FALSE(rig.now_playing.empty());
	ASSERT_EQ(rig.now_playing[0].stages.size(), 1u);
	EXPECT_EQ(rig.now_playing[0].stages[0], "22.3 kHz resampled to 192.0 kHz by Arietta (flat to 10.1 kHz, nothing above 11.1 kHz)");
}

// The last 128 samples are a quarter-rate tone with its crests between samples.
// The level, EQ at the tone's frequency and symmetric FIR have known gains.
// With no measured true peak, the resampled crests can still exceed full scale.
TEST(Player, PeaksInTheLastSamplesOfTheFilterChain) {
	Bytes audio(kRate, 0);
	for (size_t i = 0; i < 128; ++i) {
		const int16_t v = (i / 2) % 2 ? -32767 : 32767;
		audio.push_back((uint8_t)v);
		audio.push_back((uint8_t)(v >> 8));
	}
	const Track track{{test_files::write_file("last-crests.wav", test_files::wav(1, kRate, 16, audio))}, audio};
	Rig rig;
	rig.out->caps.rates = {48000};
	rig.player.set_level(LevelMode::Track);
	rig.player.set_equaliser(std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 2000 Hz Gain -0.5 dB Q 0.7\n", "Crests")));
	rig.player.set_correction(correction_from("crests-fir.wav", kRate, {{0.03125, 0.9375, 0.03125}}));
	auto entries = Rig::entries({track});
	entries[0].loudness = loudness(-1, -1, "", 0);
	rig.start(entries);
	rig.thread.join();
	ASSERT_TRUE(rig.errors.empty()) << rig.errors.front();
	const auto heard = as_floats(rig.heard());
	ASSERT_EQ(heard.size(), (kRate / 2 + 128) * 6);
	// At a quarter of the input rate the two side taps cancel. Stay away from both edges.
	const double crest = (32767.0 / 32768) * std::sqrt(2.0) * std::pow(10.0, -1.5 / 20) * 0.9375;
	EXPECT_NEAR(*std::max_element(heard.end() - 72 * 6, heard.end() - 56 * 6), crest, 0.001);
	const auto over = std::count_if(heard.begin(), heard.end(), [](float v) { return std::abs(v) > 1; });
	ASSERT_GT(over, 0);
	const auto message = ": " + std::to_string(over) + " sample(s) went above full scale after resampling";
	EXPECT_EQ(std::count_if(rig.notices.begin(), rig.notices.end(), [&](const auto& n) { return n.find(message) != std::string::npos; }), 1)
	    << message << " in " << testing::PrintToString(rig.notices);
}

// Where Arietta changes the rate, the peaks between a loud master's samples become samples, above
// full scale, which the device cuts off. A track whose peak is known (the meter's true peak) is
// lowered by as much as that lies above full scale; one whose peak is not known is left as it is
// (and its samples over full scale are counted and said); a quiet one is not touched. All in one
// stream, so an album stays without gaps; and where the rate is not changed, nothing is done.
TEST(Player, RoomForThePeaksBetweenTheSamplesWhereTheRateIsChanged) {
	// Full scale in a pattern of + + - -: a tone at a quarter of the rate whose crests lie between
	// the samples, 3.01 dB above full scale.
	const auto crests = [](const std::string& name) {
		Bytes audio;
		for (size_t i = 0; i < kRate / 2; ++i) {
			const int16_t v = (i / 2) % 2 ? -32767 : 32767;
			audio.push_back((uint8_t)v);
			audio.push_back((uint8_t)(v >> 8));
		}
		return Track{{test_files::write_file(name, test_files::wav(1, kRate, 16, audio))}, audio};
	};
	const auto quiet_tone = [](const std::string& name) {
		Bytes audio;
		for (size_t i = 0; i < kRate / 2; ++i) {
			const auto v = (int16_t)std::lround(8000 * std::sin(2 * 3.14159265358979 * 440 * (double)i / kRate));
			audio.push_back((uint8_t)v);
			audio.push_back((uint8_t)(v >> 8));
		}
		return Track{{test_files::write_file(name, test_files::wav(1, kRate, 16, audio))}, audio};
	};
	const std::vector<Track> q = {crests("crest-known.wav"), quiet_tone("quiet.wav"), crests("crest-unknown.wav")};
	// Its peak as the library measures it (the ideal tone's is the square root of two; where it
	// begins out of silence it rings a little higher).
	LoudnessMeter meter(kRate, {Channel::Mono});
	{
		const std::vector<double> samples = as_doubles(q[0].audio);
		const std::vector<float> f(samples.begin(), samples.end());
		meter.add(f.data(), f.size());
	}
	ASSERT_GT(meter.true_peak(), 1.41);
	LoudnessValues known = loudness(-3.0, -3.0, "", meter.true_peak());
	const double lowered = 20 * std::log10(meter.true_peak()) + 0.1;
	LoudnessValues quiet = loudness(10.0, 10.0, "", 8000.0 / 32768);
	{
		Rig rig;
		rig.out->caps.rates = {48000};
		std::vector<QueueEntry> entries = Rig::entries(q);
		entries[0].loudness = known;
		entries[1].loudness = quiet;
		entries[0].loudness.album = "single";
		rig.start(entries);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		ASSERT_EQ(streams[0].format.rate, 48000u);
		const std::vector<float> heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), 3u * 24000u);
		// What the resampler alone makes of each, at its own level.
		const auto alone = [](const Bytes& audio) {
			Resampler r(1, kRate, 48000);
			std::vector<float> out;
			const std::vector<double> in = as_doubles(audio);
			r.process(in.data(), in.size(), out);
			r.finish(out);
			return out;
		};
		const auto loudest = [&](size_t from, size_t to) {
			float most = 0;
			for (size_t i = from; i < to; ++i) most = std::max(most, std::fabs(heard[i]));
			return most;
		};
		const auto rms = [](const float* v, size_t n) {
			double sum = 0;
			for (size_t i = 0; i < n; ++i) sum += (double)v[i] * v[i];
			return std::sqrt(sum / (double)n);
		};
		// The track whose peak is known never goes above full scale, and is 3.0 dB lower.
		EXPECT_LE(loudest(0, 24000), 1.0f + 1e-5f);
		const std::vector<float> first = alone(q[0].audio), second = alone(q[1].audio), third = alone(q[2].audio);
		EXPECT_GT(*std::max_element(first.begin(), first.end()), 1.3f);   // (so there was something to cut off)
		EXPECT_NEAR(20 * std::log10(rms(&heard[2400], 19200) / rms(&first[2400], 19200)), -lowered, 0.001);
		// The quiet one as the resampler alone makes it, away from the glide at its beginning.
		for (size_t i = 2400; i < 21600; ++i) ASSERT_NEAR(heard[24000 + i], second[i], 1e-6) << i;
		// The one whose peak is not known as it is: over full scale, cut off at the device.
		EXPECT_GT(loudest(48000 + 2400, 72000 - 2400), 1.3f);
		ASSERT_GE(rig.now_playing.size(), 3u);
		char said[160];
		std::snprintf(said, sizeof said, "%.1f dB lower by Arietta (room for the peaks between its samples, which its new rate brings out)", lowered);
		EXPECT_EQ(rig.now_playing[0].level, said);
		EXPECT_NE(rig.now_playing[0].output_path.find(said), std::string::npos) << rig.now_playing[0].output_path;
		EXPECT_EQ(rig.now_playing[1].level, "");
		EXPECT_EQ(rig.now_playing[2].level, "");
		EXPECT_EQ(rig.now_playing[1].output_path.find("lower by Arietta"), std::string::npos) << rig.now_playing[1].output_path;
	}
	{
		// The same quiet track twice, once beside the loud one and once on another album.
		Rig rig;
		rig.out->caps.rates = {48000};
		auto entries = Rig::entries({q[0], q[1], q[1]});
		known.album = quiet.album = "together";
		quiet.album_peak = known.album_peak;
		entries[0].loudness = known;
		entries[1].loudness = entries[2].loudness = quiet;
		entries[2].loudness.album = "alone";
		rig.start(entries);
		rig.thread.join();
		ASSERT_EQ(rig.now_playing.size(), 3u);
		EXPECT_NE(rig.now_playing[0].level.find("album's peaks"), std::string::npos);
		EXPECT_EQ(rig.now_playing[0].level, rig.now_playing[1].level);
		EXPECT_TRUE(rig.now_playing[2].level.empty());
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		const auto heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), 72000u);
		const double gain = std::pow(10.0, -lowered / 20);
		for (size_t i = 2400; i < 21600; ++i) ASSERT_NEAR(heard[24000 + i], gain * heard[48000 + i], 1e-6);
	}
	{
		// The rate as it is: nothing is done, every sample as it came.
		Rig rig;
		std::vector<QueueEntry> entries = Rig::entries({q[0]});
		entries[0].loudness = known;
		rig.start(entries);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.rate, kRate);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
		EXPECT_EQ(rig.now_playing[0].level, "");
	}
}

// A loud master in a lossy kind of file comes out of its decoder above full scale here and there,
// which the device cut off, unannounced, wherever nothing else was done to it (until 2026-12-24).
// Where its peak is known it is played that much lower, at its own rate too; where not, it is as it
// was, and what went over is counted and said. Lossless audio is left alone as ever.
TEST(Player, RoomForThePeaksOfALossyFile) {
	if (!can_encode(EncodeAs::Aac)) GTEST_SKIP() << "this FFmpeg encodes no AAC";
	// A master as they are made loud: noise of a second, cut off at full scale; and a quiet one.
	const auto file = [](const std::string& name, double loud, unsigned seed, Bytes* pcm = nullptr) {
		std::mt19937 random(seed);
		std::normal_distribution<double> noise(0.0, loud);
		Bytes audio;
		double low = 0;
		for (size_t i = 0; i < 44100 * 2; ++i) {
			low += 0.3 * (noise(random) - low);
			const auto v = (int16_t)std::lround(32767 * std::clamp(low, -1.0, 1.0));
			audio.push_back((uint8_t)v);
			audio.push_back((uint8_t)(v >> 8));
		}
		AudioFormat f;
		f.rate = 44100;
		f.channels = 2;
		f.pcm = PcmFormat::S16;
		f.bits = 16;
		const std::string path = (test_files::temp_dir() / name).generic_string();
		Encoder e(path, f, {EncodeAs::Aac});
		e.write(audio.data(), audio.size());
		e.finish();
		if (pcm) *pcm = audio;
		return path;
	};
	const auto decoded = [](const std::string& path) {
		const std::unique_ptr<Source> s = open_source({path});
		Bytes all(1 << 22);
		size_t have = 0;
		for (size_t n; (n = s->read(all.data() + have, all.size() - have)) > 0;) have += n;
		all.resize(have);
		return all;
	};
	Bytes master;
	const std::string loud = file("lossy-loud.m4a", 2.0, 1, &master), quiet = file("lossy-quiet.m4a", 0.05, 2);
	const Bytes loud_bytes = decoded(loud), quiet_bytes = decoded(quiet);
	const std::vector<float> samples = as_floats(loud_bytes);
	const auto over = std::count_if(samples.begin(), samples.end(), [](float v) { return std::fabs(v) > 1.0f; });
	const float peak = std::fabs(*std::max_element(samples.begin(), samples.end(), [](float a, float b) { return std::fabs(a) < std::fabs(b); }));
	ASSERT_GT(over, 100);
	ASSERT_GT(peak, 1.05f);
	const auto entries = [](const std::vector<std::string>& files) {
		std::vector<QueueEntry> q;
		for (const std::string& f : files) q.push_back({{f}, (q.size() + 1) * 10, {}});
		return q;
	};
	{
		// Its peak known: lower by that and a tenth of a dB, nothing over full scale any more. The
		// quiet track behind it, of the same album, goes on in the same stream and is left as it is
		// (as is a third whose loudness nobody knows).
		Rig rig;
		auto q = entries({loud, quiet, quiet});
		q[0].loudness = loudness(-12.0, -12.0, "album", peak);
		q[0].loudness.album_peak = 0;
		q[1].loudness = loudness(8.0, 8.0, "album", 0.3);
		q[1].loudness.album_peak = 0;
		rig.start(q);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		const std::vector<float> heard = as_floats(streams[0].heard);
		ASSERT_EQ(heard.size(), samples.size() + quiet_bytes.size() / 4 * 2);
		const double gain = std::pow(10.0, -0.1 / 20) / peak;
		for (size_t i = 0; i < samples.size(); ++i) {
			ASSERT_NEAR(heard[i], samples[i] * gain, 1e-6) << i;
			ASSERT_LE(std::fabs(heard[i]), 1.0f) << i;
		}
		const std::vector<float> calm = as_floats(quiet_bytes);
		for (size_t i = 2000; i < calm.size(); ++i) ASSERT_EQ(heard[samples.size() + i], calm[i]) << i;      // (behind the glide)
		for (size_t i = 0; i < calm.size(); ++i) ASSERT_EQ(heard[samples.size() + calm.size() + i], calm[i]) << i;
		ASSERT_EQ(rig.now_playing.size(), 3u);
		char said[160];
		std::snprintf(said, sizeof said, "%.1f dB lower by Arietta (room for its peaks, which go above full scale in or between the samples of this lossy file)", 20 * std::log10(peak) + 0.1);
		EXPECT_EQ(rig.now_playing[0].level, said);
		EXPECT_TRUE(rig.now_playing[0].level_for_peaks);           // (nothing is switched on for it)
		EXPECT_EQ(rig.now_playing[1].level, "");
		EXPECT_FALSE(rig.now_playing[1].level_for_peaks);
		EXPECT_TRUE(rig.notices.empty()) << rig.notices[0];
	}
	{
		// Not known: every sample as decoded, nothing named on its way, and it is said how many went
		// over, once an album.
		Rig rig;
		rig.start(entries({loud, loud, quiet}));
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(part(streams[0].heard, 0, loud_bytes.size()), loud_bytes);
		EXPECT_EQ(streams[0].heard.size(), 2 * loud_bytes.size() + quiet_bytes.size());
		ASSERT_EQ(rig.now_playing.size(), 3u);
		EXPECT_TRUE(rig.now_playing[0].stages.empty());
		ASSERT_EQ(rig.notices.size(), 1u);
		EXPECT_NE(rig.notices[0].find(std::to_string(over) + " sample(s) went above full scale"), std::string::npos) << rig.notices[0];
	}
	{
		// The master itself, as WAV: untouched, whatever is known of it, also between two lossy files.
		const std::string wav = test_files::write_file("lossy-master.wav", test_files::wav(2, 44100, 16, master));
		Rig rig;
		auto q = entries({loud, wav, loud});
		for (QueueEntry& e : q) e.loudness = loudness(-12.0, -12.0, "album", peak);
		rig.start(q);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 3u);
		EXPECT_EQ(streams[1].format.pcm, PcmFormat::S16);
		EXPECT_EQ(streams[1].heard, master);
		EXPECT_EQ(rig.now_playing[1].level, "");
	}
	{
		// And a file of fractions that goes above full scale: its samples are its own.
		std::vector<float> fractions(samples.begin(), samples.begin() + 44100);
		const std::string wav = test_files::write_file("lossy-fractions.wav", test_files::wav_float(2, 44100, fractions));
		Rig rig;
		auto q = entries({loud, wav});
		for (QueueEntry& e : q) e.loudness = loudness(-12.0, -12.0, "album", peak);
		rig.start(q);
		rig.thread.join();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(as_floats(streams[1].heard), fractions);
		EXPECT_EQ(rig.now_playing[1].level, "");
	}
}

TEST(Player, UpsamplesWhenAskedThroughTheFilterChosen) {
	const Track track = wav_track("up.wav", 0.5, 330);          // one channel at 8 kHz
	const std::vector<uint32_t> device = {8000, 16000, 32000, 48000};
	const auto upsampled = [&](const Bytes& audio, ResampleFilter filter) {
		Resampler r(1, kRate, 32000, Resampler::options_for(filter, true));
		std::vector<float> out;
		const std::vector<double> in = as_doubles(audio);
		r.process(in.data(), in.size(), out);
		r.finish(out);
		return out;
	};
	{
		// To the highest rate the device has that is a power of two times the file's: 32 kHz here.
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.run({track});
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		EXPECT_EQ(streams[0].format.rate, 32000u);
		EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
		EXPECT_EQ(as_floats(streams[0].heard), upsampled(track.audio, ResampleFilter::Sharp));
		ASSERT_EQ(rig.now_playing[0].stages.size(), 1u);
		EXPECT_EQ(rig.now_playing[0].stages[0], "8.0 kHz resampled to 32.0 kHz by Arietta (flat to 3.6 kHz, nothing above 4.0 kHz)");
		// It was asked for: nothing is said about a device that cannot run at the rate.
		for (const auto& n : rig.notices) EXPECT_EQ(n.find("cannot run"), std::string::npos) << n;
	}
	{
		// With the filter that rings only behind a sound.
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.player.set_resample_filter(ResampleFilter::SharpMinimum);
		rig.run({track});
		EXPECT_EQ(as_floats(rig.heard()), upsampled(track.audio, ResampleFilter::SharpMinimum));
		EXPECT_NE(as_floats(rig.heard()), upsampled(track.audio, ResampleFilter::Sharp));
		EXPECT_EQ(rig.now_playing[0].stages[0], "8.0 kHz resampled to 32.0 kHz by Arietta (flat to 3.6 kHz, nothing above 4.0 kHz, no ringing before a sound)");
	}
	{
		// The one halfway between, and the apodizing one, which lets go before the half rate.
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.player.set_resample_filter(ResampleFilter::SharpIntermediate);
		rig.run({track});
		EXPECT_EQ(as_floats(rig.heard()), upsampled(track.audio, ResampleFilter::SharpIntermediate));
		EXPECT_EQ(rig.now_playing[0].stages[0], "8.0 kHz resampled to 32.0 kHz by Arietta (flat to 3.6 kHz, nothing above 4.0 kHz, little ringing before a sound)");
		Rig apodizing;
		apodizing.out->caps.rates = device;
		apodizing.player.set_upsampling(true);
		apodizing.player.set_resample_filter(ResampleFilter::Apodizing);
		apodizing.run({track});
		EXPECT_EQ(as_floats(apodizing.heard()), upsampled(track.audio, ResampleFilter::Apodizing));
		EXPECT_EQ(apodizing.now_playing[0].stages[0], "8.0 kHz resampled to 32.0 kHz by Arietta (flat to 3.4 kHz, nothing above 3.6 kHz, no ringing before a sound)");
	}
	{
		// The gentle one: its numbers are in the path.
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.player.set_resample_filter(ResampleFilter::Gentle);
		rig.run({track});
		EXPECT_EQ(as_floats(rig.heard()), upsampled(track.audio, ResampleFilter::Gentle));
		EXPECT_EQ(rig.now_playing[0].stages[0], "8.0 kHz resampled to 32.0 kHz by Arietta (flat to 2.9 kHz, nothing above 5.1 kHz)");
	}
	// Nowhere to go, nothing known about the device, or not asked for: the file's own samples.
	for (const int which : {0, 1, 2}) {
		Rig rig;
		if (which == 0) rig.out->caps.rates = {8000, 48000};
		if (which == 2) rig.out->caps.rates = device;
		rig.player.set_upsampling(which != 2);
		rig.run({track});
		EXPECT_EQ(rig.out->snapshot()[0].format.pcm, PcmFormat::S16) << which;
		EXPECT_EQ(rig.heard(), track.audio) << which;
		EXPECT_TRUE(rig.now_playing[0].stages.empty()) << which;
	}
	{
		// DSD is not upsampled: it goes out as it is.
		const Track dsd = dsd_track("up.dff", 30, 331);
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.run({dsd});
		EXPECT_EQ(rig.heard(), dsd.audio);
	}
	{
		// With "everything as DSD" the filter chosen is the one of its first stage, and the PCM is not upsampled first.
		const Track stereo = stereo_track("up2.wav", 0.3, 332);
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.player.set_resample_filter(ResampleFilter::GentleMinimum);
		rig.player.set_dsd_output(2822400);
		rig.run({stereo});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		ASSERT_EQ(rig.now_playing[0].stages.size(), 1u);
		EXPECT_NE(rig.now_playing[0].stages[0].find("flat to 2.9 kHz with no ringing before a sound"), std::string::npos) << rig.now_playing[0].stages[0];
		PcmToDsd::Options options;
		options.filter = ResampleFilter::GentleMinimum;
		PcmToDsd converter(2, kRate, 2822400, options);
		Bytes want;
		const std::vector<double> in = as_doubles(stereo.audio);
		converter.process(in.data(), in.size() / 2, want);
		converter.finish(want);
		EXPECT_EQ(rig.heard(), want);
	}
	{
		// Switched on while it plays, and the filter changed: each time on from where it is.
		const Track longer = wav_track("up3.wav", 2.0, 333);
		Rig rig;
		rig.out->manual = true;
		rig.out->caps.rates = device;
		rig.start(std::vector<Track>{longer});
		ASSERT_TRUE(rig.queued(4000 * 2));
		rig.out->play(4000 * 2);
		rig.player.set_upsampling(true);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 2; }));
		EXPECT_EQ(rig.out->snapshot()[1].format.rate, 32000u);
		ASSERT_TRUE(rig.queued(16000 * 4));
		rig.out->play(16000 * 4);                                // a second of the file, as 16000 frames of float at 32 kHz
		rig.player.set_resample_filter(ResampleFilter::SharpMinimum);
		ASSERT_TRUE(Rig::wait_for([&] { return rig.out->snapshot().size() == 3; }));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		EXPECT_EQ(streams[0].heard, part(longer.audio, 0, 4000 * 2));
		EXPECT_EQ(as_floats(streams[2].heard), upsampled(part(longer.audio, 8000 * 2), ResampleFilter::SharpMinimum));
	}
}

// The rate upsampling goes to is the listener's choice: at most so many times the file's, at most
// a rate, rates of the other family too, or one rate for everything; changed while it plays, it
// is taken on at the place heard.
TEST(Player, UpsamplesToTheRateChosen) {
	const Track track = wav_track("upto.wav", 0.5, 333);        // one channel at 8 kHz
	const std::vector<uint32_t> device = {8000, 16000, 32000, 48000};
	struct Case {
		UpsampleTo to;
		uint32_t rate;
	};
	UpsampleTo twice, to16k, any, exactly, missing;
	twice.times = 2;
	to16k.highest_hz = 16000;
	any.any_rate = true;
	exactly.exactly_hz = 48000;
	missing.exactly_hz = 44100;
	for (const Case& c : {Case{{}, 32000}, Case{twice, 16000}, Case{to16k, 16000}, Case{any, 48000}, Case{exactly, 48000}, Case{missing, 8000}}) {
		Rig rig;
		rig.out->caps.rates = device;
		rig.player.set_upsampling(true);
		rig.player.set_upsample_to(c.to);
		rig.run({track});
		ASSERT_EQ(rig.out->snapshot().size(), 1u) << c.rate;
		EXPECT_EQ(rig.out->snapshot()[0].format.rate, c.rate);
		if (c.rate == 8000) {
			EXPECT_EQ(rig.heard(), track.audio);
			ASSERT_FALSE(rig.notices.empty());
			EXPECT_NE(rig.notices[0].find("upsampling to 44.1 kHz was asked for, which this output does not take: 8.0 kHz goes out as it is"), std::string::npos) << rig.notices[0];
		} else {
			Resampler r(1, kRate, c.rate, Resampler::options_for(ResampleFilter::Sharp, true));
			std::vector<float> want;
			const std::vector<double> in = as_doubles(track.audio);
			r.process(in.data(), in.size(), want);
			r.finish(want);
			EXPECT_EQ(as_floats(rig.heard()), want) << c.rate;
			for (const auto& n : rig.notices) EXPECT_EQ(n.find("cannot run"), std::string::npos) << n;
		}
	}
	{
		// The source rate is unavailable. The requested 48 kHz still wins
		// over the automatic conversion to the closest available rate.
		Rig rig;
		rig.out->caps.rates = {44100, 48000};
		rig.player.set_upsampling(true);
		rig.player.set_upsample_to(exactly);
		rig.run({track});
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.rate, 48000u);
	}
	{
		// Changed while it plays: the stream is opened anew at the rate chosen, at the place heard.
		const Track longer = wav_track("upto2.wav", 2, 334);
		Rig rig;
		rig.out->caps.rates = device;
		rig.out->manual = true;
		rig.player.set_upsampling(true);
		rig.start({longer});
		ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->snapshot().empty(); }));
		ASSERT_TRUE(rig.written(32000 * 4 / 2));
		rig.out->play(32000 * 4 / 4);
		rig.player.set_upsample_to(twice);
		ASSERT_TRUE(Rig::wait_for([&] {
			rig.out->play(64);
			return rig.out->snapshot().size() == 2;
		}));
		rig.play_to_the_end();
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(streams[0].format.rate, 32000u);
		EXPECT_EQ(streams[1].format.rate, 16000u);
		EXPECT_TRUE(rig.errors.empty());
	}
}

namespace {

using test_files::mp2_tone;

double seconds_of(const fake::State::Stream& s) { return s.format.frame_bytes() ? (double)s.heard.size() / s.format.frame_bytes() / s.format.rate : 0; }

}  // namespace

// A recording that changes its kind of audio in the middle (from mono at 44.1 kHz to stereo at
// 48 kHz) plays on: what comes before the change plays out, the rest goes on in a stream of its
// own, the time runs on, and the entry is one entry (left once, at its end). A jump into the
// second part opens a stream of its kind at once.
TEST(Player, ARecordingThatChangesItsKindOfAudioPlaysOn) {
	const Bytes a = mp2_tone(44100, 1, 1.5, 440), b = mp2_tone(48000, 2, 1.5, 1000);
	if (a.empty() || b.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	const Track recording{{test_files::write_file("changes.mp2", a + b)}, {}};
	{
		Rig rig;
		rig.start(Rig::entries({recording}));
		rig.thread.join();
		std::lock_guard lock(rig.mutex);
		EXPECT_TRUE(rig.errors.empty()) << rig.errors[0];
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		// Every frame once: 58 of 1152 samples at 44.1 kHz, 63 at 48 kHz.
		EXPECT_EQ(std::llround(seconds_of(streams[0]) * 44100), 58 * 1152);
		EXPECT_EQ(std::llround(seconds_of(streams[1]) * 48000), 63 * 1152);
		ASSERT_EQ(rig.now_playing.size(), 2u);
		EXPECT_EQ(rig.now_playing[0].id, 10u);
		EXPECT_EQ(rig.now_playing[1].id, 10u);
		EXPECT_EQ(rig.now_playing[0].source_format.rate, 44100u);
		EXPECT_EQ(rig.now_playing[0].source_format.channels, 1u);
		EXPECT_EQ(rig.now_playing[1].source_format.rate, 48000u);
		EXPECT_EQ(rig.now_playing[1].source_format.channels, 2u);
		ASSERT_EQ(rig.lefts.size(), 1u);              // (where: the length FFmpeg guesses from the first frame's bit rate)
		EXPECT_TRUE(rig.lefts[0].ended);
		ASSERT_FALSE(rig.notices.empty());
		EXPECT_NE(rig.notices[0].find("changes from"), std::string::npos) << rig.notices[0];
		// The time after the change is the time in the recording.
		ASSERT_FALSE(rig.progress.empty());
		EXPECT_NEAR(rig.progress.back().position, seconds_of(streams[0]) + seconds_of(streams[1]), 0.1);
	}
	{
		Rig rig;
		rig.start(Rig::entries({recording}), 0, 2.0);
		rig.thread.join();
		std::lock_guard lock(rig.mutex);
		EXPECT_TRUE(rig.errors.empty());
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 1u);
		ASSERT_EQ(rig.now_playing.size(), 1u);
		EXPECT_EQ(rig.now_playing[0].source_format.rate, 48000u);
		EXPECT_NEAR(seconds_of(streams[0]), 1.0, 0.1);
	}
	{
		// Asked to stop after it: at its end, not where its audio changes its kind.
		Rig rig;
		rig.player.set_stay(true);
		rig.player.set_stop_after(true);
		rig.start(Rig::entries({recording, recording}));
		ASSERT_TRUE(Rig::wait_for([&] { return rig.idles.load() == 1; }));
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_EQ(std::llround(seconds_of(streams[1]) * 48000), 63 * 1152);
		EXPECT_EQ(rig.next_after_stop.load(), 20u);
	}
	{
		// A part of it (a cue sheet's track) across the change: half a second before, one after.
		Track part = recording;
		part.ref.from = 1.0;
		part.ref.to = 2.5;
		Rig rig;
		rig.start(Rig::entries({part}));
		rig.thread.join();
		std::lock_guard lock(rig.mutex);
		EXPECT_TRUE(rig.errors.empty());
		const auto streams = rig.out->snapshot();
		ASSERT_EQ(streams.size(), 2u);
		EXPECT_NEAR(seconds_of(streams[0]), 0.515, 0.01);
		EXPECT_NEAR(seconds_of(streams[1]), 2.5 - 1.515, 0.01);
		ASSERT_FALSE(rig.progress.empty());
		EXPECT_NEAR(rig.progress.back().position, 1.5, 0.05);
	}
}

// What reads such a recording to its end reads all of it: its loudness is measured over both
// parts, the tag writer's check compares it to its end, and it is no correction filter.
TEST(Player, WhatReadsARecordingThatChangesItsKindReadsAllOfIt) {
	const Bytes a = mp2_tone(44100, 1, 1.5, 440), b = mp2_tone(48000, 2, 1.5, 1000), c = mp2_tone(48000, 2, 1.5, 1001);
	if (a.empty() || b.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	const std::string one = test_files::write_file("whole-1.mp2", a + b), same = test_files::write_file("whole-2.mp2", a + b),
	                  other = test_files::write_file("whole-3.mp2", a + c);
	const LoudnessResult l = measure_loudness(TrackRef{one});
	ASSERT_TRUE(l.ok) << l.problem;
	EXPECT_NEAR(l.seconds, (58 * 1152) / 44100.0 + (63 * 1152) / 48000.0, 0.001);
	EXPECT_GT(l.lufs, -40);
	std::string problem;
	EXPECT_TRUE(same_audio(one, same, &problem)) << problem;
	EXPECT_FALSE(same_audio(one, other, &problem));                // they differ only behind the change
	EXPECT_NE(problem.find("differs"), std::string::npos) << problem;
	Correction filter;
	EXPECT_FALSE(read_correction({one}, filter, &problem));
	EXPECT_NE(problem.find("changes its kind"), std::string::npos) << problem;
}

// Damaged data whose frames flip between kinds (recovered files do) does not open a stream every
// moment: a part of less than a second between two changes ends the entry with the reason.
TEST(Player, AudioThatChangesItsKindAgainAndAgainEndsThere) {
	Bytes flips;
	for (int i = 0; i < 6; ++i) flips = flips + mp2_tone(i % 2 ? 48000 : 44100, i % 2 ? 2 : 1, 0.3, 440);
	if (flips.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	const Track damaged{{test_files::write_file("flips.mp2", flips)}, {}};
	const Track after = wav_track("after-flips.wav", 0.3, 7);
	Rig rig;
	rig.start(Rig::entries({damaged, after}));
	rig.thread.join();
	std::lock_guard lock(rig.mutex);
	ASSERT_EQ(rig.errors.size(), 1u);
	EXPECT_NE(rig.errors[0].find("again and again"), std::string::npos) << rig.errors[0];
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 3u);                 // the first part, the second, then the next entry
	EXPECT_EQ(streams[2].heard, after.audio);
}

// Crossfade: the end of a track laid over the beginning of the next, where both are in one stream
// and of different albums (unless asked otherwise); every sample outside the fades as it is.
namespace {

// The fade of `a`'s last `frames` frames into `b`'s first, as the stage makes it (16-bit mono).
void expect_faded(const Bytes& heard, size_t at, const Bytes& a_end, const Bytes& b_start, const std::string& what) {
	const size_t frames = a_end.size() / 2;
	ASSERT_GE(heard.size(), at + frames * 2) << what;
	for (size_t i = 0; i < frames; ++i) {
		const auto s16 = [](const Bytes& v, size_t k) { return (int16_t)((uint16_t)v[2 * k] | (uint16_t)v[2 * k + 1] << 8); };
		const double in = 0.5 - 0.5 * std::cos(M_PI * ((double)i + 0.5) / (double)frames);
		const double want = s16(a_end, i) * (1 - in) + s16(b_start, i) * in;
		ASSERT_LE(std::abs(s16(heard, at / 2 + i) - want), 1.5 + 1e-9) << what << " at frame " << i;
	}
}

Track album_track(const std::string& folder, const std::string& name, double seconds, unsigned seed, unsigned rate = kRate) {
	std::filesystem::create_directories(test_files::temp_dir() / folder);
	return wav_track(folder + "/" + name, seconds, seed, rate);
}

}  // namespace

TEST(Player, CrossfadesBetweenTracksOfDifferentAlbums) {
	const std::vector<Track> q = {album_track("xf-one", "a.wav", 3.0, 61), album_track("xf-two", "b.wav", 3.0, 62), album_track("xf-three", "c.wav", 3.0, 63)};
	Rig rig;
	rig.player.set_crossfade({1.0, false});
	rig.run(q);
	ASSERT_EQ(rig.out->snapshot().size(), 1u);
	const Bytes heard = rig.heard();
	ASSERT_EQ(heard.size(), 7 * kSecond);                                 // three tracks of three seconds, two fades of one
	EXPECT_EQ(part(heard, 0, 2 * kSecond), part(q[0].audio, 0, 2 * kSecond));
	expect_faded(heard, 2 * kSecond, part(q[0].audio, 2 * kSecond), part(q[1].audio, 0, kSecond), "a into b");
	EXPECT_EQ(part(heard, 3 * kSecond, 4 * kSecond), part(q[1].audio, kSecond, 2 * kSecond));
	expect_faded(heard, 4 * kSecond, part(q[1].audio, 2 * kSecond), part(q[2].audio, 0, kSecond), "b into c");
	EXPECT_EQ(part(heard, 5 * kSecond), part(q[2].audio, kSecond));
	EXPECT_EQ(rig.track_order(), (std::vector<size_t>{0, 1, 2}));
	EXPECT_TRUE(rig.errors.empty());
	// A track is left where the next one begins to come in: a second before its end.
	ASSERT_GE(rig.lefts.size(), 2u);
	EXPECT_NEAR(rig.lefts[0].position, 2.0, 0.01);
	EXPECT_TRUE(rig.lefts[0].ended);
	EXPECT_NEAR(rig.lefts[1].position, 2.0, 0.01);
}

// What the stages hold back (a long correction filter) does not make the fade longer, also where
// they hold more than the fade.
TEST(Player, ACrossfadeIsAsLongAsAskedBehindALongFilter) {
	for (const double delay : {0.5, 1.5}) {
		const std::vector<Track> q = {album_track("xf-long-one", "a.wav", 5.0, 71), album_track("xf-long-two", "b.wav", 5.0, 72)};
		std::vector<double> h((size_t)(2 * delay * kRate) + 1, 0.0);
		h[(size_t)(delay * kRate)] = 1.0;                                // nothing but the delay
		Rig rig;
		rig.player.set_correction(correction_from("Delay.wav", kRate, {h}));
		rig.player.set_crossfade({1.0, false});
		rig.run(q);
		const std::vector<float> heard = as_floats(rig.heard());
		const std::vector<double> a = as_doubles(q[0].audio), b = as_doubles(q[1].audio);
		ASSERT_EQ(heard.size(), 9u * kRate) << delay;                    // two of five seconds, a fade of one
		for (size_t i = 0; i < 4u * kRate; ++i) ASSERT_NEAR(heard[i], a[i], 1e-6) << delay << " at " << i;
		for (size_t i = 5u * kRate; i < heard.size(); ++i) ASSERT_NEAR(heard[i], b[i - 4u * kRate], 1e-6) << delay << " at " << i;
		ASSERT_FALSE(rig.lefts.empty());
		EXPECT_NEAR(rig.lefts[0].position, 4.0, 0.01) << delay;
	}
}

// A file longer than its reader thinks (a length worked out from its first bit rate): the fade is
// at its real end, not from where it was thought to end.
TEST(Player, ACrossfadeOfAFileLongerThanItSaidIsAtItsEnd) {
	if (!avcodec_find_encoder(AV_CODEC_ID_MP2)) GTEST_SKIP() << "no MP2 encoder";
	std::filesystem::create_directories(test_files::temp_dir() / "xf-est-one");
	const Bytes first = mp2_tone(44100, 2, 1.0, 440, 384000), rest = mp2_tone(44100, 2, 9.0, 440, 64000);
	const std::vector<Track> q = {{{test_files::write_file("xf-est-one/a.mp2", first + rest)}, {}},
	                              album_track("xf-est-two", "b.wav", 1.0, 73)};
	const auto source = open_source(q[0].ref);
	ASSERT_LT(source->duration(), 6.0) << "not a file of the kind meant";
	Bytes all(1 << 20);
	size_t frames = 0;
	while (const size_t n = source->read(all.data(), all.size())) frames += n / source->format().frame_bytes();
	const double real = (double)frames / 44100;
	ASSERT_GT(real, 9.0);
	const Track second{{test_files::write_file("xf-est-one/../xf-est-two/c.mp2", mp2_tone(44100, 2, 4.0, 1000, 192000))}, {}};
	Rig rig;
	rig.player.set_crossfade({1.0, false});
	rig.run({q[0], second});
	ASSERT_GE(rig.lefts.size(), 1u);
	EXPECT_NEAR(rig.lefts[0].position, real - 1.0, 0.05);
}

// Nothing is held back for what takes no fade: a station, which may take long to answer (this one
// never does), while the end of the track before would be missing from the output.
TEST(Player, NothingIsHeldBackBeforeAStation) {
	fake::StationOptions mute;
	mute.mute = true;
	fake::Station station(mute);
	const std::vector<Track> q = {album_track("xf-station", "a.wav", 4.0, 74), {{station.url()}, {}}};
	Rig rig;
	rig.out->manual = true;
	rig.player.set_crossfade({3.0, false});
	rig.start(q);
	EXPECT_TRUE(Rig::wait_for([&] { return rig.out->written_bytes() >= 4 * kSecond; }, 2000)) << rig.out->written_bytes() << " of " << 4 * kSecond;
}

TEST(Player, NoCrossfadeWithinAnAlbumUnlessAsked) {
	const std::vector<Track> q = {album_track("xf-album", "a.wav", 3.0, 64), album_track("xf-album", "b.wav", 3.0, 65)};
	{
		Rig rig;
		rig.player.set_crossfade({1.0, false});
		rig.run(q);
		EXPECT_EQ(rig.heard(), q[0].audio + q[1].audio);                 // one after the other, as on the album
	}
	Rig rig;
	rig.player.set_crossfade({1.0, true});
	rig.run(q);
	const Bytes heard = rig.heard();
	ASSERT_EQ(heard.size(), 5 * kSecond);
	expect_faded(heard, 2 * kSecond, part(q[0].audio, 2 * kSecond), part(q[1].audio, 0, kSecond), "within the album");
}

TEST(Player, NoCrossfadeIntoAStreamOfAnotherKindOrATrackTooShortForIt) {
	// Another rate: a stream of its own, each track whole. A track not longer than two fades and a
	// quarter of a second: the end before it goes out as it is.
	const std::vector<Track> q = {album_track("xf-four", "a.wav", 3.0, 66), album_track("xf-five", "b.wav", 3.0, 67, 16000),
	                              album_track("xf-six", "c.wav", 2.2, 68, 16000)};
	Rig rig;
	rig.player.set_crossfade({1.0, false});
	rig.run(q);
	ASSERT_EQ(rig.out->snapshot().size(), 2u);
	EXPECT_EQ(rig.heard(0), q[0].audio);
	EXPECT_EQ(rig.heard(1), q[1].audio + q[2].audio);
}

TEST(Player, ACrossfadeIsNamedInThePathWhileItIsHeard) {
	const std::vector<Track> q = {album_track("xf-seven", "a.wav", 3.0, 69), album_track("xf-eight", "b.wav", 4.0, 70)};
	Rig rig;
	rig.out->manual = true;
	rig.player.set_crossfade({1.0, false});
	rig.start(q);
	ASSERT_TRUE(rig.written(6 * kSecond));
	rig.out->play(2 * kSecond + kSecond / 2);                            // in the middle of the fade
	ASSERT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return !rig.now_playing.empty() && rig.now_playing.back().id == 2;
	}));
	{
		std::lock_guard lock(rig.mutex);
		EXPECT_NE(rig.now_playing.back().output_path.find("laid over the end of the track before (a crossfade of 1.0 s)"), std::string::npos)
		    << rig.now_playing.back().output_path;
		EXPECT_FALSE(rig.now_playing.back().exact);
	}
	rig.out->play(kSecond);                                              // past it: the path as it is without
	EXPECT_TRUE(Rig::wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return !rig.paths.empty() && rig.paths.back().find("crossfade") == std::string::npos;
	}));
	rig.play_to_the_end();
}

// The end of a track is held back for a fade, and no fade comes: the next track needs a stream of
// its own, is too short for one, or cannot be opened. What is held then goes out, and whatever is
// asked meanwhile is carried out at once, as in every other moment. (Handed over in one piece, it
// kept the player from looking at what was asked until all but the output's own store had played:
// every key was dead for up to ten seconds.)
TEST(Player, WhatIsAskedIsCarriedOutWhileAHeldEndGoesOut) {
	const Track a = album_track("held-one", "a.wav", 3.0, 80);
	const Track other_rate = album_track("held-two", "b.wav", 1.0, 81, 16000), too_short = album_track("held-two", "c.wav", 1.0, 82);
	const Track gone{{(test_files::temp_dir() / "held-two" / "gone.wav").generic_string()}, {}};
	const Track new_one = album_track("held-three", "d.wav", 0.5, 83);
	struct Case {
		const char* name;
		const Track* next;
	};
	enum class Ask { Pause, Volume, Stop, Next, StopAfter, Queue };
	for (const Case& c : {Case{"another rate next", &other_rate}, Case{"a next track too short for the fade", &too_short}, Case{"a last entry that cannot be opened", &gone}})
		for (const Ask ask : {Ask::Pause, Ask::Volume, Ask::Stop, Ask::Next, Ask::StopAfter, Ask::Queue}) {
			SCOPED_TRACE(std::string(c.name) + ", asked for " +
			             (ask == Ask::Pause ? "a pause" : ask == Ask::Volume ? "silence" : ask == Ask::Stop ? "stop" : ask == Ask::Next ? "the next track" : ask == Ask::StopAfter ? "a stop after this" : "another track next"));
			Rig rig;
			rig.out->manual = true;
			rig.out->capacity = kSecond / 4;
			rig.player.set_stay(true);
			rig.player.set_crossfade({2.0, false});
			const std::vector<QueueEntry> e = Rig::entries({a, *c.next, new_one});
			rig.start({e[0], e[1]});
			// Played into the part that was held (its first second is not): it is on its way out.
			size_t heard = 0;
			ASSERT_TRUE(Rig::wait_for([&] {
				heard += rig.out->play(std::min<size_t>(kSecond / 50, kSecond * 5 / 4 - heard));
				return heard >= kSecond * 5 / 4;
			}));
			// Carried out while the device goes on slowly: how much is still heard of what was held.
			const auto carried_out = [&](const std::function<bool()>& done) {
				const size_t before = rig.heard().size();
				EXPECT_TRUE(Rig::wait_for([&] {
					if (done()) return true;
					rig.out->play(32);
					return false;
				}));
				EXPECT_LE(rig.out->snapshot()[0].heard.size() - before, kSecond / 4) << "the request was carried out late";
			};
			const auto play_on = [&] {
				ASSERT_TRUE(Rig::wait_for([&] {
					rig.out->play(kSecond / 50);
					return rig.idles.load() == 1;
				}));
			};
			switch (ask) {
			case Ask::Pause: {
				rig.player.set_paused(true);
				carried_out([&] { return rig.out->is_paused(); });
				const Bytes until = rig.heard();
				std::this_thread::sleep_for(std::chrono::milliseconds(60));
				rig.player.set_paused(false);
				ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); })) << "\"play\" was never carried out";
				play_on();
				break;
			}
			case Ask::Volume:
				rig.player.set_volume_db(-100);
				carried_out([&] { return rig.out->gain_now() == 0.0; });
				play_on();
				break;
			case Ask::Stop:
				rig.player.halt();
				carried_out([&] { return rig.idles.load() == 1; });
				break;
			case Ask::Next:
				rig.player.next();
				carried_out([&] { return rig.out->discard_count() == 1; });
				play_on();
				break;
			case Ask::StopAfter:
				rig.player.set_stop_after(true);
				play_on();
				EXPECT_EQ(rig.stops_after.load(), c.next == &gone ? 0 : 1);     // (nothing is left that would have come)
				break;
			case Ask::Queue:
				rig.player.set_queue({e[0], e[2]});
				play_on();
				break;
			}
			// What is heard is what was asked for, every sample of it.
			const auto streams = rig.out->snapshot();
			Bytes all;
			for (const auto& stream : streams) all = all + stream.heard;
			if (ask == Ask::Stop) {
				EXPECT_LT(all.size(), a.audio.size());
				EXPECT_EQ(all, part(a.audio, 0, all.size()));
			} else if (ask == Ask::Next) {
				ASSERT_GT(all.size(), c.next->audio.size());
				const size_t cut = all.size() - c.next->audio.size();
				EXPECT_EQ(part(all, 0, cut), part(a.audio, 0, cut));
				EXPECT_EQ(part(all, cut), c.next->audio);
			} else {
				const Bytes due = a.audio + (ask == Ask::StopAfter ? Bytes{} : ask == Ask::Queue ? new_one.audio : c.next->audio);
				// (A change of the queue goes on from the place heard when it was looked at. On a busy computer the
				// device here may take one more piece before the rest is taken back: that much is then heard twice,
				// and nothing else is changed or lost.)
				if (const size_t twice = all.size() - std::min(all.size(), due.size()); ask == Ask::Queue && twice > 0 && twice <= kSecond / 25) {
					size_t same = 0;
					while (same < due.size() && all[same] == due[same]) ++same;
					ASSERT_GE(same, twice);
					all.erase(all.begin() + (long)(same - twice), all.begin() + (long)same);
				}
				EXPECT_EQ(all, due);
			}
			EXPECT_EQ(rig.errors.size(), c.next != &gone ? 0u : ask == Ask::Next ? 2u : 1u);
		}
}

// A pause taken while the next entry (a station that is slow to answer) is being connected to, and
// the end of the track before it still has to go out: what was held for a crossfade, or what the
// stages still hold. During a pause a full output takes nothing: written then, it was waited for
// for ever, and "play", "next" and "stop" went nowhere.
TEST(Player, APauseWhileTheNextIsBeingOpenedIsTakenBack) {
	const Track a = album_track("held-one", "s.wav", 2.0, 84);
	for (const bool crossfade : {true, false})
		for (const bool then_stop : {false, true}) {
			SCOPED_TRACE(std::string(crossfade ? "held for a crossfade" : "held by the resampler") + (then_stop ? ", then stop" : ", then play"));
			fake::StationOptions options;
			options.stall_after = 1;                  // the first connection says nothing after its head
			options.stall_for = 0.6;
			options.length = 4800;                    // (and ends)
			fake::Station station(options);
			Rig rig;
			rig.out->manual = true;
			rig.out->capacity = kSecond;
			rig.player.set_stay(true);
			if (crossfade) rig.player.set_crossfade({1.0, false});
			else rig.out->caps.rates = {16000, 48000};     // (the output's queue: half a second)
			rig.start(Rig::entries({a, Track{{station.url()}, {}}}));
			ASSERT_TRUE(Rig::wait_for([&] {
				if (rig.out->queued_bytes() >= kSecond && station.connections() == 0) rig.out->play(kSecond / 50);
				return station.connections() >= 1;
			}));
			ASSERT_TRUE(rig.queued(kSecond / 2));
			rig.player.set_paused(true);
			ASSERT_TRUE(Rig::wait_for([&] { return rig.out->is_paused(); }));
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			if (then_stop) {
				rig.player.halt();
			} else {
				rig.player.set_paused(false);
				ASSERT_TRUE(Rig::wait_for([&] { return !rig.out->is_paused(); }, 3000)) << "\"play\" was never carried out";
			}
			ASSERT_TRUE(Rig::wait_for([&] {
				rig.out->play(kSecond / 10);
				return rig.idles.load() == 1;
			}, 10000)) << "the player did not come to rest";
			if (!then_stop && crossfade) EXPECT_EQ(rig.heard(0), a.audio);
		}
}

TEST(Player, AJumpInTheMiddleOfAFadeLeavesNothingOfItBehind) {
	const std::vector<Track> q = {album_track("xf-nine", "a.wav", 3.0, 71), album_track("xf-ten", "b.wav", 3.0, 72), album_track("xf-eleven", "c.wav", 3.0, 73)};
	Rig rig;
	rig.out->manual = true;
	rig.out->capacity = kSecond / 2;
	rig.player.set_crossfade({1.0, false});
	rig.start(q);
	// Played to where the fade begins; what is queued beyond it is the fade.
	size_t played = 0;
	ASSERT_TRUE(Rig::wait_for([&] {
		played += rig.out->play(std::min<size_t>(kSecond / 8, 2 * kSecond - played));
		return played >= 2 * kSecond;
	}));
	ASSERT_TRUE(rig.queued(kSecond / 4));
	const int discards = rig.out->discard_count();
	rig.player.play_at(2);
	ASSERT_TRUE(Rig::wait_for([&] {                   // the player gets to it once it can write again
		if (rig.out->discard_count() == discards) rig.out->play(64);
		return rig.out->discard_count() > discards;
	}));
	const size_t before = rig.heard().size();
	EXPECT_LT(before, 2 * kSecond + kSecond / 8);
	rig.play_to_the_end();
	ASSERT_EQ(rig.out->snapshot().size(), 1u);
	EXPECT_EQ(part(rig.heard(), 0, 2 * kSecond), part(q[0].audio, 0, 2 * kSecond));
	EXPECT_EQ(part(rig.heard(), before), q[2].audio);                     // then the third whole, with nothing laid over it
	EXPECT_TRUE(rig.errors.empty());
}
