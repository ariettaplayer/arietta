// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Internet radio: what a station says, and stations played through the player against a station
// of the test's own (fake_station.h). Nothing here reaches the internet.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>

#include "engine/player.h"
#include "engine/radio.h"
#include "engine/server_track.h"
#include "fake_output.h"
#include "fake_station.h"
#include "mp2_tone.h"
#include "ogg_flac.h"
#include "test_files.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

using namespace arietta;

namespace {

// Short times, so that the tests take seconds and not minutes.
struct QuickStations {
	StationTimes before = station_times();
	explicit QuickStations(double answer = 3, double back = 3) {
		StationTimes t;
		t.answer = answer;
		t.back = back;
		t.cushion = 0.2;
		t.ahead = 4;
		t.dry = 0.5;
		set_station_times(t);
	}
	~QuickStations() { set_station_times(before); }
};

// A player on a fake output that hears whatever is written at once.
struct Rig {
	std::shared_ptr<fake::State> out = std::make_shared<fake::State>();
	Player player{std::make_unique<fake::Output>(out)};
	std::mutex mutex;
	struct Said {
		NowPlaying np;
		uint64_t heard_bytes;      // what had been heard when it was said
	};
	std::vector<Said> said;
	std::vector<std::string> errors, notices;
	std::atomic<bool> done{false};
	std::thread thread;

	Rig() {
		PlayerEvents on;
		on.on_track = [this](const NowPlaying& np) {
			uint64_t heard;
			{
				std::lock_guard lock(out->mutex);
				heard = out->played;
			}
			std::lock_guard lock(mutex);
			said.push_back({np, heard});
		};
		on.on_error = [this](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_notice = [this](const std::string& n) {
			std::lock_guard lock(mutex);
			notices.push_back(n);
		};
		player.set_events(std::move(on));
	}
	~Rig() {
		player.stop();
		if (thread.joinable()) thread.join();
	}
	void run(std::vector<std::string> paths) {
		std::vector<QueueEntry> queue;
		uint64_t id = 0;
		for (const std::string& p : paths) queue.push_back({TrackRef{p}, ++id, {}});
		thread = std::thread([this, queue] {
			player.run(queue);
			done = true;
		});
	}
	// Frames heard so far (24-bit samples in S32, every channel the same: the left one).
	std::vector<int32_t> heard(size_t stream = 0) {
		std::lock_guard lock(out->mutex);
		std::vector<int32_t> v;
		if (stream >= out->streams.size()) return v;
		const auto& s = out->streams[stream];
		const size_t fb = s.format.frame_bytes();
		for (size_t i = 0; i + fb <= s.heard.size(); i += fb) {
			int32_t x;
			std::memcpy(&x, s.heard.data() + i, 4);
			v.push_back(x >> 8);
		}
		return v;
	}
	size_t heard_frames() { return heard().size(); }
	bool until(const std::function<bool()>& what, double seconds = 10) {
		const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
		while (std::chrono::steady_clock::now() < end) {
			if (what()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return what();
	}
	std::vector<Said> said_now() {
		std::lock_guard lock(mutex);
		return said;
	}
	std::vector<std::string> errors_now() {
		std::lock_guard lock(mutex);
		return errors;
	}
};

// Where what was heard jumps (a value that does not follow the one before): the places.
std::vector<size_t> jumps_in(const std::vector<int32_t>& v) {
	std::vector<size_t> out;
	for (size_t i = 1; i < v.size(); ++i)
		if (v[i] != ((v[i - 1] + 1) & 0x7FFFFF)) out.push_back(i);
	return out;
}

}  // namespace

TEST(Radio, WhatAStationSays) {
	EXPECT_TRUE(is_stream_url("http://radio.example/live"));
	EXPECT_TRUE(is_stream_url("HTTPS://radio.example/live"));
	EXPECT_FALSE(is_stream_url("/music/http://odd name.flac"));
	EXPECT_FALSE(is_stream_url("file:///music/a.flac"));
	EXPECT_FALSE(is_stream_url("ftp://radio.example/a.mp3"));

	StationSays s = parse_stream_title("StreamTitle='Some Band - A Song';StreamUrl='';");
	EXPECT_EQ(s.artist, "Some Band");
	EXPECT_EQ(s.title, "A Song");
	s = parse_stream_title("StreamTitle='The Band - Don't Stop - Live';");
	EXPECT_EQ(s.artist, "The Band");
	EXPECT_EQ(s.title, "Don't Stop - Live");
	s = parse_stream_title("StreamTitle='Only a Title';");
	EXPECT_EQ(s.artist, "");
	EXPECT_EQ(s.title, "Only a Title");
	EXPECT_TRUE(parse_stream_title("StreamTitle='';").empty());
	EXPECT_TRUE(parse_stream_title("StreamUrl='http://x';").empty());
	EXPECT_TRUE(parse_stream_title("").empty());
	// Text in the Western code page of old servers comes out as UTF-8.
	s = parse_stream_title("StreamTitle='Caf\xe9 - Cr\xe8me';");
	EXPECT_EQ(s.artist, "Caf\xc3\xa9");
	EXPECT_EQ(s.title, "Cr\xc3\xa8me");
	// Without quotes, and quotes left open.
	EXPECT_EQ(parse_stream_title("StreamTitle=Bare - Words;").title, "Words");
	EXPECT_EQ(parse_stream_title("StreamTitle='Open - End").title, "End");

	EXPECT_EQ(icy_value("icy-name: Some Radio\nicy-genre:Jazz \n", "icy-name"), "Some Radio");
	EXPECT_EQ(icy_value("ICY-Genre: Jazz\n", "icy-genre"), "Jazz");
	EXPECT_EQ(icy_value("icy-name: Some Radio\n", "icy-url"), "");

	EXPECT_EQ(station_name_of("http://radio.example:8000/live?x=1"), "radio.example:8000");
	EXPECT_EQ(station_name_of("https://user:secret@radio.example/live"), "radio.example");

}

// A station plays as it comes, every frame once, and what it says it plays is said when that
// moment is heard. It is told who asks ("Arietta/<version>") and nothing else of anybody.
// A station of HTTP Live Streaming (a playlist of segments that grows, MPEG audio in them): each
// segment heard once and in order, on across the playlist's reloads; no length.
TEST(Radio, AStationByHttpLiveStreaming) {
	if (!avcodec_find_encoder(AV_CODEC_ID_MP2)) GTEST_SKIP() << "this FFmpeg has no MPEG audio encoder to make the station's segments";
	QuickStations quick;
	fake::StationOptions o;
	o.hls = true;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	const size_t per = fake::Station::kHlsFrames * 1152;      // frames a segment
	// Three segments at once, then one every 0.96 s.
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 6 * per; }, 10)) << rig.heard_frames();
	rig.player.stop();
	rig.thread.join();
	EXPECT_TRUE(rig.errors_now().empty()) << rig.errors_now()[0];
	const auto said = rig.said_now();
	ASSERT_FALSE(said.empty());
	EXPECT_EQ(said[0].np.duration, 0.0);
	// The tone of each segment, from the middle half of where it lies in what was heard (the
	// encoder's delay moves it by a hundredth of a second), counted by its crossings of zero.
	std::vector<float> left;
	{
		std::lock_guard lock(rig.out->mutex);
		ASSERT_FALSE(rig.out->streams.empty());
		const auto& s = rig.out->streams[0];
		const size_t fb = s.format.frame_bytes();
		const unsigned bytes = (unsigned)(fb / s.format.channels);
		for (size_t i = 0; i + fb <= s.heard.size(); i += fb) {
			if (s.format.pcm == PcmFormat::F32) {
				float x;
				std::memcpy(&x, s.heard.data() + i, 4);
				left.push_back(x);
			} else if (bytes == 2) {
				int16_t x;
				std::memcpy(&x, s.heard.data() + i, 2);
				left.push_back(x / 32768.0f);
			} else {
				int32_t x;
				std::memcpy(&x, s.heard.data() + i, 4);
				left.push_back((float)(x / 2147483648.0));
			}
		}
	}
	for (size_t n = 0; n < 6; ++n) {
		const size_t from = n * per + per / 4, to = n * per + per * 3 / 4;
		ASSERT_LE(to, left.size());
		int crossings = 0;
		for (size_t i = from + 1; i < to; ++i) crossings += (left[i - 1] < 0) != (left[i] < 0);
		const double hz = crossings * 48000.0 / (2.0 * (double)(to - from));
		EXPECT_NEAR(hz, fake::Station::hls_tone(n), 10.0) << "segment " << n;
	}
	EXPECT_GE(station.requests().size(), 8u);        // the playlist again and again, and the segments
}

TEST(Radio, AStationPlaysAsItComesAndSaysWhatItPlays) {
	QuickStations quick;
	fake::StationOptions o;
	o.metaint = 4096;
	o.name = "Test Radio";
	o.genre = "Tones";
	o.titles = {{0, "Band A - Song One"}, {48000, "Band B - Song Two"}, {96000, "Station Jingle"}};
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 150000; })) << rig.heard_frames();
	rig.player.stop();
	rig.thread.join();

	const std::vector<int32_t> heard = rig.heard();
	ASSERT_FALSE(heard.empty());
	EXPECT_EQ(heard[0], 1);
	EXPECT_TRUE(jumps_in(heard).empty());
	EXPECT_TRUE(rig.errors_now().empty());

	const auto said = rig.said_now();
	ASSERT_GE(said.size(), 3u);
	EXPECT_FALSE(said[0].np.retitled);
	EXPECT_EQ(said[0].np.info.title, "Song One");
	EXPECT_EQ(said[0].np.info.artist, "Band A");
	EXPECT_EQ(said[0].np.info.album, "Test Radio");
	EXPECT_EQ(said[0].np.info.genre, "Tones");
	EXPECT_EQ(said[0].np.duration, 0.0);
	EXPECT_TRUE(said[1].np.retitled);
	EXPECT_EQ(said[1].np.info.title, "Song Two");
	EXPECT_EQ(said[1].np.info.artist, "Band B");
	EXPECT_EQ(said[1].np.info.album, "Test Radio");
	EXPECT_EQ(said[1].np.id, said[0].np.id);
	EXPECT_TRUE(said[2].np.retitled);
	EXPECT_EQ(said[2].np.info.title, "Station Jingle");
	EXPECT_EQ(said[2].np.info.artist, "");
	// Said when it is heard: within a tenth of a second of the frame it was sent before (what
	// FFmpeg reads ahead of what it decodes, and the pieces it is handed out in).
	const double fb = 8;   // S32 stereo
	EXPECT_NEAR(said[1].heard_bytes / fb, 48000.0, 4800.0);
	EXPECT_NEAR(said[2].heard_bytes / fb, 96000.0, 4800.0);

	const std::string request = station.first_request();
	EXPECT_NE(request.find("User-Agent: Arietta/"), std::string::npos) << request;
	EXPECT_NE(request.find("Icy-MetaData: 1"), std::string::npos) << request;
	EXPECT_EQ(request.find("Cookie"), std::string::npos) << request;
	EXPECT_EQ(station.connections(), 1);
}

// A station whose connection breaks is reached again; what is heard goes on from where the
// station is then.
TEST(Radio, AStationThatDropsTheConnectionIsReachedAgain) {
	QuickStations quick;
	fake::StationOptions o;
	o.drop_after = 30000;
	o.skip_on_return = 12000;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 80000; })) << rig.heard_frames();
	rig.player.stop();
	rig.thread.join();
	const std::vector<int32_t> heard = rig.heard();
	const std::vector<size_t> jumps = jumps_in(heard);
	ASSERT_EQ(jumps.size(), 1u);
	EXPECT_EQ(jumps[0], 30000u);
	EXPECT_EQ(heard[jumps[0]], fake::Station::value_of(30000 + 12000));
	EXPECT_EQ(station.connections(), 2);
	EXPECT_TRUE(rig.errors_now().empty());
	EXPECT_EQ(rig.out->streams.size(), 1u);   // one stream: the output was not opened again
}

// A station that sends Ogg names each song at the beginning of a stream of its own; and what is sent without
// a word of its length, and begins again as it began when it is asked for again, is a file and has an end.
TEST(Radio, SongsNamedInOggAndAFileWithoutALength) {
	QuickStations quick;
	const auto song = [](unsigned seed, const char* title) {
		std::mt19937 noise(seed);
		std::vector<int16_t> pcm(44100 * 3 * 2);
		for (int16_t& s : pcm) s = (int16_t)(noise() % 3000);
		return test_files::ogg_flac(pcm, 44100, title, "Somebody");
	};
	fake::StationOptions o;
	o.file = song(1, "First");
	if (o.file.empty()) GTEST_SKIP() << "this FFmpeg writes no FLAC in Ogg";
	const test_files::Bytes second = song(2, "Second");
	o.file.insert(o.file.end(), second.begin(), second.end());
	o.file_type = "audio/ogg";
	o.no_length = true;
	fake::Station station(o);
	const std::unique_ptr<Source> src = open_source({station.url()});
	EXPECT_EQ(src->info().title, "First");
	std::vector<uint8_t> piece(44100);
	uint64_t frames = 0;
	std::vector<std::pair<uint64_t, std::string>> names;
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	while (std::chrono::steady_clock::now() < until) {
		const size_t n = src->read(piece.data(), piece.size());
		if (n == 0 && !src->waiting()) break;
		frames += n / src->format().frame_bytes();
		if (TrackInfo to; src->retitled(to)) names.emplace_back(frames, to.artist + " - " + to.title);
	}
	EXPECT_EQ(frames, 44100u * 6);                             // once, and no more
	EXPECT_EQ(station.connections(), 2);
	// (FFmpeg 7 and 8.0 do not hand on what a later stream of FLAC in Ogg says of itself.)
	if (names.empty() && avformat_version() < AV_VERSION_INT(63, 0, 0)) {
		std::printf("FFmpeg %s names no later song in Ogg\n", av_version_info());
	} else {
		ASSERT_GE(names.size(), 1u);
		EXPECT_EQ(names.back().second, "Somebody - Second");
		EXPECT_NEAR((double)names.back().first, 44100 * 3, 44100 * 0.4);
	}
	// A song of the listener's own server: its end is its end, without asking again.
	fake::Station server(o);
	const std::unique_ptr<Source> its = open_station(server.url(), true);
	frames = 0;
	for (;;) {
		const size_t n = its->read(piece.data(), piece.size());
		if (n == 0 && !its->waiting()) break;
		frames += n / its->format().frame_bytes();
	}
	EXPECT_EQ(frames, 44100u * 6);
	EXPECT_EQ(server.connections(), 1);
}

// What is sent without a length and begins with silence is known again by the sound behind it, and by how long the silence
// was; until 2026-12-26 two seconds of it were enough for the file to begin again for ever.
TEST(Radio, AFileWithoutALengthThatBeginsWithSilenceHasAnEnd) {
	QuickStations quick;
	const uint32_t rate = 8000;
	const auto made = [&](double silence, double sound, unsigned seed) {
		std::mt19937 noise(seed);
		test_files::Bytes pcm((size_t)(silence * rate) * 4, 0);
		for (size_t i = 0; i < (size_t)(sound * rate) * 4; ++i) pcm.push_back((uint8_t)(noise() % 200 + 1));
		return pcm;
	};
	const auto heard = [&](const test_files::Bytes& first, const test_files::Bytes& then, int& connections, size_t most) {
		fake::StationOptions o;
		o.file = test_files::wav(2, rate, 16, first);
		if (!then.empty()) o.file_on_return = test_files::wav(2, rate, 16, then);
		o.file_type = "audio/wav";
		o.no_length = true;
		fake::Station station(o);
		const std::unique_ptr<Source> src = open_source({station.url()});
		test_files::Bytes all, piece(16000);
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
		while (std::chrono::steady_clock::now() < until && all.size() < most) {
			const size_t n = src->read(piece.data(), piece.size());
			if (n == 0 && !src->waiting()) break;
			all.insert(all.end(), piece.begin(), piece.begin() + (ptrdiff_t)n);
		}
		connections = station.connections();
		return all;
	};
	for (const auto& [silence, sound] : {std::pair{0.0, 3.0}, {2.5, 3.0}, {6.0, 3.0}, {2.5, 0.5}, {0.4, 0.3}, {5.0, 0.0}, {65.0, 3.0}}) {
		SCOPED_TRACE(std::to_string(silence) + " s of silence, " + std::to_string(sound) + " s of sound");
		const test_files::Bytes file = made(silence, sound, 5);
		int connections = 0;
		EXPECT_TRUE(heard(file, {}, connections, 3 * file.size()) == file);
		EXPECT_EQ(connections, 2);
	}
	// A station that comes back with as much silence and another sound, or with another length of silence, goes on.
	const test_files::Bytes first = made(2.5, 3, 5);
	for (const test_files::Bytes& then : {made(2.5, 3, 6), made(2.0, 3, 5), made(3.5, 3, 5), made(4, 0, 5)}) {
		SCOPED_TRACE(then.size());
		test_files::Bytes both = first;
		both.insert(both.end(), then.begin(), then.end());
		int connections = 0;
		const test_files::Bytes all = heard(first, then, connections, both.size());
		EXPECT_TRUE(all.size() >= both.size() && std::equal(both.begin(), both.end(), all.begin())) << all.size() << " for " << both.size();
	}
}

// A station that comes back at another rate (some change it between programmes): the entry is
// opened again as the station is now, in a stream of the new rate, and the queue does not move
// on. Until 2026-12-06 the station ended there with "play it again to hear it".
TEST(Radio, AStationThatComesBackWithOtherAudioPlaysOn) {
	QuickStations quick;
	fake::StationOptions o;
	o.drop_after = 30000;
	o.rate_on_return = 44100;
	fake::Station station(o);
	const std::string after = test_files::write_file("radio-after-change.wav", test_files::wav(2, 48000, 16, test_files::Bytes(48000 * 4, 7)));
	Rig rig;
	rig.run({station.url(), after});
	ASSERT_TRUE(rig.until([&] { return rig.heard(1).size() >= 44100; })) << rig.heard_frames();
	rig.player.stop();
	rig.thread.join();
	std::vector<uint32_t> rates;
	{
		std::lock_guard lock(rig.out->mutex);
		for (const auto& s : rig.out->streams) rates.push_back(s.format.rate);
	}
	ASSERT_GE(rates.size(), 2u);
	EXPECT_EQ(rates[0], 48000u);
	EXPECT_EQ(rates[1], 44100u);   // the station again, not the file after it
	const std::vector<int32_t> first = rig.heard(0), second = rig.heard(1);
	EXPECT_EQ(first.size(), 30000u);
	EXPECT_TRUE(jumps_in(first).empty());
	EXPECT_TRUE(jumps_in(second).empty());
	ASSERT_FALSE(second.empty());
	EXPECT_GE(second[0], fake::Station::value_of(30000));
	EXPECT_TRUE(rig.errors_now().empty()) << rig.errors_now()[0];
	bool said = false;
	{
		std::lock_guard lock(rig.mutex);
		for (const std::string& n : rig.notices) said = said || n.find("changed its kind of audio") != std::string::npos;
	}
	EXPECT_TRUE(said);
	// One entry all along: the station was announced again, never the file after it.
	for (const Rig::Said& s : rig.said_now()) EXPECT_EQ(s.np.id, 1u);
}

// While a station sends nothing, the output plays silence without moving on, and the keys work:
// "next" during a stall goes to the next entry at once.
TEST(Radio, TheKeysWorkWhileAStationSendsNothing) {
	QuickStations quick;
	fake::StationOptions o;
	o.stall_after = 72000;
	o.stall_for = 2;
	fake::Station station(o);
	const std::string after = test_files::write_file("radio-after.wav", test_files::wav(2, 48000, 16, test_files::Bytes(48000 * 4, 7)));
	Rig rig;
	rig.run({station.url(), after});
	// All but what the last packet before it holds (FFmpeg reads a WAV in packets of 4096
	// frames, and waits for a whole one).
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 72000 - 4096; }, 1)) << rig.heard_frames();
	const size_t before = rig.heard_frames();
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	EXPECT_EQ(rig.heard_frames(), before);       // nothing more came, and nothing was made up
	EXPECT_LE(before, 72000u);
	EXPECT_EQ(station.connections(), 1);
	const auto asked = std::chrono::steady_clock::now();
	rig.player.next();
	ASSERT_TRUE(rig.until([&] {
		const auto said = rig.said_now();
		return !said.empty() && said.back().np.index == 1;
	}, 3));
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count(), 0.5);
}

// A station that answers nothing: "next" meanwhile goes on at once, and does not wait for it
// to be given up.
TEST(Radio, TheKeysWorkWhileAStationIsBeingReached) {
	QuickStations quick(10, 10);
	fake::StationOptions o;
	o.mute = true;
	fake::Station station(o);
	const std::string after = test_files::write_file("radio-after2.wav", test_files::wav(2, 48000, 16, test_files::Bytes(48000 * 4, 7)));
	Rig rig;
	rig.run({station.url(), after});
	ASSERT_TRUE(rig.until([&] { return station.connections() >= 1; }, 3));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const auto asked = std::chrono::steady_clock::now();
	rig.player.next();
	ASSERT_TRUE(rig.until([&] {
		const auto said = rig.said_now();
		return !said.empty() && said.back().np.index == 1;
	}, 3));
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - asked).count(), 0.6);
	EXPECT_TRUE(rig.errors_now().empty());       // given up for something else: no fault
}

// A station that cannot be reached says so and the queue goes on.
TEST(Radio, AStationThatCannotBeReached) {
	QuickStations quick;
	std::string url;
	{
		fake::Station gone(fake::StationOptions{});
		url = gone.url();
	}
	const std::string after = test_files::write_file("radio-after3.wav", test_files::wav(2, 48000, 16, test_files::Bytes(48000, 7)));
	Rig rig;
	rig.run({url, after});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 15));
	const auto errors = rig.errors_now();
	ASSERT_EQ(errors.size(), 1u);
	EXPECT_NE(errors[0].find("could not be reached"), std::string::npos) << errors[0];
	const auto said = rig.said_now();
	ASSERT_FALSE(said.empty());
	EXPECT_EQ(said.back().np.index, 1u);
}

// A station that refuses for a moment ("503") is asked again.
TEST(Radio, AStationThatIsBusyForAMoment) {
	QuickStations quick;
	fake::StationOptions o;
	o.refuse = 1;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 20000; })) << rig.heard_frames();
	EXPECT_EQ(station.connections(), 2);
	EXPECT_TRUE(rig.errors_now().empty());
}

// There is nowhere to jump to in a station: a seek does nothing, and the station is not reached again.
TEST(Radio, AStationCannotBeJumpedIn) {
	QuickStations quick;
	fake::Station station(fake::StationOptions{});
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 20000; }));
	rig.player.seek_to(30);
	rig.player.seek_by(-5);
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 60000; }));
	rig.player.stop();
	rig.thread.join();
	EXPECT_TRUE(jumps_in(rig.heard()).empty());
	EXPECT_EQ(station.connections(), 1);
}

// A pause, and what is heard after it is what came after what was heard before it.
TEST(Radio, APauseLosesNothing) {
	QuickStations quick;
	fake::StationOptions o;
	o.speed = 1.0;
	o.burst = 0.5;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 24000; }));
	rig.player.set_paused(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	rig.player.set_paused(false);
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 80000; }));
	rig.player.stop();
	rig.thread.join();
	EXPECT_TRUE(jumps_in(rig.heard()).empty());
	EXPECT_EQ(station.connections(), 1);
}

// A file on a web server says how long it is: it plays to its end, whole, and ends there.
TEST(Radio, AFileOnAWebServerEndsWhereItEnds) {
	QuickStations quick;
	fake::StationOptions o;
	o.length = 36000;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }));
	const std::vector<int32_t> heard = rig.heard();
	ASSERT_EQ(heard.size(), 36000u);
	EXPECT_TRUE(jumps_in(heard).empty());
	EXPECT_EQ(station.connections(), 1);
	EXPECT_TRUE(rig.errors_now().empty());
	const auto said = rig.said_now();
	ASSERT_FALSE(said.empty());
	EXPECT_NEAR(said[0].np.duration, 0.75, 0.01);
}

// A file on a web server that takes ranges can be jumped in: the music goes on at the place, to
// the frame, and plays to the end from there.
TEST(Radio, AFileOnAWebServerCanBeJumpedIn) {
	QuickStations quick;
	fake::StationOptions o;
	o.length = 192000;                // 4 s
	o.ranges = true;
	o.speed = 1.0;
	o.burst = 0.5;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.heard_frames() >= 24000; }));
	rig.player.seek_to(3);
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }));
	const std::vector<int32_t> heard = rig.heard();
	const std::vector<size_t> jumps = jumps_in(heard);
	ASSERT_EQ(jumps.size(), 1u);
	EXPECT_EQ(heard[jumps[0]], fake::Station::value_of(144000));
	EXPECT_EQ(heard.size() - jumps[0], 48000u);
	EXPECT_EQ(heard.back(), fake::Station::value_of(191999));
	EXPECT_TRUE(rig.errors_now().empty());
	bool ranged = false;
	for (const std::string& r : station.requests()) ranged = ranged || r.find("Range: bytes=") != std::string::npos;
	EXPECT_TRUE(ranged);
}

// A file on a web server whose connection breaks off goes on where it was (not from its beginning
// again), whether or not the server takes ranges: every frame once, in order.
TEST(Radio, AFileOnAWebServerThatBreaksOffGoesOnWhereItWas) {
	for (const bool ranges : {true, false}) {
		SCOPED_TRACE(ranges ? "the server takes ranges" : "the server takes no ranges");
		QuickStations quick;
		fake::StationOptions o;
		o.length = 96000;
		o.ranges = ranges;
		o.drop_after = 30000;
		fake::Station station(o);
		Rig rig;
		rig.run({station.url()});
		ASSERT_TRUE(rig.until([&] { return rig.done.load(); }));
		const std::vector<int32_t> heard = rig.heard();
		EXPECT_EQ(heard.size(), 96000u);
		EXPECT_TRUE(jumps_in(heard).empty());
		EXPECT_GE(station.connections(), 2);
		EXPECT_TRUE(rig.errors_now().empty());
	}
}

// And where it breaks off again before it has come to the place it had got to: not the file's end either.
TEST(Radio, AFileOnAWebServerThatBreaksOffTwiceGoesOnWhereItWas) {
	QuickStations quick;
	fake::StationOptions o;
	o.length = 96000;
	o.ranges = false;
	o.drop_after = 40000;
	o.drop_after_return = 20000;
	o.drops = 2;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }));
	const std::vector<int32_t> heard = rig.heard();
	EXPECT_EQ(heard.size(), 96000u);
	EXPECT_TRUE(jumps_in(heard).empty());
	EXPECT_GE(station.connections(), 3);
	EXPECT_TRUE(rig.errors_now().empty());
}

// A DSF file on a web server (a server of one's own hands its files out as they are): it plays as
// DSD, every byte, and can be jumped in, where FFmpeg gives DSD as DSD; an older FFmpeg makes PCM
// of it, which plays as long. Until 2026-12-09 anything but PCM from the network was refused.
TEST(Radio, ADsfFileOnAWebServerPlaysAsDsd) {
	// A distribution's FFmpeg may leave DSD out (Fedora's "ffmpeg-free" reads no DSF at all).
	if (!av_find_input_format("dsf") || !avcodec_find_decoder(AV_CODEC_ID_DSD_LSBF_PLANAR))
		GTEST_SKIP() << "this FFmpeg reads no DSF files";
	QuickStations quick;
	const size_t per_second = 2822400 / 8;       // bytes a channel
	test_files::Bytes dsd(per_second * 2 * 2);              // two seconds of two channels
	uint32_t x = 12345;
	for (uint8_t& b : dsd) {
		x = x * 1103515245u + 12345u;
		b = (uint8_t)(x >> 16);
	}
	fake::StationOptions o;
	o.file = test_files::dsf(2, dsd);
	o.file_type = "audio/dsf";
	o.ranges = true;
	fake::Station station(o);
	{
		Rig rig;
		rig.run({station.url()});
		ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 20));
		EXPECT_TRUE(rig.errors_now().empty()) << rig.errors_now()[0];
		std::lock_guard lock(rig.out->mutex);
		ASSERT_EQ(rig.out->streams.size(), 1u);
		const auto& heard = rig.out->streams[0];
		if (heard.format.kind != SampleKind::DSD) {
			std::cout << "  FFmpeg made PCM of the DSD (" << heard.format.describe() << ")\n";
			EXPECT_NEAR((double)heard.heard.size() / (double)heard.format.frame_bytes() / heard.format.rate, 2.0, 0.01);
			return;
		}
		EXPECT_EQ(heard.format.rate, 2822400u);
		EXPECT_EQ(heard.format.channels, 2u);
		EXPECT_TRUE(heard.heard == dsd) << heard.heard.size() << " bytes heard of " << dsd.size();
	}
	const auto said = [&](Rig& rig) { return rig.said_now().empty() ? std::string() : rig.said_now()[0].np.codec; };
	// Jumped in at one second: from there, every byte to the end.
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { std::lock_guard lock(rig.out->mutex); return !rig.out->streams.empty() && rig.out->streams[0].heard.size() >= 20000; }));
	EXPECT_EQ(said(rig), "DSF");
	rig.player.seek_to(1.0);
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 20));
	EXPECT_TRUE(rig.errors_now().empty());
	std::lock_guard lock(rig.out->mutex);
	const test_files::Bytes& heard = rig.out->streams[0].heard;
	const size_t tail = dsd.size() / 2;
	ASSERT_GE(heard.size(), tail);
	EXPECT_TRUE(std::equal(heard.end() - (std::ptrdiff_t)tail, heard.end(), dsd.end() - (std::ptrdiff_t)tail));
	bool ranged = false;
	for (const std::string& r : station.requests()) ranged = ranged || r.find("Range: bytes=") != std::string::npos;
	EXPECT_TRUE(ranged);
}

// A track on a server of the listener's own (server_track.h): its path names the server and the
// song, the address comes from whoever knows the servers when it is opened, and no reason given
// for a fault holds that address (it carries what lets Arietta in).
TEST(Radio, ATrackOnAServerOfOnesOwn) {
	QuickStations quick;
	fake::StationOptions o;
	o.length = 48000;
	o.ranges = true;
	fake::Station station(o);
	fake::StationOptions no;
	no.refuse = 1000;
	fake::Station refusing(no);
	set_server_addresses([&](const std::string& key, const std::string& item) -> std::string {
		if (key != "k1") return {};
		if (item == "song") return station.url() + "?u=me&t=secret-token&s=salt";
		return refusing.url() + "?u=me&t=secret-token&s=salt";
	});
	EXPECT_TRUE(is_server_path(server_path("k1", "song")));
	std::string key, item;
	EXPECT_TRUE(split_server_path("server:k1/al-12/3", key, item));
	EXPECT_EQ(key, "k1");
	EXPECT_EQ(item, "al-12/3");
	EXPECT_FALSE(split_server_path("server:/song", key, item));
	EXPECT_FALSE(split_server_path("server:k1/", key, item));
	Rig rig;
	rig.run({server_path("k1", "song"), server_path("k2", "song"), server_path("k1", "refused")});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }));
	set_server_addresses(nullptr);
	const std::vector<int32_t> heard = rig.heard();
	EXPECT_EQ(heard.size(), 48000u);
	EXPECT_TRUE(jumps_in(heard).empty());
	const std::vector<std::string> errors = rig.errors_now();
	ASSERT_EQ(errors.size(), 2u);
	EXPECT_NE(errors[0].find("not known here"), std::string::npos) << errors[0];
	for (const std::string& e : errors) EXPECT_EQ(e.find("secret-token"), std::string::npos) << e;
	const auto said = rig.said_now();
	ASSERT_FALSE(said.empty());
	EXPECT_NEAR(said[0].np.duration, 1.0, 0.01);
}

// A song on a server of one's own is fetched at an address that holds what signs in to the server
// (its token, or the password where it takes no tokens). What is said when its connection breaks
// and cannot be made again names neither: until 2026-12-11 only what went wrong at the opening
// was cleaned, and a connection made again that failed said the whole address.
TEST(Radio, AServersAddressIsNeverInWhatIsSaid) {
	QuickStations quick;
	fake::StationOptions o;
	o.drop_after = 24000;
	o.length = 96000;
	o.empty_on_return = true;
	fake::Station station(o);
	set_server_addresses([&](const std::string&, const std::string&) -> std::string {
		return station.url() + "?u=me&t=secret-token&s=salt&p=enc:736563726574&ApiKey=secret-key";
	});
	Rig rig;
	rig.run({server_path("k1", "song")});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 15));
	set_server_addresses(nullptr);
	EXPECT_GT(station.connections(), 1);
	const std::vector<std::string> errors = rig.errors_now();
	ASSERT_EQ(errors.size(), 1u);
	for (const char* secret : {"secret", "t=", "p=", "ApiKey", "127.0.0.1", "/live"}) EXPECT_EQ(errors[0].find(secret), std::string::npos) << errors[0];
}

// Only the web is followed: a station whose answer leads to a file of this computer plays nothing.
TEST(Radio, OnlyTheWebIsFollowed) {
	QuickStations quick;
	const std::string secret = test_files::write_file("radio-secret.wav", test_files::wav(2, 48000, 16, test_files::Bytes(48000 * 4, 9)));
	fake::StationOptions o;
	o.redirect = "file://" + secret;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 15));
	EXPECT_EQ(rig.heard_frames(), 0u);
	ASSERT_EQ(rig.errors_now().size(), 1u);
	EXPECT_NE(rig.errors_now()[0].find("could not be reached"), std::string::npos) << rig.errors_now()[0];
}

// A second and a half of one kind of MPEG audio (58 frames of 1152 samples at 44.1 kHz, one channel), then of another.
static test_files::Bytes changes_its_kind() {
	test_files::Bytes a = test_files::mp2_tone(44100, 1, 1.5, 440);
	const test_files::Bytes b = test_files::mp2_tone(48000, 2, 1.5, 1000);
	a.insert(a.end(), b.begin(), b.end());
	return a;
}

// A song on a server that changes its kind of audio part way (a recording of a broadcast): it is played up to there,
// and why it ends is said. It was fetched again from there four times a second for ever, in silence: each time it was
// reached, as if that were a station that had come back.
TEST(Radio, ASongThatChangesItsKindOfAudioPartWayEndsThereAndSaysWhy) {
	const test_files::Bytes both = changes_its_kind();
	if (both.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	for (const bool ranges : {true, false}) {
		SCOPED_TRACE(ranges ? "the server takes ranges" : "the server takes no ranges");
		QuickStations quick;
		fake::StationOptions o;
		o.file = both;
		o.file_type = "audio/mpeg";
		o.ranges = ranges;
		fake::Station station(o);
		Rig rig;
		rig.run({station.url()});
		EXPECT_TRUE(rig.until([&] { return rig.done.load(); }, 8)) << station.connections() << " connections so far";
		EXPECT_LE(station.connections(), 4);
		{
			std::lock_guard lock(rig.out->mutex);
			ASSERT_EQ(rig.out->streams.size(), 1u);
			EXPECT_EQ(rig.out->streams[0].heard.size() / rig.out->streams[0].format.frame_bytes(), 58u * 1152u);
		}
		ASSERT_EQ(rig.errors_now().size(), 1u);
		EXPECT_NE(rig.errors_now()[0].find("audio changes its kind"), std::string::npos) << rig.errors_now()[0];
	}
}

// The same without a word of its length: reached again it is what it was before, and is no station that came back.
TEST(Radio, AFileWithoutALengthThatChangesItsKindOfAudioEndsThereOnce) {
	const test_files::Bytes both = changes_its_kind();
	if (both.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	QuickStations quick;
	fake::StationOptions o;
	o.file = both;
	o.file_type = "audio/mpeg";
	o.no_length = true;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	EXPECT_TRUE(rig.until([&] { return rig.done.load(); }, 8)) << station.connections() << " connections so far";
	EXPECT_LE(station.connections(), 3);
	{
		std::lock_guard lock(rig.out->mutex);
		ASSERT_EQ(rig.out->streams.size(), 1u);
		EXPECT_EQ(rig.out->streams[0].heard.size() / rig.out->streams[0].format.frame_bytes(), 58u * 1152u);
	}
	ASSERT_EQ(rig.errors_now().size(), 1u);
	EXPECT_NE(rig.errors_now()[0].find("audio changes its kind"), std::string::npos) << rig.errors_now()[0];
}

// The end of what can be played is met long before it is heard: a jump back from there goes on being possible.
TEST(Radio, ASongThatChangesItsKindOfAudioCanBeJumpedInUpToThere) {
	const test_files::Bytes both = changes_its_kind();
	if (both.empty()) GTEST_SKIP() << "this FFmpeg has no MPEG audio Layer II encoder";
	QuickStations quick;
	fake::StationOptions o;
	o.file = both;
	o.file_type = "audio/mpeg";
	o.ranges = true;
	fake::Station station(o);
	const std::unique_ptr<Source> song = open_station(station.url());
	const auto to_the_end = [&](size_t& frames) {
		std::vector<uint8_t> bytes(65536);
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
		try {
			while (std::chrono::steady_clock::now() < until) {
				const size_t n = song->read(bytes.data(), bytes.size());
				if (n == 0 && !song->waiting()) return std::string("ended");
				frames += n / song->format().frame_bytes();
			}
		} catch (const SourceError& e) {
			return std::string(e.what());
		}
		return std::string("no end");
	};
	size_t first = 0, again = 0;
	EXPECT_NE(to_the_end(first).find("audio changes its kind"), std::string::npos);
	EXPECT_EQ(first, 58u * 1152u);
	ASSERT_TRUE(song->seek(1.0));
	EXPECT_NE(to_the_end(again).find("audio changes its kind"), std::string::npos);
	EXPECT_NEAR((double)again, 58.0 * 1152 - 44100, 1200);
}

// A station that takes every connection and breaks off a moment later has not come back: it is given up in the time a
// lost one has, and reached less and less often until then. Every such connection used to begin that time anew.
TEST(Radio, AStationThatBreaksOffAtOnceEveryTimeIsGivenUp) {
	QuickStations quick(3, 3);
	fake::StationOptions o;
	o.drop_after = 96000;
	o.drop_after_return = 4096;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	EXPECT_TRUE(rig.until([&] { return rig.done.load(); }, 12)) << station.connections() << " connections so far";
	EXPECT_LE(station.connections(), 8);
	ASSERT_EQ(rig.errors_now().size(), 1u);
	EXPECT_NE(rig.errors_now()[0].find("stopped sending audio"), std::string::npos) << rig.errors_now()[0];
}

// What is read ahead is held to a number of bytes, not of seconds alone: the seconds are the station's to say.
TEST(Radio, WhatIsReadAheadOfAStationIsBounded) {
	StationTimes t = station_times();
	const QuickStations quick;                // (puts the usual times back at the end)
	t.ahead = 1000;                           // 1000 s of 48 kHz in two channels: 366 MiB
	t.cushion = 0.2;
	set_station_times(t);
	fake::StationOptions o;
	fake::Station station(o);
	const std::unique_ptr<Source> source = open_station(station.url());
	uint64_t before = 0;
	for (int i = 0; i < 100; ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		const uint64_t now = station.frames_sent();
		if (now == before) break;
		before = now;
	}
	EXPECT_GT(before, 48000u * 30);
	EXPECT_LT(before, (uint64_t(160) << 20) / source->format().frame_bytes());
}

// A rate no music has (a damaged or a made-up head): refused, not taken as the measure of what is to be read at once.
TEST(Radio, ARateNoMusicHasIsRefused) {
	QuickStations quick;
	fake::StationOptions o;
	o.file = test_files::wav(8, 2000000000, 16, test_files::Bytes(1 << 20, 3));
	o.file_type = "audio/wav";
	o.no_length = true;
	fake::Station station(o);
	Rig rig;
	rig.run({station.url()});
	ASSERT_TRUE(rig.until([&] { return rig.done.load(); }, 15));
	EXPECT_EQ(rig.heard_frames(), 0u);
	ASSERT_EQ(rig.errors_now().size(), 1u);
	EXPECT_NE(rig.errors_now()[0].find("no rate of music"), std::string::npos) << rig.errors_now()[0];
}
