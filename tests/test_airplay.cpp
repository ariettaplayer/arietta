// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// AirPlay (airplay.h) against a stand-in receiver (fake_airplay.h): what is heard there, sample
// for sample, through pauses, jumps, lost packets and Arietta's own volume; what is refused.
// Tests never talk to a real receiver.
#include <gtest/gtest.h>

#include <array>
#include <cstdio>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/airplay.h"
#include "engine/session.h"
#include "fake_airplay.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

bool wait_for(const std::function<bool()>& what, int ms = 6000) {
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	while (std::chrono::steady_clock::now() < until) {
		if (what()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return what();
}

AudioFormat pcm16() {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	f.rate = 44100;
	f.channels = 2;
	return f;
}

AirPlayOutput::Options to(const fake::AirPlay& receiver, uint32_t latency = 13230) {
	AirPlayOutput::Options o;
	o.device = receiver.device();
	o.latency = latency;                 // 0.3 s: the tests need not wait two seconds for every sound
	return o;
}

// Frames that say which they are: the left channel counts (never 0), the right names the piece
// and how often the count went round.
std::vector<int16_t> counted(size_t frames, int16_t piece) {
	std::vector<int16_t> out(frames * 2);
	for (size_t i = 0; i < frames; ++i) {
		out[i * 2] = (int16_t)(i % 30000 + 1);
		out[i * 2 + 1] = (int16_t)(piece * 8 + (int)(i / 30000));
	}
	return out;
}
int piece_of(std::pair<int16_t, int16_t> frame) { return frame.second / 8; }
int index_of(std::pair<int16_t, int16_t> frame) { return frame.second % 8 * 30000 + frame.first - 1; }

bool write_all(AirPlayOutput& out, const std::vector<int16_t>& samples, size_t piece = 4410) {
	const std::atomic<bool> never{false};
	const auto* bytes = (const uint8_t*)samples.data();
	const size_t all = samples.size() * 2;
	for (size_t at = 0; at < all; at += piece * 4)
		if (!out.write(bytes + at, std::min(piece * 4, all - at), never)) return false;
	return true;
}

// What was heard of the music: the frames that are not silence.
std::vector<std::pair<int16_t, int16_t>> music_of(const std::vector<int16_t>& heard) {
	std::vector<std::pair<int16_t, int16_t>> out;
	for (size_t i = 0; i + 1 < heard.size(); i += 2)
		if (heard[i] != 0 || heard[i + 1] != 0) out.emplace_back(heard[i], heard[i + 1]);
	return out;
}

bool has(const std::vector<std::string>& list, const std::string& what) { return std::find(list.begin(), list.end(), what) != list.end(); }

}  // namespace

TEST(AirPlay, AppleLosslessAsItIsSent) {
	std::vector<int16_t> samples(352 * 2);
	for (size_t i = 0; i < samples.size(); ++i) samples[i] = (int16_t)(i * 97 - 30000);
	const std::vector<uint8_t> frame = alac_frame(samples.data(), 352);
	// Two channels, not compressed, no length (a whole packet): 23 bits of head, the samples, the end.
	ASSERT_EQ(frame.size(), (size_t)((23 + 352 * 2 * 16 + 3 + 7) / 8));
	EXPECT_EQ(frame[0], 0x20);
	EXPECT_EQ(frame[1], 0x00);
	EXPECT_EQ(frame[2] & 0xFE, 0x02);
	std::vector<int16_t> back;
	ASSERT_TRUE(alac_unframe(frame.data(), frame.size(), back));
	EXPECT_EQ(back, samples);
	// The last packet of a stream may be shorter: it says so.
	const std::vector<uint8_t> shorter = alac_frame(samples.data(), 100);
	ASSERT_TRUE(alac_unframe(shorter.data(), shorter.size(), back));
	EXPECT_EQ(back, std::vector<int16_t>(samples.begin(), samples.begin() + 200));
	// Anything else is not read as such.
	EXPECT_FALSE(alac_unframe(frame.data(), frame.size() / 2, back));
	std::vector<uint8_t> other = frame;
	other[0] = 0x00;
	EXPECT_FALSE(alac_unframe(other.data(), other.size(), back));
}

TEST(AirPlay, WhatReceiversSay) {
	RtspAnswer a;
	ASSERT_TRUE(parse_rtsp_head("RTSP/1.0 200 OK\r\nCSeq: 3\r\nTransport: RTP/AVP/UDP;unicast;mode=record;server_port=6000;control_port=6001;timing_port=6002\r\nSession: 1A2B;timeout=60\r\n\r\n", a));
	EXPECT_EQ(a.status, 200);
	EXPECT_EQ(a.reason, "OK");
	EXPECT_EQ(a.header("CSEQ"), "3");
	EXPECT_EQ(transport_value(a.header("transport"), "server_port"), "6000");
	EXPECT_EQ(transport_value(a.header("transport"), "timing_port"), "6002");
	EXPECT_EQ(transport_value(a.header("transport"), "nothing"), "");
	EXPECT_FALSE(parse_rtsp_head("HTTP/1.1 200 OK\r\n\r\n", a));
	EXPECT_FALSE(parse_rtsp_head("RTSP/1.0 2x0 OK\r\n\r\n", a));
	EXPECT_FALSE(parse_rtsp_head("RTSP/1.0 200 OK\r\nno colon here\r\n\r\n", a));

	AirPlayDevice d;
	ASSERT_TRUE(parse_airplay_where("192.168.1.30", d));
	EXPECT_EQ(d.where(), "192.168.1.30:7000");
	ASSERT_TRUE(parse_airplay_where("airplay://living-room.local:5000/", d));
	EXPECT_EQ(d.where(), "living-room.local:5000");
	EXPECT_FALSE(parse_airplay_where("192.168.1.30:70000", d));
	EXPECT_FALSE(parse_airplay_where("http://192.168.1.30/x", d));
	EXPECT_FALSE(parse_airplay_where("", d));

	// What it takes, as it says it in its multicast DNS answer (a receiver's own words).
	d.txt = {"cn=0,1", "et=0,4", "tp=UDP"};
	EXPECT_TRUE(d.takes_plain());
	d.txt = {"cn=0,1,2,3", "et=0,3,5", "tp=UDP"};
	EXPECT_TRUE(d.takes_plain());
	d.txt = {"cn=1", "et=4", "tp=UDP"};
	EXPECT_FALSE(d.takes_plain());               // encrypted streams only
	d.txt = {"cn=0", "et=0"};
	EXPECT_FALSE(d.takes_plain());               // no Apple Lossless
	d.txt = {};
	EXPECT_TRUE(d.takes_plain());                // says nothing: tried
}

TEST(AirPlayOutput, TheReceiverHearsEverySample) {
	fake::AirPlay receiver;
	AirPlayOutput out(to(receiver));
	const DeviceCaps caps = out.capabilities();
	EXPECT_EQ(caps.name, "Test AirPlay");
	EXPECT_EQ(caps.rates, (std::vector<uint32_t>{44100}));
	EXPECT_EQ(caps.max_bits, 16u);
	EXPECT_EQ(caps.channels, 2u);
	EXPECT_TRUE(caps.dsd_rates.empty());
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	EXPECT_EQ(out.path().text, "as it is to Test AirPlay over the network by AirPlay (Apple Lossless, 44.1 kHz, 16 bits); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
	EXPECT_TRUE(out.path().unchanged);
	EXPECT_FALSE(out.path().exact);
	EXPECT_EQ(receiver.orders(), (std::vector<std::string>{"OPTIONS", "ANNOUNCE", "SETUP", "RECORD"}));
	const std::vector<int16_t> music = counted(44100 * 3 / 2 + 123, 7);
	ASSERT_TRUE(write_all(out, music));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	EXPECT_EQ(out.starved_seconds(), 0.0);         // nothing was due before it came
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	out.close();
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	ASSERT_EQ(heard.size(), music.size() / 2);
	for (size_t i = 0; i < heard.size(); ++i)
		ASSERT_TRUE(heard[i].first == music[i * 2] && heard[i].second == music[i * 2 + 1]) << "frame " << i;
	// Arietta's place agrees with what the receiver heard (it began after the latency).
	EXPECT_EQ(receiver.latency(), 13230u);
	EXPECT_GT(receiver.timing_answers(), 0);       // its questions about the time are answered
	EXPECT_EQ(receiver.orders().back(), "TEARDOWN");
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
}

// A run of more than 2^32 frames (27 hours at 44.1 kHz without a pause or a jump, as a station
// left playing): the place within it was counted in 32 bits and came round to 0 there, after which
// every packet seemed late and went out at once, with silence where the music had not come yet
// (S9 of the audit of 2026-12-11). The run here begins three seconds short of that.
TEST(AirPlayOutput, ARunOfMoreThan27Hours) {
	fake::AirPlay receiver;
	AirPlayOutput::Options options = to(receiver);
	options.run_aged = (uint64_t{1} << 32) - 3 * 44100;
	AirPlayOutput out(options);
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const std::vector<int16_t> music = counted(44100 * 5, 11);
	ASSERT_TRUE(write_all(out, music));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 12000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.starved_seconds(), 0.0);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	out.close();
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	ASSERT_EQ(heard.size(), music.size() / 2);
	size_t wrong = 0;
	for (size_t i = 0; i < heard.size(); ++i) wrong += heard[i].first != music[i * 2] || heard[i].second != music[i * 2 + 1];
	EXPECT_EQ(wrong, 0u);
}

TEST(AirPlayOutput, TheReceiverIsToldTheTimeBeforeItAnswersSetup) {
	// Asked at the port of Arietta's one firewall rule, from before SETUP is answered, back to
	// the port each question came from (an AV receiver held SETUP back until it had the time).
	EXPECT_EQ(AirPlayOutput::Options{}.timing_port, 19870);
	net::Packets probe;
	ASSERT_TRUE(probe.open(0));
	const uint16_t port = probe.port();
	probe.close();
	fake::AirPlay first, second;
	AirPlayOutput::Options o = to(first);
	o.timing_port = port;
	AirPlayOutput one(o);
	std::string why;
	ASSERT_TRUE(one.open(pcm16(), &why)) << why;
	EXPECT_EQ(first.client_timing_port(), port);
	EXPECT_GE(first.timing_answers(), 1);
	// Another output meanwhile (the port taken) asks at any other, and is told the time too.
	o = to(second);
	o.timing_port = port;
	o.port_wait_ms = 200;
	AirPlayOutput two(o);
	ASSERT_TRUE(two.open(pcm16(), &why)) << why;
	EXPECT_NE(second.client_timing_port(), port);
	EXPECT_NE(second.client_timing_port(), 0);
	const std::vector<int16_t> music = counted(44100 / 2, 3);
	ASSERT_TRUE(write_all(two, music));
	two.finish();
	ASSERT_TRUE(wait_for([&] { return two.finished(); }, 8000));
	two.close();
	EXPECT_EQ(music_of(second.heard()).size(), music.size() / 2);
	one.close();
	// The port is let go of with the output.
	ASSERT_TRUE(probe.open(port, nullptr, false, true));
	probe.close();
	// Questions that never get here (a firewall): said so, with the port to let in.
	fake::AirPlay walled({.time_wait_ms = 600, .firewalled = true});
	o = to(walled);
	o.timing_port = port;
	o.setup_ms = 1500;
	AirPlayOutput three(o);
	EXPECT_FALSE(three.open(pcm16(), &why));
	EXPECT_EQ(why, "Test AirPlay did not answer (where the stream is to go). Such a receiver asks this computer the time first, at port " + std::to_string(port) +
	                   " (UDP), and nothing came: if a firewall runs here, it must let that port in from the local network");
	ASSERT_TRUE(probe.open(port, nullptr, false, true));          // let go of after a failure too
	probe.close();
}

// An output chosen while the outputs are being listed: the search for players has the port for the time (some seconds), and the
// questions of a receiver at any other port do not get through a firewall. The port is waited for.
TEST(AirPlayOutput, ThePortForTheTimeIsWaitedForWhileASearchHasIt) {
	net::Packets search;
	ASSERT_TRUE(search.open(0));
	const uint16_t port = search.port();
	fake::AirPlay receiver;
	AirPlayOutput::Options o = to(receiver);
	o.timing_port = port;
	AirPlayOutput out(o);
	std::thread ends([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(1200));
		search.close();
	});
	std::string why;
	const bool open = out.open(pcm16(), &why);
	ends.join();
	ASSERT_TRUE(open) << why;
	EXPECT_EQ(receiver.client_timing_port(), port);
	out.close();
}

TEST(AirPlayOutput, TheDelayIsTheListenersOrWhatTheReceiverNeeds) {
	// How long after it is sent the music is heard (so how long a jump or a resume takes): as
	// asked, a quarter second at the least, more where the receiver says it needs more.
	EXPECT_EQ(AirPlayOutput::Options{}.latency, 22050u);
	const auto heard_after = [](uint32_t asked, uint32_t needs) {
		fake::AirPlay receiver({.audio_latency = needs});
		AirPlayOutput out(to(receiver, asked));
		std::string why;
		if (!out.open(pcm16(), &why)) return 0u;
		const std::vector<int16_t> music = counted(44100 / 4, 5);
		write_all(out, music);
		out.finish();
		wait_for([&] { return out.finished(); }, 8000);
		out.close();
		return receiver.latency();
	};
	EXPECT_EQ(heard_after(22050, 0), 22050u);
	EXPECT_EQ(heard_after(13230, 30000), 30000u);
	EXPECT_EQ(heard_after(13230, 11025), 13230u);
	EXPECT_EQ(heard_after(100, 0), AirPlayOutput::kLeastLatency);
	EXPECT_EQ(heard_after(13230, 9999999), 13230u);               // nonsense is not believed
}

TEST(AirPlayOutput, PausesAndJumpsLoseNothing) {
	fake::AirPlay receiver;
	AirPlayOutput out(to(receiver));
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const std::vector<int16_t> before = counted(44100 * 2, 1), after = counted(44100, 2);
	std::thread writer([&] { write_all(out, before); });
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 2; }));
	out.set_paused(true);
	EXPECT_EQ(receiver.orders().back(), "FLUSH");
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	const size_t held = music_of(receiver.heard()).size();
	const uint64_t place = out.played_bytes();
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	EXPECT_EQ(music_of(receiver.heard()).size(), held);           // nothing is heard during a pause
	EXPECT_EQ(out.played_bytes(), place);
	out.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return out.played_bytes() > place + 44100 * 4 / 2; }));
	writer.join();
	out.discard();
	EXPECT_EQ(receiver.orders().back(), "FLUSH");
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	ASSERT_TRUE(write_all(out, after));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.close();
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	// The first piece: every frame in order, with at most a moment heard twice at the pause (what
	// the receiver played between Arietta's last look and the order to throw the rest away), up
	// to where the jump came; then the second piece whole.
	size_t i = 0;
	int expected = 0, rewinds = 0;
	for (; i < heard.size() && piece_of(heard[i]) == 1; ++i) {
		const int at = index_of(heard[i]);
		if (at != expected) {
			ASSERT_LT(at, expected) << "frame " << i << ": music was left out";
			// A hundredth of a second, and as long as the order to stop took to get there (more
			// under Wine and under load).
			ASSERT_LE(expected - at, 441 * 5) << "heard again for too long";
			++rewinds;
		}
		expected = at + 1;
	}
	EXPECT_LE(rewinds, 1);
	EXPECT_GT(expected, 44100 * 9 / 10);           // played on after the pause
	EXPECT_LT(expected, 44100 * 2 - 4410);         // and not to its end: the jump came first
	for (size_t k = 0; i + k < heard.size() && k * 2 < after.size(); ++k) ASSERT_EQ(heard[i + k], std::make_pair(after[k * 2], after[k * 2 + 1])) << "frame " << k << " after the jump";
	ASSERT_EQ(heard.size() - i, after.size() / 2);
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
}

// A receiver that takes its time to answer (to the order that keeps the session, to what its display shows)
// gets the music without a gap meanwhile; one that hangs holds up whoever leaves it for a moment only.
TEST(AirPlayOutput, SlowAnswersMakeNoGapInTheMusic) {
	std::atomic<bool> hangs{false};
	fake::AirPlay receiver({.slow_orders_ms = 1000, .hangs = &hangs});
	AirPlayOutput::Options o = to(receiver);
	o.keep_alive_ms = 700;
	AirPlayOutput out(o);
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const std::vector<int16_t> music = counted(44100 * 4, 7);
	std::thread writes([&] { write_all(out, music); });
	Output::Heard heard;
	heard.title = "A song";
	heard.length = 4;
	out.now_heard(heard);
	writes.join();
	out.finish();
	EXPECT_TRUE(wait_for([&] { return out.finished(); }, 9000));
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.starved_seconds(), 0.0);
	const std::vector<std::string> orders = receiver.orders();
	EXPECT_GE(std::count(orders.begin(), orders.end(), "OPTIONS"), 3);
	EXPECT_EQ(std::count(orders.begin(), orders.end(), "SET_PARAMETER names"), 1);
	const std::vector<std::pair<int16_t, int16_t>> got = music_of(receiver.heard());
	ASSERT_EQ(got.size(), music.size() / 2);
	for (size_t i = 0; i < got.size(); ++i)
		ASSERT_TRUE(got[i].first == music[i * 2] && got[i].second == music[i * 2 + 1]) << "frame " << i;
	hangs = true;
	std::this_thread::sleep_for(std::chrono::milliseconds(800));                  // (an order is on its way)
	const auto from = std::chrono::steady_clock::now();
	out.close();
	EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(1600));
}

TEST(AirPlayOutput, PacketsLostOnTheWayAreSentAgain) {
	fake::AirPlay receiver({.lose_every = 7});
	AirPlayOutput out(to(receiver));
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	const std::vector<int16_t> music = counted(44100, 3);
	ASSERT_TRUE(write_all(out, music));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	out.close();
	EXPECT_GT(receiver.resent(), 10);
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	ASSERT_EQ(heard.size(), music.size() / 2);
	for (size_t i = 0; i < heard.size(); ++i) ASSERT_EQ(heard[i], std::make_pair(music[i * 2], music[i * 2 + 1])) << "frame " << i;
}

TEST(AirPlayOutput, TheVolumeIsInTheSamplesAndTheReceiversIsLeftAlone) {
	fake::AirPlay receiver;
	AirPlayOutput out(to(receiver));
	std::string why;
	ASSERT_TRUE(out.open(pcm16(), &why)) << why;
	EXPECT_TRUE(out.set_gain(0.5));
	EXPECT_EQ(out.path().text, "volume -6.0 dB by Arietta; to Test AirPlay over the network by AirPlay (Apple Lossless, 44.1 kHz, 16 bits with dither); its own program plays it from there, and may change the rate or the level, which cannot be seen from here");
	EXPECT_FALSE(out.path().unchanged);
	EXPECT_NEAR(out.path().own_gain, 0.5, 0.01);
	EXPECT_EQ(out.path().changes, 1u);
	std::vector<int16_t> loud(44100 * 2);
	for (size_t i = 0; i < loud.size(); ++i) loud[i] = i % 2 ? -16000 : 16000;
	ASSERT_TRUE(write_all(out, loud));
	out.finish();
	ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
	out.close();
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	ASSERT_GT(heard.size(), 40000u);
	double left = 0, right = 0;
	for (size_t i = 4410; i < 40000; ++i) {
		left += heard[i].first;
		right += heard[i].second;
	}
	EXPECT_NEAR(left / (40000 - 4410), 8000, 4);
	EXPECT_NEAR(right / (40000 - 4410), -8000, 4);
	for (const std::string& o : receiver.orders()) EXPECT_EQ(o.find("SET_PARAMETER"), std::string::npos) << o;
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
}

TEST(AirPlayOutput, WhatGoesWrongIsSaid) {
	std::string why;
	{
		fake::AirPlay receiver({.refuse_announce = 453});
		AirPlayOutput out(to(receiver));
		EXPECT_FALSE(out.open(pcm16(), &why));
		EXPECT_EQ(why, "Test AirPlay is playing from another device now");
	}
	{
		fake::AirPlay receiver({.refuse_announce = 401});
		AirPlayOutput out(to(receiver));
		EXPECT_FALSE(out.open(pcm16(), &why));
		EXPECT_EQ(why, "Test AirPlay asks for a password, which Arietta cannot give it yet");
	}
	{
		// One that wants to be introduced first (AirPlay's auth-setup), as an AV receiver of 2026
		// does: refused with 403 until then. Said in its multicast DNS answer (et has 4), it is
		// introduced at once; kept by its address alone (as the app keeps it), after the 403.
		for (const bool says : {true, false}) {
			fake::AirPlay receiver({.wants_auth_setup = true, .txt = {says ? "et=0,4" : "et=0", "cn=0,1", "tp=UDP"}});
			AirPlayOutput::Options o = to(receiver);
			if (!says) o.device.txt.clear();
			AirPlayOutput out(o);
			ASSERT_TRUE(out.open(pcm16(), &why)) << why;
			EXPECT_EQ(receiver.orders(), says ? (std::vector<std::string>{"OPTIONS", "POST", "ANNOUNCE", "SETUP", "RECORD"})
			                                  : (std::vector<std::string>{"OPTIONS", "ANNOUNCE", "OPTIONS", "POST", "ANNOUNCE", "SETUP", "RECORD"}));
			const std::vector<int16_t> music = counted(44100 / 2, 9);
			ASSERT_TRUE(write_all(out, music));
			out.finish();
			ASSERT_TRUE(wait_for([&] { return out.finished(); }, 8000));
			EXPECT_FALSE(out.failed()) << out.last_error();
			out.close();
			EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
			const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
			ASSERT_EQ(heard.size(), music.size() / 2);
			for (size_t i = 0; i < heard.size(); ++i)
				ASSERT_TRUE(heard[i].first == music[i * 2] && heard[i].second == music[i * 2 + 1]) << "frame " << i;
		}
	}
	{
		fake::AirPlay receiver({.txt = {"et=4", "cn=1", "tp=UDP"}});
		AirPlayOutput out(to(receiver));
		EXPECT_FALSE(out.open(pcm16(), &why));
		EXPECT_EQ(why, "Test AirPlay takes AirPlay 2's encrypted streams only, which Arietta does not send");
		EXPECT_TRUE(receiver.orders().empty());
	}
	{
		fake::AirPlay receiver;
		AirPlayOutput out(to(receiver));
		AudioFormat f = pcm16();
		f.rate = 48000;
		EXPECT_FALSE(out.open(f, &why));
		EXPECT_EQ(why, "AirPlay carries 44.1 kHz in two channels");
	}
	{
		AirPlayOutput::Options o;
		o.device.address = "127.0.0.1";
		o.device.port = 9;                     // nobody
		o.device.name = "Nobody";
		AirPlayOutput out(o);
		EXPECT_FALSE(out.open(pcm16(), &why));
		EXPECT_EQ(why.rfind("Nobody cannot be reached: ", 0), 0u) << why;
	}
	{
		// One that falls silent while it plays (its network part has stopped, or the network has).
		fake::AirPlay receiver({.gone_after_ms = 300, .silent_after = true});
		AirPlayOutput::Options o = to(receiver);
		o.keep_alive_ms = 200;
		o.timeout_ms = 500;
		AirPlayOutput out(o);
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		const std::vector<int16_t> music = counted(44100 * 3, 4);
		std::thread writer([&] { write_all(out, music); });
		ASSERT_TRUE(wait_for([&] { return out.failed(); }, 6000));
		writer.join();
		EXPECT_EQ(out.last_error(), "Test AirPlay no longer answers (switched off, or taken by another device?)");
		EXPECT_TRUE(out.can_retry());
		// It shows only at such an order: opened again, it must have gone on for two of them.
		EXPECT_DOUBLE_EQ(out.steady_after(), 0.4);
		EXPECT_DOUBLE_EQ(AirPlayOutput(to(receiver)).steady_after(), 30.0);
	}
}

// Another device takes the receiver over (it closes the connection of the one before, and lets the
// newest in): noticed at once, said, and left at that; "play" here takes it back. (Until 2026-12-24
// it was noticed at the next order that keeps the session, up to 15 seconds of music later, and
// then Arietta took the receiver back by itself, as often as it was taken.)
TEST(AirPlayOutput, AReceiverTakenByAnotherDeviceIsLeftToIt) {
	fake::AirPlay receiver({.gone_after_ms = 1500, .taken_only = true});
	std::mutex mutex;
	std::vector<std::string> said;
	SessionEvents on;
	on.on_error = on.on_notice = [&](const std::string& s) {
		std::lock_guard lock(mutex);
		said.push_back(s);
	};
	const auto count = [&](const std::string& order) {
		const std::vector<std::string> orders = receiver.orders();
		return std::count(orders.begin(), orders.end(), order);
	};
	Session session(std::make_unique<AirPlayOutput>(to(receiver)), on);       // (an order to keep the session every 15 s, as in the app)
	QueueItem item;
	item.ref = {test_files::write_file("airplay-taken.wav", test_files::wav(2, 44100, 16, Bytes(44100 * 4 * 30, 0)))};
	item.title = "Taken";
	session.play({item});
	for (const bool paused : {false, true}) {
		SCOPED_TRACE(paused ? "while it is paused here" : "while it plays");
		const long times = paused ? 2 : 1;
		ASSERT_TRUE(wait_for([&] { return session.state().playing && count("RECORD") == times; }));
		if (paused) session.set_paused(true);
		ASSERT_TRUE(wait_for([&] { return count("(taken by another device)") == times; }));
		const double at = session.state().position;
		EXPECT_TRUE(wait_for([&] { return !session.state().playing; }, 1500));
		EXPECT_NEAR(session.state().resume_seconds, at, 0.6);
		{
			std::lock_guard lock(mutex);
			EXPECT_EQ(said, (std::vector<std::string>{"output failed: Test AirPlay ended the connection (switched off, or playing from another device now?)"}));
			said.clear();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		EXPECT_EQ(count("ANNOUNCE"), times);
		if (!paused) session.resume();
	}
}

TEST(AirPlayOutput, AReceiverIsFoundByItsAddress) {
	fake::AirPlay receiver;
	AirPlayDevice d;
	std::string why;
	ASSERT_TRUE(airplay_at("127.0.0.1:" + std::to_string(receiver.device().port), d, &why)) << why;
	EXPECT_EQ(d.address, "127.0.0.1");
	EXPECT_EQ(d.port, receiver.device().port);
	EXPECT_EQ(d.name, "AirPlay receiver at 127.0.0.1");
	EXPECT_FALSE(airplay_at("127.0.0.1:9", d, &why));
	EXPECT_FALSE(airplay_at("not an address", d, &why));
}

// What was heard belongs to its session: closed and opened again meanwhile (a track of another kind,
// another output and back), the receiver is not shown the song before in the new one, whether it was
// waiting to be shown or just being sent.
TEST(AirPlayOutput, WhatWasHeardIsNotShownInTheNextSession) {
	{
		SCOPED_TRACE("still to be shown");
		fake::AirPlay receiver;
		AirPlayOutput out(to(receiver));
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		out.now_heard({"Before", "Band", "Album", 0, 10});         // (nothing plays yet: it waits)
		out.close();
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		ASSERT_TRUE(write_all(out, counted(44100, 1)));
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 4; }, 5000));
		EXPECT_EQ(receiver.shown(), std::vector<std::string>{});
	}
	{
		SCOPED_TRACE("being sent");
		fake::AirPlay receiver;
		std::atomic<int> at_it{0};
		std::atomic<bool> go{false};
		AirPlayOutput::Options options = to(receiver);
		options.before_showing = [&] {
			if (at_it++ == 0)
				for (int i = 0; i < 5000 && !go; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
		};
		AirPlayOutput out(options);
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		out.now_heard({"Before", "Band", "Album", 0, 10});
		ASSERT_TRUE(write_all(out, counted(44100, 1)));
		ASSERT_TRUE(wait_for([&] { return at_it > 0; }, 5000));
		out.close();
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		ASSERT_TRUE(write_all(out, counted(44100 * 2, 1)));
		go = true;
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 4; }, 5000));
		EXPECT_EQ(receiver.shown(), std::vector<std::string>{});
		out.now_heard({"Now", "Band", "Album", 0, 10});            // and the new one's own is
		ASSERT_TRUE(wait_for([&] { return receiver.shown().size() >= 2; }, 5000));
		EXPECT_EQ(receiver.shown()[0].substr(0, 14), "Now|Band|Album");
		out.close();
		EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
	}
}

// Sessions one after the other while the receiver is slow to answer what goes on beside the music: no
// order meets a connection that is being replaced under it (the thread sanitizer looks at this one).
TEST(AirPlayOutput, SessionsReplacedWhileOrdersAreOnTheirWay) {
	fake::AirPlayWays ways;
	ways.slow_orders_ms = 40;
	fake::AirPlay receiver(ways);
	AirPlayOutput::Options options = to(receiver);
	options.keep_alive_ms = 1;
	AirPlayOutput out(options);
	for (int i = 0; i < 12; ++i) {
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why << " (" << i << ")";
		out.now_heard({"Song " + std::to_string(i), "Band", "Album", 0, 10});
		ASSERT_TRUE(write_all(out, counted(44100, 1)));
		std::this_thread::sleep_for(std::chrono::milliseconds(20 + 37 * (i % 5)));
		EXPECT_FALSE(out.failed()) << out.last_error();
		out.close();
	}
	EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
}

// Through the player: a track at another rate, resampled to what AirPlay carries, and the
// session's place where the receiver is.
// What is heard goes to the receiver's display (`md` in what it says of itself: 0 the names, 2
// the place), once it is heard there: the names as DMAP, where the track is in the stream's RTP
// times. An AV receiver showed nothing while it played by AirPlay (2026-12-13).
TEST(AirPlayOutput, WhatIsHeardIsShownOnTheReceiver) {
	const auto split = [](const std::string& progress) {
		// "progress START/NOW/END @RTP"
		uint32_t s = 0, c = 0, e = 0;
		std::sscanf(progress.c_str(), "progress %u/%u/%u", &s, &c, &e);
		return std::array<uint32_t, 3>{s, c, e};
	};
	{
		fake::AirPlay receiver;                      // it says nothing of what it shows: both are sent
		AirPlayOutput out(to(receiver));
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		out.now_heard({"Song", "Band", "Album", 0, 10});     // before anything was heard: shown at its first frame
		ASSERT_TRUE(write_all(out, counted(44100 * 2, 1)));
		ASSERT_TRUE(wait_for([&] { return receiver.shown().size() >= 2; }, 5000));
		const uint32_t base = receiver.base();
		std::vector<std::string> shown = receiver.shown();
		EXPECT_EQ(shown[0], "Song|Band|Album @" + std::to_string(base));
		EXPECT_EQ(shown[1], "progress " + std::to_string(base) + "/" + std::to_string(base) + "/" + std::to_string(base + 441000) + " @" + std::to_string(base));
		// Another track while the run plays, five seconds into it: where it is now, five seconds
		// after where it began.
		ASSERT_TRUE(wait_for([&] { return out.played_bytes() > 44100 * 4 / 2; }, 5000));
		out.now_heard({"Other", "Band", "Album", 5, 60});
		ASSERT_TRUE(wait_for([&] { return receiver.shown().size() >= 4; }, 5000));
		shown = receiver.shown();
		EXPECT_EQ(shown[2].substr(0, shown[2].find(" @")), "Other|Band|Album");
		const auto [start, now, end] = split(shown[3]);
		EXPECT_GE(now - start, 5u * 44100) << shown[3];
		EXPECT_LT(now - start, 5u * 44100 + 44100 / 10) << shown[3];
		EXPECT_EQ(end - start, 60u * 44100) << shown[3];
		EXPECT_GT(now - base, 44100u / 2) << "where it is, not where the run began: " << shown[3];
		out.close();
		EXPECT_TRUE(receiver.faults().empty()) << receiver.faults()[0];
	}
	{
		fake::AirPlayWays ways;
		ways.txt.push_back("md=1");                   // pictures only: neither names nor the place
		fake::AirPlay receiver(ways);
		AirPlayOutput out(to(receiver));
		std::string why;
		ASSERT_TRUE(out.open(pcm16(), &why)) << why;
		out.now_heard({"Song", "Band", "Album", 0, 10});
		ASSERT_TRUE(write_all(out, counted(44100, 1)));
		out.finish();
		ASSERT_TRUE(wait_for([&] { return out.finished(); }, 5000));
		out.close();
		EXPECT_TRUE(receiver.shown().empty()) << receiver.shown()[0];
	}
}

TEST(AirPlayOutput, AsTheOutputOfASession) {
	fake::AirPlay receiver;
	QueueItem item;
	std::vector<int16_t> music = counted(44100 * 2, 9);
	Bytes bytes(music.size() * 2);
	std::memcpy(bytes.data(), music.data(), bytes.size());
	item.ref = {test_files::write_file("airplay.wav", test_files::wav(2, 44100, 16, bytes))};
	item.title = "Counted";
	std::mutex mutex;
	std::vector<std::string> errors;
	SessionEvents on;
	on.on_error = [&](const std::string& e) {
		std::lock_guard lock(mutex);
		errors.push_back(e);
	};
	{
		Session session(std::make_unique<AirPlayOutput>(to(receiver)), on);
		session.play({item});
		ASSERT_TRUE(wait_for([&] { return session.state().playing; }, 8000));
		ASSERT_TRUE(wait_for([&] { return session.state().position > 0.5; }, 8000));
		EXPECT_NE(session.state().now.output_path.find("by AirPlay"), std::string::npos) << session.state().now.output_path;
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 8000));
	}
	{
		std::lock_guard lock(mutex);
		EXPECT_TRUE(errors.empty()) << errors[0];
	}
	const std::vector<std::pair<int16_t, int16_t>> heard = music_of(receiver.heard());
	ASSERT_EQ(heard.size(), music.size() / 2);
	for (size_t i = 0; i < heard.size(); ++i) ASSERT_EQ(heard[i], std::make_pair(music[i * 2], music[i * 2 + 1])) << "frame " << i;
}
