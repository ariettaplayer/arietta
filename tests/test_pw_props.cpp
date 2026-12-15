// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What a node's Props objects say of its volume (pw_graph.h), on objects of the shape PipeWire
// gives: a sound card's sink answers with two, its volumes and then the card's details.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <vector>

#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/utils/type.h>

#include "engine/pw_capture.h"
#include "engine/pw_graph.h"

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

}  // namespace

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

// "Three seconds at most" for the monitor to begin recording was thirty: the loop's wait counts
// whole seconds, and it waited thirty times. A loop of its own, no server needed.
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
