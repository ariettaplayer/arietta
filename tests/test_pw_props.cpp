// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What a node's Props objects say of its volume (pw_graph.h), on objects of the shape PipeWire
// gives: a sound card's sink answers with two, its volumes and then the card's details.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/utils/type.h>

#include "engine/pw_capture.h"
#include "engine/pw_graph.h"
#include "engine/pw_output.h"

#include <pipewire/pipewire.h>

using namespace arietta;

namespace {

std::vector<uint8_t> volumes(float volume, std::vector<float> channel, std::vector<float> soft, bool mute = false, bool soft_mute = false) {
	std::vector<uint8_t> buffer(4096);
	spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer.data(), (uint32_t)buffer.size());
	spa_pod_frame f;
	spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	spa_pod_builder_prop(&b, SPA_PROP_volume, 0);
	spa_pod_builder_float(&b, volume);
	spa_pod_builder_prop(&b, SPA_PROP_mute, 0);
	spa_pod_builder_bool(&b, mute);
	spa_pod_builder_prop(&b, SPA_PROP_channelVolumes, 0);
	spa_pod_builder_array(&b, sizeof(float), SPA_TYPE_Float, (uint32_t)channel.size(), channel.data());
	spa_pod_builder_prop(&b, SPA_PROP_softMute, 0);
	spa_pod_builder_bool(&b, soft_mute);
	spa_pod_builder_prop(&b, SPA_PROP_softVolumes, 0);
	spa_pod_builder_array(&b, sizeof(float), SPA_TYPE_Float, (uint32_t)soft.size(), soft.data());
	spa_pod_builder_pop(&b, &f);
	buffer.resize(b.state.offset);
	return buffer;
}

// The card's details, as an ALSA sink gives them in a Props object of their own.
std::vector<uint8_t> details() {
	std::vector<uint8_t> buffer(4096);
	spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer.data(), (uint32_t)buffer.size());
	spa_pod_frame f;
	spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	spa_pod_builder_prop(&b, SPA_PROP_device, 0);
	spa_pod_builder_string(&b, "hw:2");
	spa_pod_builder_prop(&b, SPA_PROP_deviceName, 0);
	spa_pod_builder_string(&b, "USB Audio");
	spa_pod_builder_prop(&b, SPA_PROP_cardName, 0);
	spa_pod_builder_string(&b, "Some USB Audio");
	spa_pod_builder_prop(&b, SPA_PROP_latencyOffsetNsec, 0);
	spa_pod_builder_long(&b, 0);
	spa_pod_builder_pop(&b, &f);
	buffer.resize(b.state.offset);
	return buffer;
}

const spa_pod* pod(const std::vector<uint8_t>& bytes) { return reinterpret_cast<const spa_pod*>(bytes.data()); }

// The parameters of a node's converter as PipeWire 1.6 lists them.
std::vector<uint8_t> converter(int noise, const char* method, const char* graph, const char* graph_key = "audioconvert.filter-graph") {
	std::vector<uint8_t> buffer(4096);
	spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer.data(), (uint32_t)buffer.size());
	spa_pod_frame f, params;
	spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	spa_pod_builder_prop(&b, SPA_PROP_params, 0);
	spa_pod_builder_push_struct(&b, &params);
	spa_pod_builder_string(&b, "channelmix.normalize");
	spa_pod_builder_bool(&b, false);
	spa_pod_builder_string(&b, "dither.noise");
	spa_pod_builder_int(&b, noise);
	spa_pod_builder_string(&b, "dither.method");
	spa_pod_builder_string(&b, method);
	spa_pod_builder_string(&b, "audioconvert.filter-graph.disable");
	spa_pod_builder_bool(&b, false);
	spa_pod_builder_string(&b, graph_key);
	spa_pod_builder_string(&b, graph);
	spa_pod_builder_pop(&b, &params);
	spa_pod_builder_pop(&b, &f);
	buffer.resize(b.state.offset);
	return buffer;
}

}  // namespace

TEST(PwProps, WhatAConverterIsSetToDo) {
	ConverterProps c;
	EXPECT_FALSE(read_converter_props(pod(volumes(1.0f, {1.0f}, {1.0f})), c));
	EXPECT_FALSE(read_converter_props(pod(details()), c));
	ASSERT_TRUE(read_converter_props(pod(converter(0, "none", "")), c));
	EXPECT_EQ(c.noise_bits, 0);
	EXPECT_EQ(c.dither, "");
	EXPECT_FALSE(c.filters);
	ASSERT_TRUE(read_converter_props(pod(converter(2, "none", "")), c));
	EXPECT_EQ(c.noise_bits, 2);
	ASSERT_TRUE(read_converter_props(pod(converter(0, "shaped5", "")), c));
	EXPECT_EQ(c.noise_bits, 0);
	EXPECT_EQ(c.dither, "shaped5");
	ASSERT_TRUE(read_converter_props(pod(converter(0, "none", "{ nodes = [] }")), c));
	EXPECT_TRUE(c.filters);
	ASSERT_TRUE(read_converter_props(pod(converter(0, "none", "{ nodes = [] }", "audioconvert.filter-graph.0")), c));
	EXPECT_TRUE(c.filters);
}

TEST(PwProps, AnAlsaDeviceThatEncodes) {
	EXPECT_EQ(alsa_encoder("a52:0,3"), "Dolby Digital");
	EXPECT_EQ(alsa_encoder("plug:'a52:CARD=PCH'"), "Dolby Digital");
	EXPECT_EQ(alsa_encoder("a52"), "Dolby Digital");
	EXPECT_EQ(alsa_encoder("dca:CARD=PCH,DEV=0"), "DTS");
	EXPECT_EQ(alsa_encoder("dcahdmi:0"), "DTS");
	EXPECT_EQ(alsa_encoder("hw:2"), "");
	EXPECT_EQ(alsa_encoder("front:CARD=ba52,DEV=0"), "");
	EXPECT_EQ(alsa_encoder("hw:CARD=a52x"), "");
}

// Native DSD to the default output, whose link has gone: given up after half a second of playing without one, and
// not for a move from one DAC to another nor for a pause, however long.
TEST(PwOutput, DsdThatLeadsNowhereIsGivenUp) {
	LostLink link;
	EXPECT_FALSE(link.given_up(true, true, 1000));
	EXPECT_FALSE(link.given_up(false, true, 1200));
	EXPECT_FALSE(link.given_up(false, true, 1600));
	EXPECT_FALSE(link.given_up(true, true, 1650));        // linked again: another DAC
	EXPECT_FALSE(link.given_up(false, true, 1700));
	EXPECT_FALSE(link.given_up(false, false, 2100));      // paused
	EXPECT_FALSE(link.given_up(false, false, 90000));
	EXPECT_FALSE(link.given_up(false, true, 90100));
	EXPECT_TRUE(link.given_up(false, true, 90600));
}

TEST(PwProps, AnObjectThatNamesNoVolumeSaysNothingOfIt) {
	// A USB DAC whose volume PipeWire applies in software (no control of the card it can use):
	// what was set and the soft volumes alike, then the card's details. Read in the order they
	// come, the volume stays what the first said (the details made it 1.0 until 2026-12-11).
	const std::vector<uint8_t> first = volumes(1.0f, {0.456541f, 0.456541f}, {0.456541f, 0.456541f}), second = details();
	VolumeProps v;
	for (const auto* object : {&first, &second}) read_volume_props(pod(*object), v);
	EXPECT_NEAR(v.soft_min, 0.456541, 1e-6);
	EXPECT_NEAR(v.soft_max, 0.456541, 1e-6);
	EXPECT_NEAR(v.channel_min, 0.456541, 1e-6);
	EXPECT_NEAR(v.hard_min, 1.0, 1e-6);           // nothing of it by the card's own control
	EXPECT_TRUE(v.have_soft);
	VolumeProps untouched;
	untouched.soft_min = 0.25;
	EXPECT_FALSE(read_volume_props(pod(second), untouched));
	EXPECT_EQ(untouched.soft_min, 0.25);
	EXPECT_FALSE(read_volume_props(nullptr, untouched));
}

TEST(PwProps, WhatTheCardsOwnControlDoes) {
	// Half set, all of it by the card's control (soft 1.0); one channel lower in software; the
	// volume for all channels times each; muted by the card, or in software.
	VolumeProps v;
	ASSERT_TRUE(read_volume_props(pod(volumes(1.0f, {0.5f, 0.5f}, {1.0f, 1.0f})), v));
	EXPECT_NEAR(v.soft_min, 1.0, 1e-6);
	EXPECT_NEAR(v.hard_min, 0.5, 1e-6);
	ASSERT_TRUE(read_volume_props(pod(volumes(0.5f, {1.0f, 0.25f}, {1.0f, 0.5f})), v));
	EXPECT_NEAR(v.channel_min, 0.125, 1e-6);
	EXPECT_NEAR(v.channel_max, 0.5, 1e-6);
	EXPECT_NEAR(v.soft_min, 0.25, 1e-6);
	EXPECT_NEAR(v.hard_min, 0.5, 1e-6);
	EXPECT_NEAR(v.hard_max, 1.0, 1e-6);
	ASSERT_TRUE(read_volume_props(pod(volumes(1.0f, {1.0f, 1.0f}, {1.0f, 1.0f}, true, false)), v));
	EXPECT_TRUE(v.muted);
	EXPECT_TRUE(v.hard_muted);
	ASSERT_TRUE(read_volume_props(pod(volumes(1.0f, {1.0f, 1.0f}, {1.0f, 1.0f}, true, true)), v));
	EXPECT_TRUE(v.muted);
	EXPECT_FALSE(v.hard_muted);
}

namespace arietta {

TEST(PwOutput, DelayUsesGraphTicksAndStreamFrames) {
	pw_time t{};
	t.rate = {1, 48000};
	t.delay = 16800;    // 350 ms to a slow device
	t.queued = 4410;    // 100 ms of 44.1 kHz audio
	t.buffered = 441;   // 10 ms in the raw converter
	EXPECT_NEAR(pw_playback_delay_us(t, 44100, false, 0), 460000, 1);
	EXPECT_NEAR(pw_playback_delay_us(t, 44100, false, 3528), 540000, 1);
	t.delay = -1;
	EXPECT_NEAR(pw_playback_delay_us(t, 44100, false, 0), 110000, 1);
	// Native DSD uses groups of packed samples and has no raw converter.
	EXPECT_NEAR(pw_playback_delay_us(t, 88200, true, 882), 60000, 1);
}

// The ordinary null sink refuses ProcessLatency. Publish a sink that tells
// the graph how long a frame takes to play after it reaches its input.
TEST(PwOutput, WaitsForDelayedSink) {
	if (!std::getenv("ARIETTA_PRIVATE_PW_TEST")) GTEST_SKIP() << "needs the private server of pw_integration.py";
	using Clock = std::chrono::steady_clock;
	pw_init(nullptr, nullptr);
	struct Sink {
		pw_thread_loop* loop = pw_thread_loop_new("arietta-test-delay", nullptr);
		pw_stream* stream = nullptr;
		Clock::time_point last{};
		int32_t frames = 0;
		uint32_t block = 0;
		bool exact = true;
		~Sink() {
			if (loop) pw_thread_loop_stop(loop);
			if (stream) pw_stream_destroy(stream);
			if (loop) pw_thread_loop_destroy(loop);
		}
	};
	pw_stream_events events{};
	events.version = PW_VERSION_STREAM_EVENTS;
	events.state_changed = [](void* data, pw_stream_state, pw_stream_state, const char*) {
		pw_thread_loop_signal(static_cast<Sink*>(data)->loop, false);
	};
	events.process = [](void* data) {
		auto& sink = *static_cast<Sink*>(data);
		auto* b = pw_stream_dequeue_buffer(sink.stream);
		if (!b) return;
		const auto& d = b->buffer->datas[0];
		if (d.data && d.chunk && d.chunk->offset <= d.maxsize && d.chunk->size <= d.maxsize - d.chunk->offset) {
			const auto* s = reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(d.data) + d.chunk->offset);
			uint32_t end = 0;
			for (uint32_t i = 0; i < d.chunk->size / 8; ++i) {
				if (!s[2 * i] && !s[2 * i + 1]) continue;
				end = i + 1;
				const auto expected = ++sink.frames * 256;
				if (s[2 * i] != expected || s[2 * i + 1] != -expected) sink.exact = false;
			}
			if (end) {
				sink.block = d.chunk->size / 8;
				sink.last = Clock::now() + std::chrono::nanoseconds(end * 1000000000LL / 48000);
			}
		}
		pw_stream_queue_buffer(sink.stream, b);
	};
	Sink sink;
	ASSERT_NE(sink.loop, nullptr);
	const char* name = "arietta-test-delayed";
	auto* props = pw_properties_new(PW_KEY_MEDIA_CLASS, "Audio/Sink", PW_KEY_NODE_NAME, name, nullptr);
	sink.stream = pw_stream_new_simple(pw_thread_loop_get_loop(sink.loop), name, props, &events, &sink);
	ASSERT_NE(sink.stream, nullptr);
	uint8_t buf[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(buf, sizeof buf);
	spa_audio_info_raw raw{};
	raw.format = SPA_AUDIO_FORMAT_S32_LE;
	raw.rate = 48000;
	raw.channels = 2;
	raw.position[0] = SPA_AUDIO_CHANNEL_FL;
	raw.position[1] = SPA_AUDIO_CHANNEL_FR;
	spa_latency_info latency{};
	latency.direction = SPA_DIRECTION_INPUT;
	latency.min_ns = latency.max_ns = 350000000;
	const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &raw),
	                           spa_latency_build(&builder, SPA_PARAM_Latency, &latency)};
	ASSERT_GE(pw_stream_connect(sink.stream, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_MAP_BUFFERS, params, 2), 0);
	ASSERT_EQ(pw_thread_loop_start(sink.loop), 0);
	pw_thread_loop_lock(sink.loop);
	const bool ready = wait_on_loop(sink.loop, [&] { return pw_stream_get_state(sink.stream, nullptr) >= PW_STREAM_STATE_PAUSED; }, 3);
	pw_thread_loop_unlock(sink.loop);
	ASSERT_TRUE(ready);

	PwOutput out(name);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	f.channels = 2;
	f.rate = 48000;
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	constexpr int frames = 24000;   // 3520 frames (73 ms) in the final 4096-frame buffer
	std::vector<int32_t> samples;
	for (int i = 1; i <= frames; ++i) {
		samples.push_back(i * 256);
		samples.push_back(-i * 256);
	}
	const std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(int32_t), abort));
	out.finish();
	const auto deadline = Clock::now() + std::chrono::seconds(5);
	while (!out.finished() && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	const auto finished = Clock::now();
	ASSERT_FALSE(out.failed()) << out.last_error();
	ASSERT_LT(finished, deadline);
	pw_thread_loop_lock(sink.loop);
	const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(finished - sink.last);
	EXPECT_TRUE(sink.exact);
	EXPECT_EQ(sink.frames, frames);
	EXPECT_EQ(sink.block, 4096u);
	pw_thread_loop_unlock(sink.loop);
	std::cout << "Delay after last frame: " << waited.count() << " ms\n";
	EXPECT_GE(waited.count(), 350);
}

// Run by pw_integration.py, which records the private sink and checks every frame.
TEST(PwOutput, MoreAudioAfterFinish) {
	if (!std::getenv("ARIETTA_PRIVATE_PW_TEST")) GTEST_SKIP() << "needs the private server of pw_integration.py";
	PwOutput out("arietta-test-sink");
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	f.channels = 2;
	f.rate = 48000;
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	const std::atomic<bool> abort{false};
	int32_t frame = 0;
	const auto write = [&](int n) {
		std::vector<int32_t> samples;
		for (int i = 0; i < n; ++i) {
			samples.push_back(++frame * 256);
			samples.push_back(-frame * 256);
		}
		return out.write(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(int32_t), abort);
	};
	const auto wait = [&](auto ready) {
		for (int i = 0; i < 1000 && !ready() && !out.failed(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		return ready() && !out.failed();
	};
	ASSERT_TRUE(write(12000));
	out.finish();
	ASSERT_TRUE(wait([&] { return out.played_bytes() == out.written_bytes(); })) << out.last_error();
	EXPECT_FALSE(out.finished());   // the ring just emptied, the device still has its delay
	ASSERT_TRUE(write(12000));      // more while that delay is being waited out
	out.finish();
	ASSERT_TRUE(wait([&] { return out.finished(); })) << out.last_error();

	// A short final block after a completed drain. Let the callback take the
	// whole block before polling, so no poll sees a nonempty ring.
	ASSERT_TRUE(write(480));
	ASSERT_TRUE(wait([&] { return out.played_bytes() == out.written_bytes(); })) << out.last_error();
	EXPECT_FALSE(out.finished());
	out.finish();
	EXPECT_FALSE(out.finished());   // this block has its own delay
	ASSERT_TRUE(wait([&] { return out.finished(); })) << out.last_error();
}

// "Three seconds at most" for the monitor to begin recording was thirty: the loop's wait counts
// whole seconds, and it waited thirty times. A loop of its own, no server needed.
// Run by pw_integration.py, with a second silent sink there. The stream is linked to that one too
// between the look at the path and the first word: the look is made again where nothing can change
// any more, and no DSD over PCM goes out.
TEST(PwOutput, DopIsLookedAtAgainAsItBegins) {
	if (!std::getenv("ARIETTA_PRIVATE_PW_TEST")) GTEST_SKIP() << "needs the private server of pw_integration.py";
	PwOutput out("arietta-test-sink");
	out.set_dop_only(true);
	out.set_dop_trust_virtual(true);
	int looks = 0;
	out.set_before_dop([&] {
		if (++looks > 1) return;
		for (const char* side : {"FL", "FR"})
			ASSERT_EQ(std::system((std::string("pw-link arietta:output_") + side + " arietta-test-other:playback_" + side).c_str()), 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));   // (and this program has been told)
	});
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.bits = 1;
	f.channels = 2;
	f.rate = 2822400;
	std::string why;
	const bool opened = out.open(f, &why);
	EXPECT_EQ(looks, 1);
	EXPECT_FALSE(opened) << "DSD over PCM began though the stream leads to a second output by then";
	EXPECT_NE(why.find("a second one"), std::string::npos) << why;
}

TEST(PwCapture, WaitsAsLongAsItSaysAndNoLonger) {
	pw_init(nullptr, nullptr);
	pw_thread_loop* loop = pw_thread_loop_new("arietta-test-wait", nullptr);
	ASSERT_NE(loop, nullptr);
	ASSERT_EQ(pw_thread_loop_start(loop), 0);
	pw_thread_loop_lock(loop);
	const auto began = std::chrono::steady_clock::now();
	EXPECT_FALSE(wait_on_loop(loop, [] { return false; }, 0.5));
	const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
	EXPECT_GE(waited, 0.45);
	EXPECT_LT(waited, 1.0);
	EXPECT_TRUE(wait_on_loop(loop, [] { return true; }, 3.0));
	pw_thread_loop_unlock(loop);
	pw_thread_loop_stop(loop);
	pw_thread_loop_destroy(loop);
}

}  // namespace arietta
