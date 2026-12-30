// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Which loudspeaker a channel belongs to: names, what the readers report, where the channels go on
// a device, and the stage that puts them there.
#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

#include "engine/device_caps.h"
#include "engine/downmix.h"
#include "engine/dsf_source.h"
#include "engine/ffmpeg_source.h"
#include "engine/processor.h"
#include "engine/source.h"
#include "engine/signal_path.h"
#include "sacd_test_image.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;
using C = Channel;

namespace {

AudioFormat audio(uint32_t channels, ChannelLayout layout = {}, SampleKind kind = SampleKind::PCM) {
	AudioFormat f;
	f.kind = kind;
	f.rate = kind == SampleKind::DSD ? 2822400 : 48000;
	f.channels = channels;
	f.pcm = PcmFormat::S16;
	f.bits = kind == SampleKind::DSD ? 1 : 16;
	f.layout = layout;
	return f;
}

DeviceCaps device(std::vector<DeviceLayout> layouts) {
	DeviceCaps c;
	c.layouts = std::move(layouts);
	return c;
}

const ChannelLayout kStereo = {C::FL, C::FR};
const ChannelLayout k51Side = {C::FL, C::FR, C::FC, C::LFE, C::SL, C::SR};
const ChannelLayout k51Back = {C::FL, C::FR, C::FC, C::LFE, C::BL, C::BR};
const ChannelLayout k51Alsa = {C::FL, C::FR, C::BL, C::BR, C::FC, C::LFE};     // the order of ALSA's surround51
const ChannelLayout k71 = {C::FL, C::FR, C::FC, C::LFE, C::BL, C::BR, C::SL, C::SR};

std::vector<int> sources(const LayoutPlan& p) { return std::vector<int>(p.source.begin(), p.source.begin() + p.channels); }

// 16-bit samples as bytes: frame f, channel c holds 100 * (f + 1) + c.
Bytes numbered(unsigned channels, unsigned frames) {
	Bytes b;
	for (unsigned f = 0; f < frames; ++f)
		for (unsigned c = 0; c < channels; ++c) test_files::put_le(b, 100 * (f + 1) + c, 2);
	return b;
}
int sample(const Bytes& b, unsigned channels, unsigned frame, unsigned channel) {
	int16_t v;
	std::memcpy(&v, b.data() + ((size_t)frame * channels + channel) * 2, 2);
	return v;
}

// A WAV file with a channel mask (WAVE_FORMAT_EXTENSIBLE), 16-bit.
Bytes wav_with_mask(unsigned channels, uint32_t mask, const Bytes& samples) {
	Bytes f;
	test_files::put_text(f, "RIFF");
	test_files::put_le(f, 60 + samples.size(), 4);
	test_files::put_text(f, "WAVEfmt ");
	test_files::put_le(f, 40, 4);
	test_files::put_le(f, 0xFFFE, 2);
	test_files::put_le(f, channels, 2);
	test_files::put_le(f, 48000, 4);
	test_files::put_le(f, 48000ull * channels * 2, 4);
	test_files::put_le(f, channels * 2, 2);
	test_files::put_le(f, 16, 2);
	test_files::put_le(f, 22, 2);
	test_files::put_le(f, 16, 2);
	test_files::put_le(f, mask, 4);
	const uint8_t pcm_guid[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
	f.insert(f.end(), pcm_guid, pcm_guid + 16);
	test_files::put_text(f, "data");
	test_files::put_le(f, samples.size(), 4);
	f.insert(f.end(), samples.begin(), samples.end());
	return f;
}

}  // namespace

TEST(Layout, NamesAndTheUsualMeaningOfACount) {
	EXPECT_EQ(layout_name(default_layout(1), 1), "mono");
	EXPECT_EQ(layout_name(default_layout(2), 2), "stereo");
	EXPECT_EQ(layout_name(default_layout(4), 4), "quad");
	EXPECT_EQ(layout_name(default_layout(6), 6), "5.1");
	EXPECT_EQ(layout_name(default_layout(8), 8), "7.1");
	EXPECT_EQ(layout_name(k51Side, 6), "5.1");
	EXPECT_EQ(layout_name({C::FL, C::FR, C::LFE}, 3), "2.1");
	EXPECT_EQ(layout_name({C::FL, C::FR, C::TC}, 3), "FL FR TC");            // no name: the places themselves
	EXPECT_TRUE(same_speakers(k51Back, k51Alsa, 6));
	EXPECT_FALSE(same_speakers(k51Back, k51Side, 6));
	EXPECT_FALSE(same_speakers({C::FL, C::FL}, {C::FL, C::FL}, 2));          // a loudspeaker named twice is no layout
}

TEST(Layout, TheFormatSaysWhetherTheFileNamedItsLoudspeakers) {
	AudioFormat f = audio(6);
	EXPECT_FALSE(f.layout_known());
	EXPECT_EQ(f.speakers(), k51Back);
	EXPECT_EQ(f.describe(), "16-bit / 48 kHz · 6 ch (taken as 5.1)");
	f.layout = k51Side;
	EXPECT_TRUE(f.layout_known());
	EXPECT_EQ(f.describe(), "16-bit / 48 kHz · 6 ch (5.1)");
	EXPECT_EQ(audio(2).describe(), "16-bit / 48 kHz · 2 ch");
	// Another arrangement is another stream; the same one, named or assumed, is not.
	EXPECT_FALSE(audio(6, k51Side).same_stream_format(audio(6, k51Back)));
	EXPECT_TRUE(audio(6).same_stream_format(audio(6, k51Back)));
}

TEST(Layout, SurroundPairsCanBeRenamed) {
	bool ok = false;
	EXPECT_EQ(with_other_surrounds(k51Side, 6, &ok), k51Back);
	EXPECT_TRUE(ok);
	EXPECT_EQ(with_other_surrounds(k51Back, 6, &ok), k51Side);
	EXPECT_TRUE(ok);
	with_other_surrounds(k71, 8, &ok);                                       // both pairs: nothing to rename
	EXPECT_FALSE(ok);
	with_other_surrounds(kStereo, 2, &ok);
	EXPECT_FALSE(ok);
}

// ---------------------------------------------------------------------------------------------
// Where the channels go on a device

TEST(Seating, NothingKnownOrTheSameArrangement) {
	LayoutPlan p = fit_layout(audio(6, k51Side), DeviceCaps{});
	EXPECT_EQ(p.how, LayoutPlan::How::Unknown);
	EXPECT_FALSE(p.moves);
	EXPECT_EQ(p.channels, 6u);
	p = fit_layout(audio(2), device({{2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::AsIs);
	EXPECT_FALSE(p.moves);
}

TEST(Seating, TheDevicesNameForTheSurroundPair) {
	// 5.1 with side surrounds on a device that calls its only surround pair "back", same order.
	const LayoutPlan p = fit_layout(audio(6, k51Side), device({{2, kStereo}, {6, k51Back}}));
	EXPECT_EQ(p.how, LayoutPlan::How::Arranged);
	EXPECT_FALSE(p.moves);                                                   // a name changes, no channel moves
	EXPECT_EQ(p.layout, k51Back);
	EXPECT_EQ(make_arranger(audio(6, k51Side), p), nullptr);
}

TEST(Seating, TheDevicesOrder) {
	const LayoutPlan p = fit_layout(audio(6, k51Side), device({{6, k51Alsa}}));
	EXPECT_EQ(p.how, LayoutPlan::How::Arranged);
	EXPECT_TRUE(p.moves);
	EXPECT_EQ(p.layout, k51Alsa);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 1, 4, 5, 2, 3}));
}

TEST(Seating, FewerChannelsThanTheDeviceHas) {
	// Stereo on a device that only has a 5.1 arrangement: left and right, the rest silent.
	LayoutPlan p = fit_layout(audio(2), device({{6, k51Back}}));
	EXPECT_EQ(p.how, LayoutPlan::How::Placed);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 1, -1, -1, -1, -1}));
	// Five channels on 5.1: the bass channel stays silent, the surrounds take the device's name.
	p = fit_layout(audio(5, {C::FL, C::FR, C::FC, C::SL, C::SR}), device({{6, k51Back}}));
	EXPECT_EQ(p.how, LayoutPlan::How::Placed);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 1, 2, -1, 3, 4}));
	// The smallest arrangement that holds the audio is taken.
	p = fit_layout(audio(2), device({{8, k71}, {6, k51Back}, {2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::AsIs);
	EXPECT_EQ(p.channels, 2u);
	p = fit_layout(audio(6, k51Side), device({{8, k71}, {2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::Placed);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 1, 2, 3, -1, -1, 4, 5}));     // side surrounds stay at the sides
}

TEST(Seating, OneChannel) {
	LayoutPlan p = fit_layout(audio(1), device({{2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::MonoOnBoth);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 0}));
	p = fit_layout(audio(1), device({{1, {C::Mono}}, {2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::AsIs);
	p = fit_layout(audio(1), device({{6, k51Back}}));                        // left and right; not the centre: the device may have none
	EXPECT_EQ(sources(p), (std::vector<int>{0, 0, -1, -1, -1, -1}));
}

TEST(Seating, NoPlaceForAChannel) {
	const LayoutPlan p = fit_layout(audio(6, k51Side), device({{2, kStereo}}));
	EXPECT_EQ(p.how, LayoutPlan::How::NoFit);
	EXPECT_FALSE(p.moves);
	EXPECT_EQ(p.channels, 6u);                                               // the audio goes on as it is; who takes it has to mix
}

TEST(Seating, ADeviceThatNamesNoChannels) {
	const DeviceCaps studio = device({{8, {}}});
	LayoutPlan p = fit_layout(audio(2), studio);                             // stereo: the first two, by custom
	EXPECT_EQ(p.how, LayoutPlan::How::Placed);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 1, -1, -1, -1, -1, -1, -1}));
	p = fit_layout(audio(1), studio);
	EXPECT_EQ(p.how, LayoutPlan::How::MonoOnBoth);
	EXPECT_EQ(sources(p), (std::vector<int>{0, 0, -1, -1, -1, -1, -1, -1}));
	p = fit_layout(audio(8, k71), studio);                                   // as many as it has: one by one
	EXPECT_EQ(p.how, LayoutPlan::How::Unknown);
	EXPECT_FALSE(p.moves);
	p = fit_layout(audio(6, k51Side), studio);                               // six of eight: nobody knows which
	EXPECT_EQ(p.how, LayoutPlan::How::NoFit);
}

// ---------------------------------------------------------------------------------------------
// The stage that puts them there

TEST(Arranger, MovesWholeSamplesAndNothingElse) {
	const AudioFormat in = audio(6, k51Side);
	const LayoutPlan plan = fit_layout(in, device({{6, k51Alsa}}));
	auto stage = make_arranger(in, plan);
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().channels, 6u);
	EXPECT_EQ(stage->output_format().layout, k51Alsa);
	const Bytes src = numbered(6, 50);
	Bytes out;
	// in pieces that cut frames apart
	for (size_t at = 0; at < src.size(); at += 7) stage->process(src.data() + at, std::min<size_t>(7, src.size() - at), out);
	ASSERT_EQ(out.size(), src.size());
	const int from[6] = {0, 1, 4, 5, 2, 3};
	for (unsigned f = 0; f < 50; ++f)
		for (unsigned c = 0; c < 6; ++c) ASSERT_EQ(sample(out, 6, f, c), sample(src, 6, f, (unsigned)from[c])) << f << " " << c;
}

TEST(Arranger, SilentChannelsAndOneChannelOnBoth) {
	AudioFormat in = audio(2);
	auto stage = make_arranger(in, fit_layout(in, device({{6, k51Back}})));
	ASSERT_NE(stage, nullptr);
	Bytes src = numbered(2, 10), out;
	stage->process(src.data(), src.size(), out);
	ASSERT_EQ(out.size(), 10u * 6 * 2);
	for (unsigned f = 0; f < 10; ++f) {
		EXPECT_EQ(sample(out, 6, f, 0), sample(src, 2, f, 0));
		EXPECT_EQ(sample(out, 6, f, 1), sample(src, 2, f, 1));
		for (unsigned c = 2; c < 6; ++c) EXPECT_EQ(sample(out, 6, f, c), 0);
	}
	EXPECT_NE(stage->description().find("placed among the device's 6 channels"), std::string::npos) << stage->description();

	in = audio(1);
	stage = make_arranger(in, fit_layout(in, device({{2, kStereo}})));
	ASSERT_NE(stage, nullptr);
	src = numbered(1, 10);
	out.clear();
	stage->process(src.data(), src.size(), out);
	ASSERT_EQ(out.size(), 10u * 2 * 2);
	for (unsigned f = 0; f < 10; ++f) {
		EXPECT_EQ(sample(out, 2, f, 0), sample(src, 1, f, 0));
		EXPECT_EQ(sample(out, 2, f, 1), sample(src, 1, f, 0));
	}
}

TEST(Arranger, DsdStaysDsdAndSilenceIsDsdSilence) {
	const AudioFormat in = audio(2, kStereo, SampleKind::DSD);
	auto stage = make_arranger(in, fit_layout(in, device({{6, k51Back}})));
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().kind, SampleKind::DSD);
	const Bytes src = {0x11, 0x22, 0x33, 0x44};                             // two frames: one byte per channel
	Bytes out;
	stage->process(src.data(), src.size(), out);
	EXPECT_EQ(out, (Bytes{0x11, 0x22, 0x69, 0x69, 0x69, 0x69, 0x33, 0x44, 0x69, 0x69, 0x69, 0x69}));
}

// ---------------------------------------------------------------------------------------------
// Mixing down, for a device that lacks loudspeakers

TEST(Downmix, FivePointOneToStereo) {
	const MixMatrix m = mix_matrix(k51Side, 6, kStereo, 2);
	ASSERT_TRUE(m.valid());
	// Left = left + centre and left surround at -3 dB; the bass effects channel is left out. All of
	// it lowered by 1 + 0.7071 + 0.7071 = 2.414 (7.7 dB), so that three channels at full scale cannot clip.
	const double s = 1.0 / (1.0 + 2 * 0.70710678118654752);
	const double want[2][6] = {{s, 0, 0.70710678118654752 * s, 0, 0.70710678118654752 * s, 0}, {0, s, 0.70710678118654752 * s, 0, 0, 0.70710678118654752 * s}};
	for (uint32_t o = 0; o < 2; ++o)
		for (uint32_t i = 0; i < 6; ++i) EXPECT_NEAR(m.at(o, i), want[o][i], 1e-12) << o << " " << i;
	EXPECT_NEAR(m.lowered_db, 7.656, 0.001);
	EXPECT_TRUE(m.lfe_dropped);
	// Surrounds called "back" are the same loudspeakers for this purpose.
	const MixMatrix back = mix_matrix(k51Back, 6, kStereo, 2);
	for (uint32_t o = 0; o < 2; ++o)
		for (uint32_t i = 0; i < 6; ++i) EXPECT_NEAR(back.at(o, i), want[o][i], 1e-12);
}

// Other levels than the usual: the centre and the surrounds at what the listener chose, the
// surrounds left out, the bass channel mixed in where it has no loudspeaker (and left alone where
// it has one).
TEST(Downmix, TheListenersLevels) {
	MixLevels levels;
	levels.centre_db = -4.5;
	levels.surround_db = -6;
	MixMatrix m = mix_matrix(k51Side, 6, kStereo, 2, levels);
	ASSERT_TRUE(m.valid());
	const double c = 0.59460355750136054, sur = 0.5, s = 1.0 / (1.0 + c + sur);   // 2^-0.75 and 2^-1
	EXPECT_NEAR(m.at(0, 0), s, 1e-12);
	EXPECT_NEAR(m.at(0, 2), c * s, 1e-12);
	EXPECT_NEAR(m.at(0, 4), sur * s, 1e-12);
	EXPECT_NEAR(m.at(0, 5), 0.0, 1e-12);
	EXPECT_NEAR(m.at(1, 5), sur * s, 1e-12);
	EXPECT_TRUE(m.lfe_dropped);
	EXPECT_FALSE(m.lfe_mixed);
	// Surrounds left out, the bass channel in, at -3 dB to each side.
	levels = {};
	levels.surround_db = -100;
	levels.lfe = true;
	m = mix_matrix(k51Side, 6, kStereo, 2, levels);
	const double h = 0.70710678118654752, t = 1.0 / (1.0 + h + h);
	EXPECT_NEAR(m.at(0, 3), h * t, 1e-12);
	EXPECT_NEAR(m.at(1, 3), h * t, 1e-12);
	EXPECT_NEAR(m.at(0, 4), 0.0, 1e-12);
	EXPECT_NEAR(m.at(0, 2), h * t, 1e-12);
	EXPECT_FALSE(m.lfe_dropped);
	EXPECT_TRUE(m.lfe_mixed);
	// Where the device has a bass loudspeaker, the channel goes there and nowhere else.
	m = mix_matrix(k71, 8, k51Back, 6, levels);
	EXPECT_FALSE(m.lfe_mixed);
	EXPECT_FALSE(m.lfe_dropped);
	EXPECT_NEAR(m.at(0, 3), 0.0, 1e-12);
	EXPECT_GT(m.at(3, 3), 0.0);
	// The usual levels are the matrix as it always was.
	EXPECT_TRUE(MixLevels{}.usual());
	const MixMatrix usual = mix_matrix(k51Side, 6, kStereo, 2, MixLevels{}), plain = mix_matrix(k51Side, 6, kStereo, 2);
	EXPECT_EQ(usual.gain, plain.gain);
}

TEST(Downmix, OtherArrangements) {
	// Stereo to one channel: half of each (equal shares, lowered so that it cannot clip).
	MixMatrix m = mix_matrix(kStereo, 2, {C::Mono}, 1);
	ASSERT_TRUE(m.valid());
	EXPECT_NEAR(m.at(0, 0), 0.5, 1e-12);
	EXPECT_NEAR(m.at(0, 1), 0.5, 1e-12);
	// 7.1 to 5.1 with back surrounds: the side pair joins the back pair, everything else stays put.
	m = mix_matrix(k71, 8, k51Back, 6);
	ASSERT_TRUE(m.valid());
	EXPECT_FALSE(m.lfe_dropped);
	EXPECT_NEAR(m.at(0, 0), 0.5, 1e-12);                                     // lowered by 2: two channels meet in each surround
	EXPECT_NEAR(m.at(3, 3), 0.5, 1e-12);                                     // the bass channel has its loudspeaker and keeps it
	EXPECT_NEAR(m.at(4, 4), 0.5, 1e-12);
	EXPECT_NEAR(m.at(4, 6), 0.5, 1e-12);
	EXPECT_NEAR(m.at(5, 7), 0.5, 1e-12);
	EXPECT_NEAR(m.at(4, 7), 0.0, 1e-12);
	// 5.1 to quad: the centre goes to left and right, the surrounds keep their own loudspeakers.
	m = mix_matrix(k51Side, 6, {C::FL, C::FR, C::BL, C::BR}, 4);
	ASSERT_TRUE(m.valid());
	const double s = 1.0 / 1.70710678118654752;
	EXPECT_NEAR(m.at(0, 0), s, 1e-12);
	EXPECT_NEAR(m.at(0, 2), 0.70710678118654752 * s, 1e-12);
	EXPECT_NEAR(m.at(2, 4), s, 1e-12);
	EXPECT_NEAR(m.at(0, 4), 0.0, 1e-12);
	// A back centre without back loudspeakers ends up in front, a quarter of its power on each side.
	m = mix_matrix({C::FL, C::FR, C::FC, C::BC}, 4, kStereo, 2);
	ASSERT_TRUE(m.valid());
	EXPECT_NEAR(m.at(0, 3) / m.at(0, 0), 0.5, 1e-12);
	// Nothing can be said about channels without names.
	EXPECT_FALSE(mix_matrix({C::FL, C::FR, C::Unknown}, 3, kStereo, 2).valid());
	// No loudspeaker ever gets more than full scale, whatever the arrangement.
	for (const auto& [from, n] : std::vector<std::pair<ChannelLayout, uint32_t>>{{k51Side, 6}, {k71, 8}, {kStereo, 2}, {{C::FL, C::FR, C::FC, C::LFE, C::BC, C::SL, C::SR}, 7}})
		for (const auto& [to, k] : std::vector<std::pair<ChannelLayout, uint32_t>>{{kStereo, 2}, {{C::Mono}, 1}, {{C::FL, C::FR, C::BL, C::BR}, 4}}) {
			const MixMatrix x = mix_matrix(from, n, to, k);
			ASSERT_TRUE(x.valid());
			for (uint32_t o = 0; o < k; ++o) {
				double sum = 0;
				for (uint32_t i = 0; i < n; ++i) sum += x.at(o, i);
				EXPECT_LE(sum, 1.0 + 1e-12);
			}
		}
}

TEST(Downmix, TheStageMixesInFloatingPoint) {
	const AudioFormat in = audio(6, k51Side);
	const DeviceLayout target = downmix_target(in, device({{2, kStereo}}));
	ASSERT_EQ(target.channels, 2u);
	auto stage = make_downmixer(in, target);
	ASSERT_NE(stage, nullptr);
	EXPECT_EQ(stage->output_format().channels, 2u);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	EXPECT_EQ(stage->output_format().layout, kStereo);
	EXPECT_EQ(stage->description(), "5.1 mixed down to stereo by Arietta (without the bass effects channel, 7.7 dB lower so that it cannot clip)");
	// One frame with only the centre at half scale, one with everything at full scale.
	Bytes src;
	for (int v : {0, 0, 16384, 0, 0, 0, 32767, 32767, 32767, 32767, 32767, 32767}) test_files::put_le(src, (uint64_t)(uint16_t)(int16_t)v, 2);
	Bytes out;
	stage->process(src.data(), src.size(), out);
	ASSERT_EQ(out.size(), 2u * 2 * 4);
	float v[4];
	std::memcpy(v, out.data(), 16);
	const double s = 1.0 / (1.0 + 2 * 0.70710678118654752);
	EXPECT_NEAR(v[0], 0.5 * 0.70710678118654752 * s, 1e-6);
	EXPECT_NEAR(v[1], 0.5 * 0.70710678118654752 * s, 1e-6);
	EXPECT_NEAR(v[2], 32767.0 / 32768.0, 1e-6);                              // full scale on every channel: exactly full scale out
	EXPECT_LE(v[2], 1.0f);
	// The arrangement with the most loudspeakers the device has is the one mixed to.
	EXPECT_EQ(downmix_target(in, device({{2, kStereo}, {4, {C::FL, C::FR, C::BL, C::BR}}})).channels, 4u);
	EXPECT_EQ(downmix_target(in, device({{8, {}}})).channels, 0u);           // a device without names: no
	// A card with four line outputs of which the first two are known to be a left and a right
	// (its driver called the other two centre and bass, and a centre went where no loudspeaker
	// is): mixed to left and right, which are put on those two outputs.
	const DeviceCaps lines = device({{4, {C::FL, C::FR}}});
	const DeviceLayout to = downmix_target(in, lines);
	EXPECT_EQ(to.channels, 2u);
	EXPECT_EQ(to.speakers, kStereo);
	const LayoutPlan placed = fit_layout(audio(2, kStereo), lines);
	EXPECT_EQ(placed.how, LayoutPlan::How::Placed);
	EXPECT_EQ(sources(placed), (std::vector<int>{0, 1, -1, -1}));
	EXPECT_EQ(fit_layout(audio(1), lines).how, LayoutPlan::How::MonoOnBoth);
	EXPECT_EQ(fit_layout(in, lines).how, LayoutPlan::How::NoFit);
	EXPECT_EQ(fit_layout(audio(4, {C::FL, C::FR, C::BL, C::BR}), lines).how, LayoutPlan::How::NoFit);      // four channels are not four of a kind there
	EXPECT_EQ(downmix_target(audio(2, kStereo), lines).channels, 0u);
	EXPECT_EQ(downmix_target(audio(2), device({{2, kStereo}})).channels, 0u);
}

// ---------------------------------------------------------------------------------------------
// What the readers report

TEST(LayoutOfFiles, WavWithAndWithoutAChannelMask) {
	// 0x60F: FL FR FC LFE SL SR. 0x3F: FL FR FC LFE BL BR.
	FfmpegSource side({test_files::write_file("mask-side.wav", wav_with_mask(6, 0x60F, numbered(6, 4800)))});
	EXPECT_EQ(side.format().layout, k51Side);
	FfmpegSource back({test_files::write_file("mask-back.wav", wav_with_mask(6, 0x3F, numbered(6, 4800)))});
	EXPECT_EQ(back.format().layout, k51Back);
	FfmpegSource two({test_files::write_file("plain-2.wav", test_files::wav(2, 48000, 16, numbered(2, 4800)))});
	EXPECT_EQ(two.format().speakers(), kStereo);
	FfmpegSource one({test_files::write_file("plain-1.wav", test_files::wav(1, 48000, 16, numbered(1, 4800)))});
	EXPECT_EQ(one.format().speakers(), (ChannelLayout{C::Mono}));
}

TEST(LayoutOfFiles, DsdiffAndSacd) {
	const Bytes five(5 * 4704 * 4, 0x69), six(6 * 4704 * 4, 0x69);
	auto s5 = open_source({test_files::write_file("five.dff", test_files::dsdiff_plain(5, five))});
	EXPECT_EQ(s5->format().layout, (ChannelLayout{C::FL, C::FR, C::FC, C::SL, C::SR}));
	auto s6 = open_source({test_files::write_file("six-named.dff", test_files::dsdiff_plain(6, six))});
	EXPECT_EQ(s6->format().layout, k51Side);
	auto s2 = open_source({test_files::write_file("two.dff", test_files::dsdiff_plain(2, Bytes(2 * 4704 * 4, 0x69)))});
	EXPECT_EQ(s2->format().layout, kStereo);

	// A disc image with a multichannel area of six channels.
	sacd_test::ImageSpec spec;
	spec.channels = 6;
	spec.frames.assign(150, std::vector<uint8_t>(4704 * 6, 0x69));
	spec.tracks = {{0, 150, "Six"}};
	const sacd_test::Image img = sacd_test::write_image("six-channels.iso", spec);
	auto disc = open_source({img.path, 0, TrackRef::Area::Multichannel});
	EXPECT_EQ(disc->format().channels, 6u);
	EXPECT_EQ(disc->format().layout, k51Side);
}

// ---------------------------------------------------------------------------------------------
// What the path says

TEST(LayoutOnThePath, OtherLoudspeakersAreAChange) {
	PathFacts f;
	f.stream = audio(6, k51Side);
	f.stream.bits = 16;
	f.graph_rate = 48000;
	f.have_target = f.hardware = true;
	f.target = "A device";
	f.have_device_format = true;
	f.device_format = "S32LE";
	f.device_rate = 48000;
	f.device_bits = 32;
	f.device_channels = 6;
	f.device_layout = {C::FL, C::FR, C::FC, C::LFE, C::BC, C::TC};
	f.have_stream_volume = f.have_device_volume = true;
	PathFindings r = examine_path(f);
	ASSERT_EQ(r.changes.size(), 1u);
	EXPECT_NE(r.changes[0].words.find("the sound system mixes the channels"), std::string::npos) << r.changes[0].words;
	f.device_layout = k51Alsa;                                               // the same loudspeakers in another order: routed, not mixed
	f.stream.layout = k51Back;
	EXPECT_TRUE(examine_path(f).changes.empty());
	f.device_layout = {};                                                    // a device that names nothing: no claim either way
	EXPECT_TRUE(examine_path(f).changes.empty());
}

// Channels the player leaves silent beside the music name no loudspeaker, and are not compared
// with what the device calls its outputs. A card of four line outputs whose driver calls them
// left, right, centre and bass, given stereo on its first two (2026-12-13): the path said "not
// bit-perfect: the audio is for FL FR ? ?, the device has FL FR FC LFE: the sound system mixes
// the channels", where nothing mixes anything.
TEST(LayoutOnThePath, ChannelsLeftSilentAreNotCompared) {
	PathFacts f;
	f.stream = audio(4, {C::FL, C::FR, C::Unknown, C::Unknown});
	f.stream.bits = 24;
	f.graph_rate = 48000;
	f.have_target = f.hardware = true;
	f.target = "A card of line outputs";
	f.have_device_format = true;
	f.device_format = "S32_LE";
	f.device_rate = 48000;
	f.device_bits = 32;
	f.device_channels = 4;
	f.device_layout = {C::FL, C::FR, C::FC, C::LFE};
	f.have_stream_volume = f.have_device_volume = true;
	PathFindings r = examine_path(f);
	EXPECT_TRUE(r.changes.empty()) << r.changes.front().words;
	// A channel that names a loudspeaker the device has not is still a change.
	f.stream.layout = {C::FL, C::FR, C::SL, C::Unknown};
	r = examine_path(f);
	ASSERT_EQ(r.changes.size(), 1u);
	EXPECT_NE(r.changes[0].words.find("the sound system mixes the channels"), std::string::npos) << r.changes[0].words;
}
