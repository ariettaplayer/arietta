// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// How a format is played on devices of different abilities.
#include <gtest/gtest.h>

#include "engine/device_caps.h"

using namespace arietta;

namespace {

AudioFormat pcm(uint32_t rate, unsigned bits) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = 2;
	f.pcm = bits == 16 ? PcmFormat::S16 : PcmFormat::S32;
	f.bits = bits;
	return f;
}
AudioFormat dsd(unsigned multiple) {
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.rate = 44100u * multiple;
	f.channels = 2;
	f.bits = 1;
	return f;
}

// A good DAC: every rate, 32 bits, native DSD up to DSD256.
DeviceCaps dac() {
	DeviceCaps c;
	c.rates = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
	c.max_bits = 32;
	c.dsd_rates = {2822400, 5644800, 11289600};
	return c;
}
// A chip on a mainboard as many are: 16 bits, 44.1 and 48 kHz.
DeviceCaps onboard() {
	DeviceCaps c;
	c.rates = {44100, 48000};
	c.max_bits = 16;
	return c;
}
// A sound system left at its defaults: 48 kHz only, on a 24-bit device.
DeviceCaps fixed48() {
	DeviceCaps c;
	c.rates = {48000};
	c.max_bits = 24;
	return c;
}

bool untouched(const PlaybackPlan& p) { return !p.native_dsd && p.dsd_pcm_rate == 0 && p.rate == 0 && p.bits == 0; }

}  // namespace

TEST(DeviceCaps, BestRate) {
	const std::vector<uint32_t> all = dac().rates;
	EXPECT_EQ(best_rate(44100, all), 44100u);
	EXPECT_EQ(best_rate(96000, all), 96000u);
	EXPECT_EQ(best_rate(22050, all), 44100u);                    // the lowest that loses nothing
	EXPECT_EQ(best_rate(705600, all), 384000u);                  // nothing is high enough: the highest
	EXPECT_EQ(best_rate(44100, {48000}), 48000u);
	EXPECT_EQ(best_rate(96000, {44100, 48000}), 48000u);
	EXPECT_EQ(best_rate(88200, {44100, 48000}), 48000u);         // more of the band than 44.1 kHz would keep
	EXPECT_EQ(best_rate(44100, {48000, 96000, 192000}), 48000u);
	EXPECT_EQ(best_rate(44100, {}), 0u);
}

TEST(DeviceCaps, WhereUpsamplingGoes) {
	const std::vector<uint32_t> dac = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
	EXPECT_EQ(upsample_target(44100, dac), 352800u);        // eight times: the highest that is a power of two times it
	EXPECT_EQ(upsample_target(48000, dac), 384000u);
	EXPECT_EQ(upsample_target(96000, dac), 384000u);
	EXPECT_EQ(upsample_target(176400, dac), 352800u);
	EXPECT_EQ(upsample_target(352800, dac), 0u);            // nothing above it
	EXPECT_EQ(upsample_target(32000, dac), 0u);             // nothing that is a power of two times it
	EXPECT_EQ(upsample_target(44100, {44100, 48000}), 0u);
	EXPECT_EQ(upsample_target(44100, {}), 0u);              // nothing known: nothing done
	EXPECT_EQ(upsample_target(22050, dac), 352800u);        // sixteen times at most
	EXPECT_EQ(upsample_target(11025, dac), 176400u);
}

TEST(DeviceCaps, TheRateUpsamplingGoesToIsTheListenersChoice) {
	const std::vector<uint32_t> dac = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
	// At most so many times the file's rate.
	UpsampleTo twice;
	twice.times = 2;
	EXPECT_EQ(upsample_target(44100, dac, twice), 88200u);
	EXPECT_EQ(upsample_target(48000, dac, twice), 96000u);
	EXPECT_EQ(upsample_target(96000, dac, twice), 192000u);
	UpsampleTo four;
	four.times = 4;
	EXPECT_EQ(upsample_target(44100, dac, four), 176400u);
	EXPECT_EQ(upsample_target(192000, dac, four), 768000u);
	// At most a rate: up to 192 kHz, whatever the file's.
	UpsampleTo to192;
	to192.highest_hz = 192000;
	EXPECT_EQ(upsample_target(44100, dac, to192), 176400u);
	EXPECT_EQ(upsample_target(48000, dac, to192), 192000u);
	EXPECT_EQ(upsample_target(96000, dac, to192), 192000u);
	EXPECT_EQ(upsample_target(192000, dac, to192), 0u);           // nothing higher within it
	// Rates of the other family too: 44.1 kHz to 192 kHz rather than 176.4.
	UpsampleTo any = to192;
	any.any_rate = true;
	EXPECT_EQ(upsample_target(44100, dac, any), 192000u);
	EXPECT_EQ(upsample_target(32000, dac, any), 192000u);
	EXPECT_EQ(upsample_target(32000, dac, to192), 0u);            // no power of two times it but 128 kHz, which it lacks
	UpsampleTo any_four;
	any_four.times = 4;
	any_four.any_rate = true;
	EXPECT_EQ(upsample_target(44100, dac, any_four), 176400u);    // 192 kHz is more than four times 44.1
	// One rate for everything: only up, and only where the device has it.
	UpsampleTo exactly;
	exactly.exactly_hz = 192000;
	EXPECT_EQ(upsample_target(44100, dac, exactly), 192000u);
	EXPECT_EQ(upsample_target(96000, dac, exactly), 192000u);
	EXPECT_EQ(upsample_target(192000, dac, exactly), 0u);
	EXPECT_EQ(upsample_target(352800, dac, exactly), 0u);         // never down
	EXPECT_EQ(upsample_target(44100, {44100, 96000}, exactly), 0u);
	// The usual choice is the one there was.
	EXPECT_TRUE(UpsampleTo{}.usual());
	EXPECT_EQ(upsample_target(44100, dac, {}), 705600u);
	EXPECT_EQ(upsample_target(44100, dac), 705600u);
	// From the command line's words.
	UpsampleTo got;
	EXPECT_TRUE(parse_upsample_to("highest", got));
	EXPECT_TRUE(got.usual());
	EXPECT_TRUE(parse_upsample_to("4x", got));
	EXPECT_EQ(got, four);
	EXPECT_TRUE(parse_upsample_to("192000", got));
	EXPECT_EQ(got, to192);
	EXPECT_TRUE(parse_upsample_to("192k,any", got));
	EXPECT_EQ(got, any);
	EXPECT_TRUE(parse_upsample_to("4x,any", got));
	EXPECT_EQ(got, any_four);
	EXPECT_TRUE(parse_upsample_to("=192000", got));
	EXPECT_EQ(got, exactly);
	EXPECT_TRUE(parse_upsample_to("=176.4k", got));
	EXPECT_EQ(got.exactly_hz, 176400u);
	for (const char* wrong : {"", "3x", "fast", "192 kHz", "=", "100", "192000,all", "=192k,any", "nan", "=nank"}) EXPECT_FALSE(parse_upsample_to(wrong, got)) << wrong;
	// The words to keep a choice by, read back as the same choice.
	for (const char* words : {"highest", "highest,any", "2x", "16x,any", "192k", "176.4k,any", "=192k", "=352.8k", "=11.025k"}) {
		UpsampleTo to;
		ASSERT_TRUE(parse_upsample_to(words, to)) << words;
		EXPECT_EQ(upsample_to_text(to), words);
		UpsampleTo back;
		EXPECT_TRUE(parse_upsample_to(upsample_to_text(to), back)) << words;
		EXPECT_EQ(back, to) << words;
	}
	EXPECT_EQ(upsample_to_text(UpsampleTo{}), "highest");
	EXPECT_EQ(upsample_to_text(UpsampleTo{0, 96000, true, 0}), "96k,any");
}


// DSD made into PCM goes at the highest rate the device has, or at the most that this device is to get of it (a player
// on the network whose own word nobody has); PCM files are not touched by that.
TEST(DeviceCaps, TheMostADeviceGetsOfDsdMadeIntoPcm) {
	DeviceCaps player = dac();
	player.dsd_rates.clear();
	EXPECT_EQ(plan_playback(dsd(64), player).dsd_pcm_rate, 176400u);
	EXPECT_EQ(plan_playback(dsd(128), player).dsd_pcm_rate, 176400u);
	player.most_from_dsd = 96000;
	EXPECT_EQ(plan_playback(dsd(64), player).dsd_pcm_rate, 88200u);
	EXPECT_EQ(plan_playback(dsd(256), player).dsd_pcm_rate, 88200u);
	EXPECT_TRUE(untouched(plan_playback(pcm(176400, 24), player)));
	player.most_from_dsd = 48000;
	EXPECT_EQ(plan_playback(dsd(64), player).dsd_pcm_rate, 44100u);
}

TEST(DeviceCaps, WhatGoesToADeviceAsItIs) {
	EXPECT_TRUE(takes_as_it_is(dac(), pcm(44100, 16)));
	EXPECT_TRUE(takes_as_it_is(dac(), pcm(192000, 24)));
	EXPECT_TRUE(takes_as_it_is(dac(), dsd(64)));
	EXPECT_FALSE(takes_as_it_is(dac(), dsd(512)));
	DeviceCaps plain = dac();
	plain.rates = {48000};
	plain.dsd_rates.clear();
	EXPECT_FALSE(takes_as_it_is(plain, pcm(44100, 16)));
	EXPECT_FALSE(takes_as_it_is(plain, dsd(64)));
	plain.max_bits = 16;
	EXPECT_FALSE(takes_as_it_is(plain, pcm(48000, 24)));
	EXPECT_TRUE(takes_as_it_is(plain, pcm(48000, 16)));
	AudioFormat decoded = pcm(48000, 24);
	decoded.pcm = PcmFormat::F32;
	EXPECT_FALSE(takes_as_it_is(dac(), decoded)) << "it has no samples of its own";
	AudioFormat surround = pcm(48000, 16);
	surround.channels = 6;
	DeviceCaps stereo = dac();
	stereo.layouts = {{2, {Channel::FL, Channel::FR}}};
	EXPECT_FALSE(takes_as_it_is(stereo, surround));
}

TEST(DeviceCaps, AGoodDacGetsEverythingUntouched) {
	EXPECT_TRUE(untouched(plan_playback(pcm(44100, 16), dac())));
	EXPECT_TRUE(untouched(plan_playback(pcm(192000, 24), dac())));
	EXPECT_TRUE(untouched(plan_playback(pcm(96000, 32), dac())));
	EXPECT_TRUE(plan_playback(dsd(64), dac()).native_dsd);
	EXPECT_TRUE(plan_playback(dsd(256), dac()).native_dsd);
	// DSD512 is beyond it: converted to PCM at the usual rate, which it has.
	const PlaybackPlan p = plan_playback(dsd(512), dac());
	EXPECT_FALSE(p.native_dsd);
	EXPECT_EQ(p.dsd_pcm_rate, 176400u);
	EXPECT_EQ(p.rate, 0u);
	EXPECT_EQ(p.bits, 0u);
}

// What a device takes alone and not together (DeviceCaps::refusals): only the audio it concerns
// goes by it.
TEST(DeviceCaps, WhatDoesNotGoTogether) {
	EXPECT_EQ(least_bits(pcm(44100, 16), false), 16u);
	EXPECT_EQ(least_bits(pcm(44100, 24), false), 24u);
	EXPECT_EQ(least_bits(pcm(44100, 32), false), 32u);
	AudioFormat floating = pcm(44100, 32);
	floating.pcm = PcmFormat::F32;
	EXPECT_EQ(least_bits(floating, true), 16u);
	EXPECT_EQ(least_bits(floating, false), 24u);

	DeviceCaps c = onboard();
	c.max_bits = 24;
	c.rates = {44100, 48000, 96000};
	EXPECT_EQ(c.for_audio(24, 2).rates, c.rates);
	c.refusals = {{24, 2, 44100}, {24, 2, 48000}, {16, 6, 44100}, {16, 6, 96000}, {24, 6, 48000}};
	EXPECT_FALSE(c.refuses(16, 2, 44100));
	EXPECT_TRUE(c.refuses(24, 2, 44100) && c.refuses(32, 2, 44100));
	EXPECT_EQ(c.for_audio(16, 2).rates, c.rates);
	EXPECT_EQ(c.for_audio(24, 2).rates, (std::vector<uint32_t>{96000}));
	EXPECT_EQ(c.for_audio(24, 2).max_bits, 24u);
	EXPECT_EQ(c.for_audio(16, 6).rates, (std::vector<uint32_t>{48000}));
	EXPECT_EQ(c.for_audio(24, 6).rates, (std::vector<uint32_t>{48000}));      // at no rate in 24 bits: in 16
	EXPECT_EQ(c.for_audio(24, 6).max_bits, 16u);
	c.refusals = {{16, 8, 44100}, {16, 8, 48000}, {16, 8, 96000}};
	EXPECT_TRUE(c.for_audio(24, 8).rates.empty());
}

TEST(DeviceCaps, AnOnboardChip) {
	EXPECT_TRUE(untouched(plan_playback(pcm(44100, 16), onboard())));
	PlaybackPlan p = plan_playback(pcm(44100, 24), onboard());
	EXPECT_EQ(p.rate, 0u);
	EXPECT_EQ(p.bits, 16u);
	p = plan_playback(pcm(96000, 24), onboard());
	EXPECT_EQ(p.rate, 48000u);
	EXPECT_EQ(p.bits, 16u);
	// DSD64: no native DSD. Converted straight to 44.1 kHz (176.4 and 88.2 kHz are not there), then to 16 bits.
	p = plan_playback(dsd(64), onboard());
	EXPECT_FALSE(p.native_dsd);
	EXPECT_EQ(p.dsd_pcm_rate, 44100u);
	EXPECT_EQ(p.rate, 0u);
	EXPECT_EQ(p.bits, 16u);
}

TEST(DeviceCaps, ASoundSystemFixedAt48k) {
	PlaybackPlan p = plan_playback(pcm(44100, 16), fixed48());
	EXPECT_EQ(p.rate, 48000u);
	EXPECT_EQ(p.bits, 0u);                                       // 16 bits fit into 24
	EXPECT_TRUE(untouched(plan_playback(pcm(48000, 24), fixed48())));
	// DSD64: none of 176.4, 88.2, 44.1 kHz. Converted as usual, then resampled to 48 kHz.
	p = plan_playback(dsd(64), fixed48());
	EXPECT_EQ(p.dsd_pcm_rate, 0u);
	EXPECT_EQ(p.rate, 48000u);
	EXPECT_EQ(p.bits, 0u);
}

TEST(DeviceCaps, NothingKnownChangesNothing) {
	EXPECT_TRUE(untouched(plan_playback(pcm(44100, 24), DeviceCaps{})));
	EXPECT_TRUE(untouched(plan_playback(dsd(64), DeviceCaps{})));
}
