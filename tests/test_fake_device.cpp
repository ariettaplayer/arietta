// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arietta against sound devices that misbehave (tests/fake_alsa_device.h): what real drivers
// have been seen to do, and what nobody here has the hardware for. Every fault reported from a
// real device becomes one of these.
#include <gtest/gtest.h>

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#include "alt_settings.h"
#include "dolby_test_frames.h"
#include "engine/alsa_output.h"
#include "engine/stall_watch.h"
#include "engine/dither.h"
#include "engine/bitstream.h"
#include "engine/device_check.h"
#include "engine/player.h"
#include "engine/pw_loop.h"
#include "engine/self_test.h"
#include "fake_alsa_device.h"
#include "resampled_pcm.h"
#include "test_files.h"

using namespace arietta;

// The feeder is not run for a moment, just after it has taken audio back from the device (a busy machine).
std::atomic<int> late_after_rewind{0};
extern "C" snd_pcm_sframes_t snd_pcm_rewind(snd_pcm_t* pcm, snd_pcm_uframes_t frames) {
	static const auto real = reinterpret_cast<snd_pcm_sframes_t (*)(snd_pcm_t*, snd_pcm_uframes_t)>(dlsym(RTLD_NEXT, "snd_pcm_rewind"));
	const snd_pcm_sframes_t back = real(pcm, frames);
	if (const int ms = late_after_rewind.exchange(0)) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
	return back;
}

namespace {

CheckOptions quick() {
	CheckOptions how;
	how.seconds = 0.6;
	how.output.trust_clock = true;   // the stand-in has a clock, as a card has
	return how;
}

std::vector<CheckResult> check(const std::string& device, CheckOptions how = quick()) {
	std::atomic<bool> stop{false};
	return check_device(Route::Direct, device, how, [](const std::string& line) { std::printf("    %s\n", line.c_str()); }, stop);
}

const CheckResult* at(const std::vector<CheckResult>& results, uint32_t rate, unsigned bits = 24) {
	for (const CheckResult& r : results)
		if (r.tried.format.kind == SampleKind::PCM && r.tried.format.rate == rate && r.tried.format.bits == bits && r.tried.format.channels == 2) return &r;
	return nullptr;
}

// A player on a stand-in device, its errors kept.
struct Played {
	std::vector<std::string> errors, notices;
	double seconds = 0;
	bool ended = false;
};

Played play(std::unique_ptr<Output> out, const std::string& file, double limit, double volume_db = 0, int output_bits = 0) {
	Played p;
	std::mutex m;
	Player player(std::move(out));
	PlayerEvents events;
	events.on_error = [&](const std::string& e) {
		std::lock_guard lock(m);
		p.errors.push_back(e);
	};
	events.on_notice = [&](const std::string& n) {
		std::lock_guard lock(m);
		p.notices.push_back(n);
	};
	player.set_events(events);
	player.set_output_bits(output_bits);
	if (volume_db != 0) player.set_volume_db(volume_db);
	const auto start = std::chrono::steady_clock::now();
	std::atomic<bool> done{false};
	std::thread t([&] {
		player.run({TrackRef{file}});
		done = true;
	});
	while (!done && std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	p.ended = done;
	if (!done) player.stop();
	t.join();
	p.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	return p;
}

test_files::Bytes read_all(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	return test_files::Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

}  // namespace

// A device that lists rates and runs its clock at one of them whatever was set: the check says
// so by the pace at which it takes the silence.
TEST(FakeDevice, TheCheckSeesAClockAtAnotherRate) {
	FakeDevices devices("one-clock", "pcm.arietta_fake_one_clock { type arietta_fake  rates [ 44100 48000 96000 ]  formats [ S32_LE ]  actual_rate 48000 }");
	const std::vector<CheckResult> results = check("arietta_fake_one_clock");
	ASSERT_EQ(results.size(), 5u);
	const CheckResult* r48 = at(results, 48000);
	const CheckResult* r44 = at(results, 44100);
	const CheckResult* r96 = at(results, 96000);
	ASSERT_TRUE(r48 && r44 && r96);
	EXPECT_TRUE(r48->opened);
	EXPECT_TRUE(r48->findings.empty()) << check_words(*r48);
	EXPECT_NEAR(r48->clock, 1.0, 0.01);
	EXPECT_NEAR(r44->clock, 48000.0 / 44100, 0.02);
	EXPECT_NEAR(r96->clock, 0.5, 0.02);
	ASSERT_EQ(r96->findings.size(), 1u);
	EXPECT_NE(r96->findings[0].find("times the pace asked for"), std::string::npos) << r96->findings[0];
	EXPECT_EQ(r44->findings.size(), 1u);
}

// A clock a little fast, as a cheap crystal's: more than 2 % is called out, less is not.
TEST(FakeDevice, TheCheckSeesAFastClock) {
	FakeDevices devices("fast", "pcm.arietta_fake_fast { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  clock 1.05 }\n"
	                            "pcm.arietta_fake_near { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  clock 1.005 }");
	std::vector<CheckResult> results = check("arietta_fake_fast");
	ASSERT_FALSE(results.empty());
	EXPECT_NEAR(results[0].clock, 1.05, 0.01);
	EXPECT_EQ(results[0].findings.size(), 1u);
	results = check("arietta_fake_near");
	ASSERT_FALSE(results.empty());
	EXPECT_TRUE(results[0].findings.empty()) << check_words(results[0]);
}

// A rate it lists and refuses when it is set: refused, with the reason, and called out.
TEST(FakeDevice, TheCheckSeesARateListedAndRefused) {
	FakeDevices devices("refuses", "pcm.arietta_fake_refuses { type arietta_fake  rates [ 44100 96000 ]  formats [ S32_LE ]  refuse_rates [ 96000 ] }");
	const std::vector<CheckResult> results = check("arietta_fake_refuses");
	const CheckResult* r96 = at(results, 96000);
	const CheckResult* r44 = at(results, 44100);
	ASSERT_TRUE(r96 && r44);
	EXPECT_FALSE(r96->opened);
	EXPECT_FALSE(r96->error.empty());
	EXPECT_EQ(r96->findings.size(), 1u);
	EXPECT_TRUE(r44->opened && r44->findings.empty()) << check_words(*r44);
}

// Unplugged while it plays, in the two ways drivers say so: the player says the device is gone
// and ends, and does not wait for it for ever or play elsewhere. Until 2026-12-06 a driver that
// says "underrun" first got "the device reported: Broken pipe" from Arietta.
void unplugged(const std::string& how) {
	FakeDevices devices("unplugged-" + how, "");
	const std::string gone = devices.path("gone");
	std::ofstream(devices.path("devices.conf"), std::ios::app) << "pcm.arietta_fake_unplugged { type arietta_fake  rates [ 44100 ]  formats [ S16_LE S32_LE ]  vanish_after 0.5  vanish_as \""
	                                                           << how << "\"  gone_file \"" << gone << "\" }\n";
	test_files::Bytes samples(44100 * 4 * 3, 0);
	for (size_t i = 0; i < samples.size(); i += 2) samples[i] = uint8_t(i / 2);
	const std::string file = test_files::write_file("unplugged.wav", test_files::wav(2, 44100, 16, samples));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_unplugged");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	EXPECT_TRUE(p.ended) << "the player was still waiting for the device after 10 seconds";
	EXPECT_LT(p.seconds, 2.9) << "it played on as if the device were there";
	ASSERT_FALSE(p.errors.empty());
	bool said = false;
	for (const std::string& e : p.errors) said = said || e.find("gone") != std::string::npos;
	EXPECT_TRUE(said) << p.errors[0];
	EXPECT_TRUE(std::filesystem::exists(gone));
	for (const auto& n : p.notices) EXPECT_EQ(n.find("device underrun"), std::string::npos);
}

TEST(FakeDevice, UnpluggedWhileItPlays) { unplugged("disconnect"); }
TEST(FakeDevice, UnpluggedWhileItPlaysSaidAsAnUnderrun) { unplugged("xrun"); }

// A card of six channels in an order of its own (fronts, backs, then centre and bass), named as
// such: the player puts each channel where the card says that loudspeaker is.
TEST(FakeDevice, ChannelsGoWhereTheCardSaysItsLoudspeakersAre) {
	FakeDevices devices("six", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_six { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  channels [ 2 6 ]  chmaps [ \"FL,FR\" \"FL,FR,RL,RR,FC,LFE\" ]  record \""
	    << record << "\" }\n";
	// Six channels as a file has them without saying (FL FR FC LFE BL BR), each its own number.
	const size_t frames = 48000 / 2;
	test_files::Bytes samples;
	for (size_t i = 0; i < frames; ++i)
		for (int c = 0; c < 6; ++c) {
			const int16_t v = int16_t(1000 * (c + 1));
			samples.push_back(uint8_t(v & 0xFF));
			samples.push_back(uint8_t(v >> 8));
		}
	const std::string file = test_files::write_file("six.wav", test_files::wav(6, 48000, 16, samples));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_six");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	const test_files::Bytes got = read_all(record);
	ASSERT_GE(got.size(), frames * 6 * 4 / 2) << "the card got " << got.size() << " bytes";
	// The card's order: FL FR RL RR FC LFE, so the file's channels 1 2 5 6 3 4.
	const int expected[6] = {1, 2, 5, 6, 3, 4};
	size_t frames_checked = 0;
	for (size_t at = 0; at + 24 <= got.size(); at += 24) {
		bool silent = true;
		for (int c = 0; c < 6; ++c) silent = silent && (got[at + c * 4 + 2] | got[at + c * 4 + 3]) == 0;
		if (silent) continue;    // a fade at a start or an end is no place to look
		for (int c = 0; c < 6; ++c) {
			const int16_t v = int16_t(got[at + c * 4 + 2] | (got[at + c * 4 + 3] << 8));
			ASSERT_EQ(v, 1000 * expected[c]) << "frame " << at / 24 << ", the card's channel " << c;
		}
		++frames_checked;
	}
	EXPECT_GE(frames_checked, frames * 9 / 10);
}

namespace {

// What a card that takes only `format` got, as numbers of `bits` bits (the samples of a file of
// that many bits come back as they were, wherever they sit in the card's words).
std::vector<int32_t> samples_in(const test_files::Bytes& got, const std::string& format, unsigned bits) {
	std::vector<int32_t> out;
	if (format == "S16_LE")
		for (size_t i = 0; i + 2 <= got.size(); i += 2) out.push_back(int16_t(got[i] | (got[i + 1] << 8)) >> (16 - std::min(16u, bits)) << (bits > 16 ? bits - 16 : 0));
	else if (format == "S24_3LE")
		for (size_t i = 0; i + 3 <= got.size(); i += 3) out.push_back((int32_t(uint32_t(got[i]) << 8 | uint32_t(got[i + 1]) << 16 | uint32_t(got[i + 2]) << 24) >> 8) >> (24 - bits));
	else if (format == "S24_LE")
		for (size_t i = 0; i + 4 <= got.size(); i += 4) out.push_back((int32_t(uint32_t(got[i]) << 8 | uint32_t(got[i + 1]) << 16 | uint32_t(got[i + 2]) << 24) >> 8) >> (24 - bits));
	else if (format == "S24_3BE")
		for (size_t i = 0; i + 3 <= got.size(); i += 3) out.push_back((int32_t(uint32_t(got[i + 2]) << 8 | uint32_t(got[i + 1]) << 16 | uint32_t(got[i]) << 24) >> 8) >> (24 - bits));
	else if (format == "S16_BE")
		for (size_t i = 0; i + 2 <= got.size(); i += 2) out.push_back(int16_t(got[i + 1] | (got[i] << 8)) >> (16 - std::min(16u, bits)) << (bits > 16 ? bits - 16 : 0));
	else if (format == "S32_LE")
		for (size_t i = 0; i + 4 <= got.size(); i += 4) out.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24) >> (32 - bits));
	return out;
}

void plays_exactly_on_a_card_that_takes_only(const std::string& format, unsigned bits, double volume_db = 0) {
	SCOPED_TRACE(format + ", a file of " + std::to_string(bits) + " bits" + (volume_db != 0 ? ", the volume down" : ""));
	const double gain = std::pow(10.0, volume_db / 20);
	const std::string name = format + "-" + std::to_string(bits);
	FakeDevices devices("odd-" + name, "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_odd { type arietta_fake  rates [ 48000 ]  formats [ " << format << " ]  record \"" << record << "\" }\n";
	const size_t frames = 48000 / 2;
	std::vector<int32_t> values;
	test_files::Bytes bytes;
	for (size_t i = 0; i < frames * 2; ++i) {
		// Every bit of the sample used, both signs, and no run of silence to hide in.
		const int32_t full = bits == 16 ? 32767 : 8388607;
		const int32_t v = int32_t((int64_t(i) * 2654435761u) % (2 * int64_t(full))) - full + 1;
		values.push_back(v);
		for (unsigned b = 0; b < bits / 8; ++b) bytes.push_back(uint8_t(uint32_t(v) >> (8 * b)));
	}
	const std::string file = test_files::write_file("odd-" + name + ".wav", test_files::wav(2, 48000, bits, bytes));
	// The order of the bytes is what this looks at: plain dither, which stays within a step or two
	// of each sample (a shaped one goes further from it sample by sample, where it is not heard).
	const bool shaping = noise_shaping();
	set_noise_shaping(false);
	struct Back { bool was; ~Back() { set_noise_shaping(was); } } back{shaping};
	auto out = std::make_unique<AlsaOutput>("arietta_fake_odd");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10, volume_db);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	if (gain != 1.0) {
		// The volume stage works on the samples before their bytes are put in the card's order:
		// what arrives is the file at that gain, give or take the dither.
		const unsigned card_bits = format.find("16") != std::string::npos ? 16 : 24;
		const std::vector<int32_t> got = samples_in(read_all(record), format, card_bits);
		ASSERT_GE(got.size(), values.size());
		const double scale = std::ldexp(1.0, int(card_bits) - int(bits));
		for (size_t i = 0; i < values.size(); ++i) ASSERT_NEAR(got[i], values[i] * scale * gain, 3.0) << "sample " << i;
		return;
	}
	const std::vector<int32_t> got = samples_in(read_all(record), format, bits);
	ASSERT_GE(got.size(), values.size()) << "the card got " << got.size() << " samples of " << values.size();
	for (size_t i = 0; i < values.size(); ++i) ASSERT_EQ(got[i], values[i]) << "sample " << i;
}

}  // namespace

// Cards that take one sample format only, and not the one Arietta likes best (S32_LE): the
// samples of the file arrive as they are, in the card's own words.
TEST(FakeDevice, ACardThatTakesOneFormatOnly) {
	plays_exactly_on_a_card_that_takes_only("S24_3LE", 16);
	plays_exactly_on_a_card_that_takes_only("S24_3LE", 24);
	plays_exactly_on_a_card_that_takes_only("S24_LE", 16);
	plays_exactly_on_a_card_that_takes_only("S24_LE", 24);
	plays_exactly_on_a_card_that_takes_only("S16_LE", 16);
	plays_exactly_on_a_card_that_takes_only("S32_LE", 24);
}

// Cards that take their samples with the most significant byte first (the kernel's quirks list
// Digidesign's Mbox 1 to 3, MOTU's MicroBook II, M-Audio's Audiophile USB and Fast Track Pro).
// Until 2026-12-06 the direct output refused them: it knew no such format.
TEST(FakeDevice, ACardThatTakesBigEndianSamples) {
	plays_exactly_on_a_card_that_takes_only("S24_3BE", 16);
	plays_exactly_on_a_card_that_takes_only("S24_3BE", 24);
	plays_exactly_on_a_card_that_takes_only("S16_BE", 16);
	plays_exactly_on_a_card_that_takes_only("S24_3BE", 24, -6);
	plays_exactly_on_a_card_that_takes_only("S16_BE", 16, -6);
}

namespace {

// A tone of `hz` in two channels of 24 bits, `seconds` long.
std::string tone_wav(const std::string& name, uint32_t rate, double hz, double seconds) {
	test_files::Bytes bytes;
	const size_t frames = size_t(rate * seconds);
	for (size_t i = 0; i < frames; ++i) {
		const auto v = int32_t(std::lround(std::sin(2 * M_PI * hz * double(i) / rate) * 4194304.0));
		for (int c = 0; c < 2; ++c)
			for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t(v) >> (8 * b)));
	}
	return test_files::write_file(name, test_files::wav(2, rate, 24, bytes));
}

}  // namespace

TEST(FakeDevice, VolumePrecedesClippingOfResampledPeaks) {
	for (const auto& [format, bits] : std::vector<std::pair<std::string, unsigned>>{
	         {"S32_LE", 32}, {"S24_LE", 24}, {"S24_3BE", 24}, {"S16_LE", 16}}) {
		SCOPED_TRACE(format);
		FakeDevices devices("headroom", "");
		const auto record = devices.path("played.raw");
		std::ofstream(devices.path("devices.conf"), std::ios::app)
		    << "pcm.arietta_fake_headroom { type arietta_fake rates [ 48000 ] formats [ " << format << " ] record \"" << record << "\" }\n";
		auto out = std::make_unique<AlsaOutput>("arietta_fake_headroom");
		out->set_trust_clock(true);
		const auto p = play(std::move(out), test_files::write_file("peaks.wav", test_files::intersample_peaks()), 5, -6);
		ASSERT_TRUE(p.ended);
		ASSERT_TRUE(p.errors.empty()) << p.errors.front();
		const auto got = samples_in(read_all(record), format, bits);
		ASSERT_EQ(got.size(), 24000u);
		const double peak = std::sqrt(2.0) * (32767.0 / 32768) * std::pow(10.0, -6.0 / 20);
		const double scale = std::ldexp(1.0, bits - 1);
		EXPECT_NEAR(got[9601 * 2] / scale, peak, 0.001);
		EXPECT_NEAR(got[9605 * 2 + 1] / scale, -peak, 0.001);
	}
}

TEST(FakeDevice, RequestedDepthIsAppliedAfterVolume) {
	FakeDevices devices("requested", "");
	const auto record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_requested { type arietta_fake rates [ 48000 ] formats [ S32_LE ] record \"" << record << "\" }\n";
	auto out = std::make_unique<AlsaOutput>("arietta_fake_requested");
	out->set_trust_clock(true);
	const auto p = play(std::move(out), test_files::write_file("requested.wav", test_files::intersample_peaks()), 5, -6, 16);
	ASSERT_TRUE(p.ended);
	ASSERT_TRUE(p.errors.empty()) << p.errors.front();
	const auto got = samples_in(read_all(record), "S32_LE", 32);
	ASSERT_EQ(got.size(), 24000u);
	EXPECT_NEAR(got[9601 * 2] / 2147483648.0, 0.708764, 0.001);
	for (auto v : got) ASSERT_EQ(v & 0xFFFF, 0);
}

TEST(FakeDevice, ResamplingToS32KeepsTheLowBits) {
	FakeDevices devices("precision", "");
	const auto record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_precision { type arietta_fake rates [ 96000 ] formats [ S32_LE ] record \"" << record << "\" }\n";
	const test_files::ResampledPcm tone;
	auto out = std::make_unique<AlsaOutput>("arietta_fake_precision");
	out->set_trust_clock(true);
	const auto p = play(std::move(out), test_files::write_file("precision.wav", tone.wav), 10);
	ASSERT_TRUE(p.ended);
	ASSERT_TRUE(p.errors.empty()) << p.errors.front();
	const auto got = samples_in(read_all(record), "S32_LE", 32);
	ASSERT_EQ(tone.left.size(), 24000u);
	ASSERT_EQ(got.size(), 2 * tone.left.size());
	for (size_t i = 0; i < tone.left.size(); ++i) {
		ASSERT_EQ(got[2 * i], tone.left[i]) << i;
		ASSERT_EQ(got[2 * i + 1], -tone.left[i]) << i;
	}
}

// Native DSD to a card that takes it only as little-endian words (the kernel lists one such
// DAC, an Amanero interface with one firmware; every other takes DSD_U32_BE): every DSD byte
// arrives, each word's bytes the other way round.
TEST(FakeDevice, NativeDsdInLittleEndianWords) {
	FakeDevices devices("dsd-le", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_dsd_le { type arietta_fake  rates [ 44100 88200 ]  formats [ S32_LE DSD_U32_LE ]  record \"" << record << "\" }\n";
	const size_t bytes_per_channel = 2822400 / 8 / 2;   // half a second of DSD64
	test_files::Bytes dsd;
	for (size_t i = 0; i < bytes_per_channel; ++i) {
		dsd.push_back(uint8_t(i * 7 + 1));
		dsd.push_back(uint8_t(i * 13 + 5));
	}
	const std::string file = test_files::write_file("dsd-le.dff", test_files::dsdiff_plain(2, dsd));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_dsd_le");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	// What the card should hold: per channel a word of four bytes, the first in time last.
	test_files::Bytes want;
	for (size_t t = 0; t + 4 <= bytes_per_channel; t += 4)
		for (size_t c = 0; c < 2; ++c)
			for (int k = 3; k >= 0; --k) want.push_back(dsd[(t + size_t(k)) * 2 + c]);
	const test_files::Bytes got = read_all(record);
	const auto at = std::search(got.begin(), got.end(), want.begin(), want.begin() + 16);
	ASSERT_NE(at, got.end()) << "the beginning of the DSD is not in what the card got";
	ASSERT_GE(size_t(got.end() - at), want.size());
	EXPECT_TRUE(std::equal(want.begin(), want.end(), at)) << "the DSD arrived changed";
}

// DSD over PCM to a card that takes 24 bits only in the low three bytes of four (S24_LE, as some
// PCI and HDA cards do): the DoP word there, its sign above it, the markers alternating. Until
// 2026-12-06 DoP was offered in S32_LE and S24_3LE only, and such a card refused it.
TEST(FakeDevice, DsdOverPcmInTheLowThreeBytesOfFour) {
	FakeDevices devices("dop-s24", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_dop_s24 { type arietta_fake  rates [ 44100 176400 ]  formats [ S24_LE ]  record \"" << record << "\" }\n";
	const size_t bytes_per_channel = 2822400 / 8 / 2;   // half a second of DSD64
	test_files::Bytes dsd;
	for (size_t i = 0; i < bytes_per_channel; ++i) {
		dsd.push_back(uint8_t(i * 7 + 1));
		dsd.push_back(uint8_t(i * 13 + 5));
	}
	const std::string file = test_files::write_file("dop-s24.dff", test_files::dsdiff_plain(2, dsd));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_dop_s24");
	out->set_trust_clock(true);
	out->set_trust_plugins(true);
	out->set_dop_only(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	// Per frame and channel: newer byte, older byte, marker, sign. The markers are where the card
	// got them; the DSD bytes are looked for, then followed word by word.
	const test_files::Bytes got = read_all(record);
	ASSERT_EQ(got.size() % 8, 0u);
	const test_files::Bytes first = {dsd[2], dsd[0], 0, 0, dsd[3], dsd[1]};
	size_t at = got.size();
	for (size_t i = 0; i + 8 <= got.size(); i += 8)
		if (got[i] == first[0] && got[i + 1] == first[1] && got[i + 4] == first[4] && got[i + 5] == first[5]) {
			at = i;
			break;
		}
	ASSERT_NE(at, got.size()) << "the beginning of the DSD is not in what the card got";
	const size_t frames = bytes_per_channel / 2;
	ASSERT_GE((got.size() - at) / 8, frames);
	for (size_t i = 0; i < got.size() / 8; ++i) {
		const uint8_t* w = got.data() + i * 8;
		ASSERT_TRUE(w[2] == 0x05 || w[2] == 0xFA) << i;
		ASSERT_EQ(w[3], w[2] == 0xFA ? 0xFF : 0x00) << i;
		ASSERT_EQ(w[6], w[2]) << i;
		ASSERT_EQ(w[7], w[3]) << i;
		if (i > 0) ASSERT_NE(w[2], got[(i - 1) * 8 + 2]) << i;
	}
	for (size_t f = 0; f < frames; ++f) {
		const uint8_t* w = got.data() + at + f * 8;
		for (size_t c = 0; c < 2; ++c) {
			ASSERT_EQ(w[c * 4 + 0], dsd[(2 * f + 1) * 2 + c]) << f;
			ASSERT_EQ(w[c * 4 + 1], dsd[(2 * f) * 2 + c]) << f;
		}
	}
}

// A rate the device lists and refuses when it is set (USB interfaces whose driver lists every
// rate of the family; ENXIO is the kernel's "clock source not valid"): the file is played at a
// rate the device takes, through Arietta's resampler, and the listener is told why. Until
// 2026-12-06 the track ended there with "the device refused the settings".
TEST(FakeDevice, ARateListedAndRefusedIsPlayedAtOneItTakes) {
	FakeDevices devices("refused-rate", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_refused { type arietta_fake  rates [ 44100 48000 96000 ]  formats [ S32_LE ]  refuse_rates [ 96000 ]  refuse_as \"ENXIO\"  record \"" << record << "\" }\n";
	const std::string file = tone_wav("refused-96k.wav", 96000, 1000.0, 1.0);
	auto out = std::make_unique<AlsaOutput>("arietta_fake_refused");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	bool refused = false, resampled = false;
	for (const std::string& n : p.notices) {
		std::printf("    notice: %s\n", n.c_str());
		refused = refused || (n.find("lists 96.0 kHz and refuses it") != std::string::npos && n.find("clock") != std::string::npos);
		resampled = resampled || n.find("resamples to 48.0 kHz") != std::string::npos;
	}
	EXPECT_TRUE(refused);
	EXPECT_TRUE(resampled);
	// One second at 48 kHz, the tone where it was: count the crossings of zero going up.
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 8 <= got.size(); i += 8) left.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24));
	EXPECT_NEAR(double(left.size()), 48000.0, 48000 * 0.25);
	int ups = 0;
	for (size_t i = 4800; i + 1 < std::min<size_t>(left.size(), 43200); ++i) ups += left[i] < 0 && left[i + 1] >= 0;
	EXPECT_NEAR(ups, 800, 3);
}

// Refused for want of a clock, or because the device is in use at another rate: that may be over by the next stream.
// A rate it lists and never takes stays off.
TEST(FakeDevice, ARateRefusedInPassingIsTriedAgain) {
	for (const std::string how : {"ENXIO", "EBUSY", "EINVAL"}) {
		SCOPED_TRACE(how);
		FakeDevices devices("refused-once", "");
		const auto device = [&](const std::string& more) {
			std::ofstream(devices.path("devices.conf")) << "pcm_type.arietta_fake { lib \"" ARIETTA_FAKE_ALSA_PLUGIN "\" }\n"
			                                            << "pcm.arietta_fake_once { type arietta_fake  rates [ 44100 48000 96000 ]  formats [ S32_LE ]  " << more << " }\n";
			// (ALSA reads it anew where its time in whole seconds is another.)
			std::filesystem::last_write_time(devices.path("devices.conf"), std::filesystem::file_time_type::clock::now() + std::chrono::seconds(more.empty() ? 5 : 0));
		};
		device("refuse_rates [ 96000 ]  refuse_as \"" + how + "\"");
		AlsaOutput out("arietta_fake_once");
		out.set_trust_clock(true);
		out.set_refusal_lasts(300);
		const auto lists = [&] {
			const std::vector<uint32_t> rates = out.capabilities().rates;
			EXPECT_TRUE(std::is_sorted(rates.begin(), rates.end()));
			return std::find(rates.begin(), rates.end(), 96000u) != rates.end();
		};
		ASSERT_TRUE(lists());
		const AudioFormat format{SampleKind::PCM, 96000, 2, PcmFormat::S32, 24};
		std::string why;
		EXPECT_FALSE(out.open(format, &why));
		EXPECT_FALSE(lists());                             // for the whole of this opening
		device("");
		std::this_thread::sleep_for(std::chrono::milliseconds(400));
		EXPECT_EQ(lists(), how != "EINVAL");
		if (how != "EINVAL") { EXPECT_TRUE(out.open(format, &why)) << why; }
	}
}

// The feeder comes late at a pause, and the device has run dry before the fade was in it: the music is there after the
// pause all the same (it was silence to the end of the stream, while the time ran on).
TEST(FakeDevice, APauseThatComesTooLateForItsFade) {
	for (const double lead : {0.0, 0.3}) {
		SCOPED_TRACE(lead);
		FakeDevices devices("late-fade", "");
		const std::string record = devices.path("played.raw");
		std::ofstream(devices.path("devices.conf"), std::ios::app) << "pcm.arietta_fake_late { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  record \"" << record << "\" }\n";
		AlsaOutput out("arietta_fake_late");
		out.set_trust_plugins(true);
		out.set_trust_clock(true);
		out.set_lead_in(lead);
		std::string why;
		ASSERT_TRUE(out.open({SampleKind::PCM, 48000, 2, PcmFormat::S16, 16}, &why)) << why;
		std::atomic<bool> enough{false};
		std::thread music([&] {
			test_files::Bytes piece(960 * 4, 0);
			for (size_t i = 1; i < piece.size(); i += 2) piece[i] = 0x20;
			while (!enough && out.write(piece.data(), piece.size(), enough)) {}
		});
		std::this_thread::sleep_for(std::chrono::milliseconds(700 + (int)(lead * 1000)));
		late_after_rewind = 60;
		out.set_paused(true);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		EXPECT_EQ(late_after_rewind.load(), 0);            // it was held up
		out.set_paused(false);
		const size_t at = read_all(record).size() / 8;
		std::this_thread::sleep_for(std::chrono::milliseconds(900 + (int)(lead * 1000)));
		const test_files::Bytes got = read_all(record);
		enough = true;
		music.join();
		out.close();
		size_t loud = 0, all = 0;
		for (size_t i = (at + (size_t)((0.3 + lead) * 48000)) * 8; i + 8 <= got.size(); i += 8, ++all) loud += got[i + 3] == 0x20;
		EXPECT_GT(all, 4800u);
		EXPECT_EQ(loud, all);
	}
}

// A card whose position stops while it goes on saying it runs (a clock that stopped, a USB
// device that took the stream's settings and sends nothing): the player says so and ends, and
// does not wait for it for ever.
TEST(FakeDevice, ACardWhoseClockStops) {
	FakeDevices devices("stalls", "pcm.arietta_fake_stalls { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  stall_after 0.5 }");
	test_files::Bytes silence(48000 * 6 * 30, 0);
	const std::string file = test_files::write_file("stalls.wav", test_files::wav(2, 48000, 24, silence));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_stalls");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 20);
	EXPECT_TRUE(p.ended) << "the player was still waiting for the device after 20 seconds";
	ASSERT_FALSE(p.errors.empty());
	EXPECT_NE(p.errors[0].find("stopped taking audio"), std::string::npos) << p.errors[0];
}

// The same at the end of a stream: everything written, the last audio playing out, and the device
// stops taking it. Until 2026-12-11 only a write watched for that, and the player waited for the
// end of the stream for ever, "playing", with nothing said (lead 5 of the outputs' second pass of
// the audit of 2026-12-11).
TEST(FakeDevice, ACardWhoseClockStopsWhileTheLastAudioPlaysOut) {
	FakeDevices devices("stalls-at-end", "pcm.arietta_fake_stalls_at_end { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  stall_after 0.3 }");
	test_files::Bytes silence(48000 * 6 / 2, 0);   // half a second, far less than the output holds
	const std::string file = test_files::write_file("stalls-at-end.wav", test_files::wav(2, 48000, 24, silence));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_stalls_at_end");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 20);
	EXPECT_TRUE(p.ended) << "the player was still waiting for the device after 20 seconds";
	ASSERT_FALSE(p.errors.empty());
	EXPECT_NE(p.errors[0].find("stopped taking audio"), std::string::npos) << p.errors[0];
}

// What tells a stuck device from one that is slow, for every output: that it takes something, not that
// it calls or answers.
TEST(StallWatch, SaysWhenNothingHasBeenTakenForLong) {
	StallWatch w;
	// Looked at every ten milliseconds from one moment to another: when it is said, or -1.
	const auto looks = [&](bool owed, uint64_t at, int64_t from, int64_t to) -> int64_t {
		for (int64_t t = from; t <= to; t += 10)
			if (w.stalled(owed, at, t, 2000)) return t;
		return -1;
	};
	EXPECT_EQ(looks(true, 7, 100000, 103000), 102000);          // (the first look: nothing known before it)
	EXPECT_EQ(looks(true, 8, 102010, 105000), 104010);          // it takes something: from there on again
	w.begin_again();                                            // started anew, with less than before
	EXPECT_EQ(looks(true, 1, 109000, 112000), 111000);
	// Nothing is to come in a pause, however long.
	EXPECT_EQ(looks(false, 1, 111010, 150000), -1);
	EXPECT_EQ(looks(true, 1, 150010, 153000), 152000);
	// What goes back and comes again to where it was has not come further.
	EXPECT_FALSE(w.stalled(true, 5, 160000, 2000));
	int64_t said = -1;
	for (int64_t t = 160010, at = 4; t <= 163000 && said < 0; t += 10, at = at == 5 ? 4 : 5)
		if (w.stalled(true, (uint64_t)at, t, 2000)) said = t;
	EXPECT_EQ(said, 162000);
	// Nobody looked for an hour (the computer slept, the program was stopped): nothing is known of the device.
	w.begin_again();
	EXPECT_FALSE(w.stalled(true, 1, 200000, 2000));
	EXPECT_FALSE(w.stalled(true, 1, 3800000, 2000));
	EXPECT_EQ(looks(true, 1, 3800010, 3803000), 3801000);
}

// The same with more left than the device has room for: it stops while the feeder still hands over the
// last of it, and nobody else would notice (the decoder has done its part).
TEST(FakeDevice, ACardWhoseClockStopsWhileTheLastAudioIsHandedOver) {
	FakeDevices devices("stalls-before-end", "pcm.arietta_fake_stalls_before { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  stall_after 0.1 }");
	test_files::Bytes silence(48000 * 6 * 8 / 10, 0);   // the device holds a fifth of a second of the 0.8 s, the output all the rest
	const std::string file = test_files::write_file("stalls-before-end.wav", test_files::wav(2, 48000, 24, silence));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_stalls_before");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 20);
	EXPECT_TRUE(p.ended) << "the player was still waiting for the device after 20 seconds";
	ASSERT_FALSE(p.errors.empty());
	EXPECT_NE(p.errors[0].find("stopped taking audio"), std::string::npos) << p.errors[0];
}

namespace {

// A file whose every frame says where it is: frame i holds i + 1 in both channels (24 bits).
std::string counting_wav(const std::string& name, uint32_t rate, double seconds) {
	test_files::Bytes bytes;
	const size_t frames = size_t(rate * seconds);
	for (size_t i = 0; i < frames; ++i)
		for (int c = 0; c < 2; ++c)
			for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t(i + 1) >> (8 * b)));
	return test_files::write_file(name, test_files::wav(2, rate, 24, bytes));
}

// The stretches of a counting file in what a card played (left channel, S32_LE): first, last.
struct Stretch {
	int32_t first, last;
};
std::vector<Stretch> stretches_of(const std::vector<int32_t>& left, size_t* strange) {
	std::vector<Stretch> out;
	*strange = 0;
	for (size_t i = 0; i < left.size(); ++i) {
		const int32_t v = left[i];
		if (v == 0) continue;
		if (!out.empty() && v == out.back().last + 1) {
			out.back().last = v;
		} else if (i + 1 < left.size() && left[i + 1] == v + 1) {
			out.push_back({v, v});
		} else {
			++*strange;   // a faded sample, or something else
		}
	}
	// Faded samples may count up by one now and then: a stretch is a hundred frames at least.
	std::vector<Stretch> kept;
	for (const Stretch& s : out) {
		if (s.last - s.first + 1 >= 100) kept.push_back(s);
		else *strange += size_t(s.last - s.first + 1);
	}
	return kept;
}

}  // namespace

// Devices whose position moves in steps (by the USB packet, by the period): a pause loses
// nothing and a seek lands where it should, though the device says where it is only now and then.
void pause_and_seek_on_a_device_that_moves_in_steps(double steps_ms) {
	SCOPED_TRACE("steps of " + std::to_string(steps_ms) + " ms");
	FakeDevices devices("steps-" + std::to_string(int(steps_ms)), "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app) << "pcm.arietta_fake_steps { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  steps_ms " << steps_ms
	                                                           << "  record \"" << record << "\" }\n";
	const std::string file = counting_wav("steps.wav", 48000, 4.0);
	auto out = std::make_unique<AlsaOutput>("arietta_fake_steps");
	out->set_trust_clock(true);
	Player player(std::move(out));
	std::atomic<bool> done{false};
	std::thread t([&] {
		player.run({TrackRef{file}});
		done = true;
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(800));
	player.set_paused(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	player.set_paused(false);
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	player.seek_by(1.0);
	for (int i = 0; i < 400 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	if (!done) player.stop();
	t.join();
	ASSERT_TRUE(done.load());
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 8 <= got.size(); i += 8)
		left.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24) >> 8);
	size_t strange = 0;
	const std::vector<Stretch> parts = stretches_of(left, &strange);
	std::string seen;
	for (const Stretch& p : parts) seen += std::to_string(p.first) + ".." + std::to_string(p.last) + " ";
	ASSERT_EQ(parts.size(), 3u) << seen;
	EXPECT_EQ(parts[0].first, 1) << seen;
	// The pause: the same audio again where it faded out (no more than the fade apart).
	EXPECT_LE(std::abs(parts[1].first - parts[0].last - 1), 1500) << seen;
	// The seek: a second on from where it was.
	const int32_t jump = parts[2].first - parts[1].last;
	EXPECT_NEAR(jump, 48000, 1500) << seen;
	EXPECT_EQ(parts[2].last, int32_t(48000 * 4)) << seen;
	EXPECT_LE(strange, 3000u) << seen;
}

// A jump on a device that is no card and holds more than a second (a dmix configured with a long
// buffer): the fade is heard only behind what the device holds, which takes longer than discard()
// waits, and the player writes the new place meanwhile. All of it is played, from its first frame.
// Until 2026-12-11 the feeder, done with the fade, set the read position to wherever writing had
// got by then: up to two seconds of the new place were never heard (lead 6 of the outputs' second
// pass of the audit of 2026-12-11).
// A device whose every start fails ("broken pipe": a USB interface whose feedback never runs):
// the output fails soon, with the driver's reason. Until 2026-12-11 the feeder gave it the same
// audio again and again at real-time priority, as fast as it refused, for the eight seconds until
// a full ring said "stopped taking audio" (lead 7 of the outputs' second pass of the audit of
// 2026-12-11).
// One that says "underrun" to every write, and can be made ready again each time, takes nothing: said after as
// long as of one that says "come back later" for ever. Here with the last of a short piece, when nobody waits in
// write() any more who would notice.
TEST(FakeDevice, ADeviceThatSaysUnderrunToEveryWriteIsGivenUp) {
	FakeDevices devices("only-underruns", "pcm.arietta_fake_underruns { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  xrun_every_write true }");
	const std::string file = test_files::write_file("only-underruns.wav", test_files::wav(2, 48000, 24, test_files::Bytes(48000 * 6 / 4, 0)));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_underruns");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 20);
	EXPECT_TRUE(p.ended) << "the player was still waiting for the device after 20 seconds";
	ASSERT_FALSE(p.errors.empty());
	EXPECT_NE(p.errors[0].find("stopped taking audio"), std::string::npos) << p.errors[0];
}

TEST(FakeDevice, ADeviceThatNeverStartsFailsTheOutputSoon) {
	FakeDevices devices("never-starts", "pcm.arietta_fake_never_starts { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  fail_every_start true }");
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 48000;
	format.channels = 2;
	format.pcm = PcmFormat::S32;
	format.bits = 24;
	AlsaOutput out("arietta_fake_never_starts");
	out.set_trust_clock(true);
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
	const std::vector<uint8_t> second(48000 * 8, 0);
	const std::atomic<bool> abort{false};
	const auto start = std::chrono::steady_clock::now();
	std::thread writer([&] { out.write(second.data(), second.size(), abort); });
	while (!out.failed() && std::chrono::steady_clock::now() - start < std::chrono::seconds(12)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	writer.join();
	EXPECT_TRUE(out.failed());
	EXPECT_LT(took, 1.5);
	EXPECT_NE(out.last_error().find("does not start"), std::string::npos) << out.last_error();
	out.close();
}

static void open_stereo16(AlsaOutput& out) {
	out.set_trust_clock(true);
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 48000;
	format.channels = 2;
	format.pcm = PcmFormat::S16;
	format.bits = 16;
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
}

TEST(FakeDevice, EmptyDrainFinishesWithoutStarting) {
	FakeDevices devices("empty", "pcm.arietta_fake_empty { type arietta_fake rates [ 48000 ] formats [ S16_LE ] }");
	AlsaOutput out("arietta_fake_empty");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	out.finish();
	for (int i = 0; i < 100 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	EXPECT_TRUE(out.finished());
	EXPECT_FALSE(out.failed());
	out.close();
}

TEST(FakeDevice, PauseBeforeShortStreamStarts) {
	FakeDevices devices("prepared", "");
	const auto record = devices.path("played.raw"), gate = devices.path("writing");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_prepared { type arietta_fake rates [ 48000 ] formats [ S16_LE ] record \"" << record << "\" hold_write \"" << gate << "\" }\n";
	AlsaOutput out("arietta_fake_prepared");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	const std::atomic<bool> abort{false};
	const test_files::Bytes audio(480 * 4, 1);
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	for (int i = 0; i < 2000 && !std::filesystem::exists(gate); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(std::filesystem::exists(gate));
	out.set_paused(true);
	ASSERT_TRUE(std::filesystem::remove(gate));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	ASSERT_FALSE(out.finished());
	EXPECT_TRUE(read_all(record).empty());
	out.set_paused(false);
	for (int i = 0; i < 100 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	ASSERT_FALSE(out.failed()) << out.last_error();
	out.close();
	EXPECT_EQ(read_all(record), audio);
}

// A ten millisecond stream is shorter than the device's automatic start threshold.
static void short_stream(bool retry) {
	FakeDevices devices("tiny", "");
	const auto record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_tiny { type arietta_fake rates [ 48000 ] formats [ S16_LE ] " << (retry ? "fail_first_start true " : "") << "record \"" << record << "\" }\n";
	AlsaOutput out("arietta_fake_tiny");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	const std::atomic<bool> abort{false};
	const test_files::Bytes audio(480 * 4, 1);
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	ASSERT_FALSE(out.failed()) << out.last_error();
	out.close();
	EXPECT_EQ(read_all(record), audio);
}

TEST(FakeDevice, ShortStreamPlaysToTheEnd) { short_stream(false); }
TEST(FakeDevice, ShortStreamSurvivesAFailedStart) { short_stream(true); }

// More music arrives while the feeder is asking the device whether the old
// music has played out. Its answer belongs to the old end of the queue.
TEST(FakeDevice, ReopenTheQueueWhileTheDeviceReportsItEmpty) {
	FakeDevices devices("more", "");
	const auto record = devices.path("played.raw"), empty = devices.path("empty");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_more { type arietta_fake rates [ 48000 ] formats [ S16_LE ] record \"" << record << "\" hold_empty \"" << empty << "\" }\n";
	AlsaOutput out("arietta_fake_more");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	const std::atomic<bool> abort{false};
	test_files::Bytes audio(12000 * 4, 1);
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	for (int i = 0; i < 2000 && !std::filesystem::exists(empty); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(std::filesystem::exists(empty));
	const test_files::Bytes more(12000 * 4, 2);
	ASSERT_TRUE(out.write(more.data(), more.size(), abort));
	out.finish();
	ASSERT_TRUE(std::filesystem::remove(empty));
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	ASSERT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	out.close();
	audio.insert(audio.end(), more.begin(), more.end());
	EXPECT_EQ(read_all(record), audio);
}

// The device accepts exactly the music and refuses the silence that follows.
// The player must report the failure without claiming any silence was sent.
TEST(FakeDevice, RefusedSilenceDoesNotCountAsSent) {
	FakeDevices devices("refused-silence", "pcm.arietta_fake_refuse_silence { type arietta_fake rates [ 48000 ] formats [ S16_LE ] refuse_after_frames 12000 }");
	AlsaOutput out("arietta_fake_refuse_silence");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	const test_files::Bytes audio(12000 * 4, 1);
	const std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	for (int i = 0; i < 400 && !out.failed(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.failed());
	EXPECT_EQ(out.starved_seconds(), 0);
}

// Hold the next block until the feeder has had to supply silence. Every
// stereo frame has a unique nonzero marker so a repeat or a skip is visible.
TEST(FakeDevice, LateAudioResumesAtTheNextFrame) {
	FakeDevices devices("late", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_late { type arietta_fake rates [ 48000 ] formats [ S16_LE ] record \"" << record << "\" }\n";
	AlsaOutput out("arietta_fake_late");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	test_files::Bytes audio;
	for (unsigned i = 1; i <= 19201; ++i)
		for (unsigned v : {i, 32768 - i}) {
			audio.push_back(uint8_t(v));
			audio.push_back(uint8_t(v >> 8));
		}
	const std::atomic<bool> abort{false};
	const size_t split = 12000 * 4;
	ASSERT_TRUE(out.write(audio.data(), split, abort));
	for (int i = 0; i < 400 && out.starved_seconds() < 0.05 && !out.failed(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_GE(out.starved_seconds(), 0.05) << out.last_error();
	ASSERT_TRUE(out.write(audio.data() + split, audio.size() - split, abort));
	out.finish();
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	ASSERT_FALSE(out.failed()) << out.last_error();
	const auto silence = std::llround(out.starved_seconds() * 48000);
	EXPECT_EQ(out.recovered_underruns(), 0u);
	EXPECT_EQ(out.played_bytes(), audio.size());
	out.close();
	audio.insert(audio.begin() + split, size_t(silence) * 4, 0);
	EXPECT_EQ(read_all(record), audio);
}

// A paused output cannot free space. A writer waiting for that space still has
// to let the player stop, without a resume or a device timeout.
TEST(FakeDevice, CancelAWriteToAFullPausedQueue) {
	FakeDevices devices("cancel", "pcm.arietta_fake_cancel { type arietta_fake rates [ 48000 ] formats [ S16_LE ] }");
	AlsaOutput out("arietta_fake_cancel");
	ASSERT_NO_FATAL_FAILURE(open_stereo16(out));
	out.set_paused(true);
	const test_files::Bytes audio(48000 * 4 * 3, 0);
	std::atomic<bool> abort{false}, done{false};
	bool accepted = false;
	std::thread writer([&] {
		accepted = out.write(audio.data(), audio.size(), abort);
		done = true;
	});
	for (int i = 0; i < 200 && !out.written_bytes() && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	EXPECT_GT(out.written_bytes(), 0u);
	EXPECT_LT(out.written_bytes(), audio.size());
	EXPECT_FALSE(done);
	abort = true;
	for (int i = 0; i < 200 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	EXPECT_TRUE(done);
	if (!done) out.set_paused(false);
	writer.join();
	EXPECT_FALSE(accepted);
	EXPECT_FALSE(out.failed()) << out.last_error();
	EXPECT_EQ(out.starved_seconds(), 0);
}

TEST(FakeDevice, AJumpOnADeviceThatHoldsMoreThanASecondLosesNothingOfTheNewPlace) {
	FakeDevices devices("long-buffer", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_long { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  least_buffer_bytes 576000  record \"" << record << "\" }\n";
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 48000;
	format.channels = 2;
	format.pcm = PcmFormat::S32;
	format.bits = 24;
	const auto counted = [](int32_t from, size_t frames) {
		std::vector<uint8_t> bytes;
		for (size_t i = 0; i < frames; ++i)
			for (int c = 0; c < 2; ++c) {
				const uint32_t v = uint32_t(from + int32_t(i)) << 8;
				for (int b = 0; b < 4; ++b) bytes.push_back(uint8_t(v >> (8 * b)));
			}
		return bytes;
	};
	const std::vector<uint8_t> before = counted(1, 48000 * 3), after = counted(1000001, 48000 * 2);
	AlsaOutput out("arietta_fake_long");   // no clock trusted: a device that is no card
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
	const std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(before.data(), before.size(), abort));
	out.discard();
	ASSERT_TRUE(out.write(after.data(), after.size(), abort));
	out.finish();
	for (int i = 0; i < 1000 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.close();
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 8 <= got.size(); i += 8)
		left.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24) >> 8);
	size_t strange = 0;
	const std::vector<Stretch> parts = stretches_of(left, &strange);
	std::string seen;
	for (const Stretch& p : parts) seen += std::to_string(p.first) + ".." + std::to_string(p.last) + " ";
	ASSERT_FALSE(parts.empty()) << seen;
	EXPECT_EQ(parts.back().first, 1000001) << seen;
	EXPECT_EQ(parts.back().last, 1000000 + 48000 * 2) << seen;
	for (size_t i = 0; i + 1 < parts.size(); ++i) EXPECT_LT(parts[i].last, 1000000) << seen;
}

TEST(FakeDevice, PauseAndSeekOnADeviceWhosePositionMovesBy1ms) { pause_and_seek_on_a_device_that_moves_in_steps(1); }
TEST(FakeDevice, PauseAndSeekOnADeviceWhosePositionMovesBy25ms) { pause_and_seek_on_a_device_that_moves_in_steps(25); }

// An HDMI output that takes even channel counts only (2, 4, 6, 8, named as the HDA driver names
// them): a file of three channels and a mono file are played, each channel where it belongs and
// the rest silent.
TEST(FakeDevice, AnOutputThatTakesEvenChannelCountsOnly) {
	FakeDevices devices("even", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_even { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  channels [ 2 4 6 8 ]"
	       "  chmaps [ \"FL,FR\" \"FL,FR,RL,RR\" \"FL,FR,FC,LFE,RL,RR\" \"FL,FR,FC,LFE,RL,RR,SL,SR\" ]  record \"" << record << "\" }\n";
	for (unsigned channels : {3u, 1u}) {
		SCOPED_TRACE(std::to_string(channels) + " channels");
		// Channel c holds c + 1 times a small count, so that each can be told apart.
		test_files::Bytes bytes;
		const size_t frames = 48000 / 4;
		for (size_t i = 0; i < frames; ++i)
			for (unsigned c = 0; c < channels; ++c)
				for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t((c + 1) * 1000 + i % 7) >> (8 * b)));
		const std::string file = test_files::write_file("even-" + std::to_string(channels) + ".wav", test_files::wav(channels, 48000, 24, bytes));
		auto out = std::make_unique<AlsaOutput>("arietta_fake_even");
		out->set_trust_clock(true);
		const Played p = play(std::move(out), file, 10);
		ASSERT_TRUE(p.ended);
		EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
		for (const std::string& n : p.notices) std::printf("    notice: %s\n", n.c_str());
		const test_files::Bytes got = read_all(record);
		// What the card was opened with: the frame that holds the first sound tells its width.
		const unsigned width = channels == 3 ? 6 : 2;
		std::vector<int32_t> v;
		for (size_t i = 0; i + 4 <= got.size(); i += 4) v.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24) >> 8);
		ASSERT_GE(v.size(), frames * width);
		size_t at = 0;
		while (at < v.size() && v[at] == 0) ++at;
		at -= at % width;
		ASSERT_LT(at + width, v.size());
		if (channels == 3) {
			// Left, right and centre in their places, bass and surrounds silent.
			EXPECT_EQ(v[at + 0] / 1000, 1);
			EXPECT_EQ(v[at + 1] / 1000, 2);
			EXPECT_EQ(v[at + 2] / 1000, 3);
			EXPECT_EQ(v[at + 3], 0);
			EXPECT_EQ(v[at + 4], 0);
			EXPECT_EQ(v[at + 5], 0);
		} else {
			// One channel on both.
			EXPECT_EQ(v[at + 0] / 1000, 1);
			EXPECT_EQ(v[at + 1] / 1000, 1);
		}
	}
}

// The same without names for its channels (an HDMI output says none for counts above two when
// nothing is connected that would name them): three channels are mixed down to the two it names,
// and the listener is told.
TEST(FakeDevice, AnOutputThatTakesEvenChannelCountsOnlyAndNamesNone) {
	FakeDevices devices("even-unnamed", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_even_unnamed { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  channels [ 2 4 6 8 ]  record \"" << record << "\" }\n";
	test_files::Bytes bytes;
	const size_t frames = 48000 / 4;
	for (size_t i = 0; i < frames; ++i)
		for (unsigned c = 0; c < 3; ++c)
			for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t(100000) >> (8 * b)));
	const std::string file = test_files::write_file("even-unnamed.wav", test_files::wav(3, 48000, 24, bytes));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_even_unnamed");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	bool mixed = false;
	for (const std::string& n : p.notices) {
		std::printf("    notice: %s\n", n.c_str());
		mixed = mixed || n.find("mixes it down") != std::string::npos;
	}
	EXPECT_TRUE(mixed);
	// Two channels of float audio in S32: the same level in both (left and centre, right and centre).
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> v;
	for (size_t i = 0; i + 4 <= got.size(); i += 4) v.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24));
	ASSERT_GE(v.size(), frames * 2);
	size_t at = 0;
	while (at < v.size() && v[at] == 0) ++at;
	at -= at % 2;
	ASSERT_LT(at + 2000, v.size());
	EXPECT_NE(v[at + 1000], 0);
	EXPECT_NEAR(double(v[at + 1000]), double(v[at + 1001]), 2.0) << "left and right differ";
}

static void recover_underrun(double lead) {
	FakeDevices devices("recover", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_recover { type arietta_fake rates [ 48000 ] formats [ S16_LE ] xrun_after 0.2 record \"" << record << "\" }\n";
	test_files::Bytes bytes(48000 * 4, 0);
	std::fill(bytes.end() - 4800 * 4, bytes.end(), 0x12);
	const std::string file = test_files::write_file("recover.wav", test_files::wav(2, 48000, 16, bytes));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_recover");
	out->set_lead_in(lead);
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 5);
	ASSERT_TRUE(p.ended);
	ASSERT_TRUE(p.errors.empty()) << p.errors.front();
	const auto played = read_all(record);
	EXPECT_EQ(std::count(played.begin(), played.end(), 0x12), 4800 * 4);
	EXPECT_EQ(std::count(p.notices.begin(), p.notices.end(), "recovered from 1 device underrun"), 1);
}

TEST(FakeDevice, ReportsOneRecoveredUnderrunAndPlaysTheTail) { recover_underrun(0); }
TEST(FakeDevice, ReportsOneRecoveredUnderrunWithLeadIn) { recover_underrun(0.05); }

// A device whose first start fails with "broken pipe" (a USB device whose feedback is not
// running yet): it is made ready again and every sample is played, the first ones too.
TEST(FakeDevice, AFirstStartThatFails) {
	FakeDevices devices("first-start", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_first { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  fail_first_start true  record \"" << record << "\" }\n";
	test_files::Bytes bytes;
	const size_t frames = 48000 / 2;
	for (size_t i = 0; i < frames * 2; ++i) {
		const uint32_t v = uint32_t(i + 1);
		for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(v >> (8 * b)));
	}
	const std::string file = test_files::write_file("first-start.wav", test_files::wav(2, 48000, 24, bytes));
	auto out = std::make_unique<AlsaOutput>("arietta_fake_first");
	out->set_trust_clock(true);
	const Played p = play(std::move(out), file, 10);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << (p.errors.empty() ? "" : p.errors[0]);
	for (const auto& n : p.notices) EXPECT_EQ(n.find("device underrun"), std::string::npos);
	const std::vector<int32_t> got = samples_in(read_all(record), "S32_LE", 24);
	ASSERT_GE(got.size(), frames * 2);
	size_t first = 0;
	while (first < got.size() && got[first] == 0) ++first;
	ASSERT_LT(first, got.size());
	EXPECT_EQ(got[first], 1) << "the first samples were lost";
	for (size_t i = 0; i < frames * 2 && first + i < got.size(); ++i) ASSERT_EQ(got[first + i], int32_t(i + 1)) << "sample " << i;
}

// --- Systems without PipeWire ------------------------------------------------------------------
//
// Where PipeWire does not run, the shared way is ALSA's default device: on a system with
// PulseAudio its plugin, on a system with ALSA alone a plug in front of ALSA's mixer (dmix),
// which runs at one rate and in one format. The stand-ins introduce themselves as those do.

// What ALSA's plugins say of themselves: four of these dumps were written by alsa-lib here
// (plug, rate, route, file), dmix and the soft volume as their code in alsa-lib writes them,
// PulseAudio's plugin by the name it gives itself.
TEST(AlsaWay, WhatThePluginsSayOfThemselves) {
	AlsaWay w = read_alsa_way("Plug PCM: Null PCM\n");
	EXPECT_EQ(w.chain, (std::vector<std::string>{"Plug PCM", "Null PCM"}));
	EXPECT_TRUE(w.unchecked.empty());
	EXPECT_TRUE(w.server.empty());

	w = read_alsa_way("Plug PCM: File PCM (file=/dev/null)\nSlave: Null PCM\n");
	EXPECT_EQ(w.chain, (std::vector<std::string>{"Plug PCM", "File PCM (file=/dev/null)", "Null PCM"}));
	EXPECT_TRUE(w.unchecked.empty());

	w = read_alsa_way("Rate conversion PCM (48000)\nConverter: libspeex (external)\nProtocol version: 10003\nSlave: Null PCM\n");
	EXPECT_EQ(w.chain, (std::vector<std::string>{"Rate conversion PCM (48000)", "Null PCM"}));
	ASSERT_EQ(w.unchecked.size(), 1u);
	EXPECT_NE(w.unchecked[0].words.find("Rate conversion PCM"), std::string::npos);

	w = read_alsa_way("Route conversion PCM\n  Transformation table:\n    0 <- 0\nSlave: Null PCM\n");
	ASSERT_EQ(w.unchecked.size(), 1u);
	EXPECT_NE(w.unchecked[0].words.find("Route conversion PCM"), std::string::npos);

	// ALSA's mixer names the card behind it on a line of its own.
	w = read_alsa_way("Plug PCM: Direct Stream Mixing PCM\nIts setup is:\n  stream       : PLAYBACK\n  rate         : 48000\n"
	                  "Hardware PCM card 2 'USB Audio DAC' device 0 subdevice 0\nIts setup is:\n  stream       : PLAYBACK\n");
	EXPECT_TRUE(w.mixes);
	EXPECT_EQ(w.card, 2);
	EXPECT_EQ(w.device, 0u);
	ASSERT_EQ(w.unchecked.size(), 1u);
	EXPECT_NE(w.unchecked[0].words.find("dmix"), std::string::npos);
	EXPECT_EQ(w.card_name, "USB Audio DAC");
	EXPECT_EQ(w.words(), "USB Audio DAC through ALSA's mixer (dmix)");

	// A soft volume's control is called "PCM" more often than not: no plugin of its own.
	w = read_alsa_way("Soft volume PCM\nControl: PCM Playback Volume\nmin_dB: -51\nmax_dB: 0\nresolution: 256\nSlave: Plug PCM: Direct Stream Mixing PCM\n"
	                  "Hardware PCM card 0 'HDA Intel PCH' device 0 subdevice 0\n");
	EXPECT_EQ(w.chain, (std::vector<std::string>{"Soft volume PCM", "Plug PCM", "Direct Stream Mixing PCM", "Hardware PCM card 0 'HDA Intel PCH' device 0 subdevice 0"}));
	EXPECT_EQ(w.unchecked.size(), 2u);
	EXPECT_EQ(w.card, 0);

	w = read_alsa_way("ALSA <-> PulseAudio PCM I/O Plugin\nIts setup is:\n  stream       : PLAYBACK\n");
	EXPECT_EQ(w.server, "PulseAudio");
	EXPECT_EQ(w.words(), "PulseAudio");
	ASSERT_EQ(w.unchecked.size(), 1u);
	EXPECT_NE(w.unchecked[0].words.find("what PulseAudio does with the samples"), std::string::npos);

	w = read_alsa_way("BlueALSA\n");
	EXPECT_TRUE(w.bluetooth);

	// A card itself, named "default" in a configuration file.
	w = read_alsa_way("Hardware PCM card 1 'X' device 3 subdevice 0\n");
	EXPECT_EQ(w.card, 1);
	EXPECT_EQ(w.card_name, "X");
	EXPECT_EQ(w.words(), "");
	EXPECT_EQ(w.device, 3u);
	EXPECT_TRUE(w.unchecked.empty());
}

namespace {

// A system without PipeWire, as far as this program can tell: the runtime folder it is looked
// for in has no socket.
struct NoPipeWire {
	std::filesystem::path dir = test_files::temp_dir() / "no-pipewire";
	std::string dir_before, remote_before;
	bool had_dir = false, had_remote = false;
	NoPipeWire() {
		std::filesystem::create_directories(dir);
		if (const char* v = std::getenv("PIPEWIRE_RUNTIME_DIR")) had_dir = true, dir_before = v;
		if (const char* v = std::getenv("PIPEWIRE_REMOTE")) had_remote = true, remote_before = v;
		setenv("PIPEWIRE_RUNTIME_DIR", dir.c_str(), 1);
		unsetenv("PIPEWIRE_REMOTE");
	}
	~NoPipeWire() {
		if (had_dir) setenv("PIPEWIRE_RUNTIME_DIR", dir_before.c_str(), 1);
		else unsetenv("PIPEWIRE_RUNTIME_DIR");
		if (had_remote) setenv("PIPEWIRE_REMOTE", remote_before.c_str(), 1);
	}
};

// A tone of 1 kHz at half of full scale, 24 bits, stereo.
std::string tone_file(const std::string& name, uint32_t rate, double seconds) {
	test_files::Bytes bytes;
	const size_t frames = size_t(rate * seconds);
	for (size_t i = 0; i < frames; ++i) {
		const int32_t v = int32_t(std::lround(0.5 * 8388607.0 * std::sin(2 * M_PI * 1000.0 * double(i) / rate)));
		for (int c = 0; c < 2; ++c)
			for (int b = 0; b < 3; ++b) bytes.push_back(uint8_t(uint32_t(v) >> (8 * b)));
	}
	return test_files::write_file(name, test_files::wav(2, rate, 24, bytes));
}

struct PlayedWithPath {
	Played played;
	std::string path;                  // the last path line
	std::vector<std::string> stages;   // Arietta's own steps on the way
};

PlayedWithPath play_shared(const std::string& file) {
	PlayedWithPath out;
	std::mutex m;
	std::string why;
	std::unique_ptr<Output> device = open_output(Route::Shared, "", OutputOptions{}, &why);
	EXPECT_TRUE(device) << why;
	if (!device) return out;
	Player player(std::move(device));
	PlayerEvents events;
	events.on_error = [&](const std::string& e) {
		std::lock_guard lock(m);
		out.played.errors.push_back(e);
	};
	events.on_track = [&](const NowPlaying& now) {
		std::lock_guard lock(m);
		out.path = now.output_path;
		out.stages = now.stages;
	};
	events.on_output_path = [&](const std::string& p) {
		std::lock_guard lock(m);
		out.path = p;
	};
	player.set_events(events);
	std::atomic<bool> done{false};
	std::thread t([&] {
		player.run({TrackRef{file}});
		done = true;
	});
	const auto start = std::chrono::steady_clock::now();
	while (!done && std::chrono::steady_clock::now() - start < std::chrono::seconds(15)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	out.played.ended = done;
	if (!done) player.stop();
	t.join();
	std::printf("    the path: %s\n", out.path.c_str());
	return out;
}

// Where a 1 kHz tone crosses zero upwards, counted over the middle of what was played: the
// tone's frequency as it would be heard at `rate`.
double heard_frequency(const std::vector<int32_t>& left, uint32_t rate) {
	const size_t from = left.size() / 4, to = left.size() * 3 / 4;
	size_t first = 0, last = 0, crossings = 0;
	for (size_t i = from + 1; i < to; ++i)
		if (left[i - 1] < 0 && left[i] >= 0) {
			if (!crossings) first = i;
			last = i;
			++crossings;
		}
	return crossings > 1 ? double(crossings - 1) * rate / double(last - first) : 0;
}

}  // namespace

// ALSA alone: a plug in front of dmix, which takes 48 kHz in 16 bits and nothing else. The
// player sees that (ALSA's own conversions are off) and converts with its own resampler and
// dither; the path line names dmix among what is not checked, and never says "bit-perfect".
TEST(WithoutPipeWire, TheSharedWayIsAlsasDefaultDeviceThroughDmix) {
	NoPipeWire none;
	FakeDevices devices("dmix", "");
	const std::string record = devices.path("played.raw");
	devices.as_default("{ type plug  slave.pcm { type arietta_fake  rates [ 48000 ]  formats [ S16_LE ]  calls_itself \"Direct Stream Mixing PCM\"  record \"" + record + "\" } }");

	std::string why;
	const std::vector<DeviceCaps> shared = list_outputs(Route::Shared, &why);
	ASSERT_EQ(shared.size(), 1u) << why;
	EXPECT_EQ(shared[0].id, "default");
	EXPECT_TRUE(shared[0].is_default);
	EXPECT_EQ(shared[0].rates, (std::vector<uint32_t>{48000}));
	EXPECT_EQ(shared[0].max_bits, 16u);
	EXPECT_NE(shared[0].name.find("through ALSA's mixer (dmix)"), std::string::npos) << shared[0].name;
	EXPECT_NE(route_words(Route::Shared).find("ALSA's default device"), std::string::npos) << route_words(Route::Shared);

	const PlayedWithPath p = play_shared(tone_file("dmix-tone.wav", 44100, 1.5));
	ASSERT_TRUE(p.played.ended);
	EXPECT_TRUE(p.played.errors.empty()) << (p.played.errors.empty() ? "" : p.played.errors[0]);
	EXPECT_NE(p.path.find("not bit-perfect: reduced to 16 bits"), std::string::npos) << p.path;
	EXPECT_NE(p.path.find("dmix"), std::string::npos) << p.path;
	EXPECT_NE(p.path.find("48.0 kHz"), std::string::npos) << p.path;
	EXPECT_NE(p.path.find("44.1 kHz resampled to 48.0 kHz by Arietta"), std::string::npos) << p.path;

	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 4 <= got.size(); i += 4) left.push_back(int16_t(got[i] | (got[i + 1] << 8)));
	// A second and a half at 48 kHz (a little more or less where the stream began and ended).
	EXPECT_NEAR(double(left.size()) / 48000.0, 1.5, 0.15);
	// The tone is still 1 kHz played at 48 kHz: it was resampled, not handed over at the wrong rate.
	EXPECT_NEAR(heard_frequency(left, 48000), 1000.0, 2.0);
	int32_t peak = 0;
	for (size_t i = left.size() / 4; i < left.size() * 3 / 4; ++i) peak = std::max(peak, std::abs(left[i]));
	EXPECT_NEAR(peak, 16384, 200);
}

// PulseAudio through its ALSA plugin takes any rate and format: the samples go as they are, and
// what PulseAudio then does with them is named among what is not checked.
TEST(WithoutPipeWire, TheSharedWayIsPulseAudioThroughAlsasDefaultDevice) {
	NoPipeWire none;
	FakeDevices devices("pulse", "");
	const std::string record = devices.path("played.raw");
	devices.as_default("{ type arietta_fake  rates [ 44100 48000 96000 ]  formats [ S16_LE S32_LE FLOAT_LE ]  calls_itself \"ALSA <-> PulseAudio PCM I/O Plugin\"  record \"" + record + "\" }");

	std::string why;
	const std::vector<DeviceCaps> shared = list_outputs(Route::Shared, &why);
	ASSERT_EQ(shared.size(), 1u) << why;
	EXPECT_EQ(shared[0].name, "PulseAudio");

	const std::string file = tone_file("pulse-tone.wav", 44100, 1.0);
	const PlayedWithPath p = play_shared(file);
	ASSERT_TRUE(p.played.ended);
	EXPECT_TRUE(p.played.errors.empty()) << (p.played.errors.empty() ? "" : p.played.errors[0]);
	EXPECT_EQ(p.path.find("bit-perfect"), std::string::npos) << p.path;
	EXPECT_NE(p.path.find("what PulseAudio does with the samples"), std::string::npos) << p.path;
	EXPECT_NE(p.path.find("to PulseAudio"), std::string::npos) << p.path;

	// Every sample as the file has it, at the top of 32-bit words.
	const test_files::Bytes wav = read_all(file);
	const test_files::Bytes got = read_all(record);
	// Both from their first sound (the tone begins at zero; a device may get silence first).
	size_t at = 0, i0 = wav.size() - size_t(44100 * 1.0) * 6;
	while (at + 8 <= got.size() && got[at + 1] == 0 && got[at + 2] == 0 && got[at + 3] == 0) at += 8;
	while (i0 + 6 <= wav.size() && wav[i0] == 0 && wav[i0 + 1] == 0 && wav[i0 + 2] == 0) i0 += 6;
	const size_t data = i0;
	size_t compared = 0;
	for (size_t i = data; i + 3 <= wav.size() && at + 4 <= got.size(); i += 3, at += 4, ++compared) {
		ASSERT_EQ(got[at], 0) << "sample " << compared;
		ASSERT_EQ(got[at + 1], wav[i]) << "sample " << compared;
		ASSERT_EQ(got[at + 2], wav[i + 1]) << "sample " << compared;
		ASSERT_EQ(got[at + 3], wav[i + 2]) << "sample " << compared;
	}
	EXPECT_GE(compared, size_t(44100 * 2 * 0.95));
}

// DSD over PCM was allowed for "the default output" while that was a DAC of PipeWire's. Without
// PipeWire the default is ALSA's, which may lead to any device: nobody has allowed it for that one.
TEST(WithoutPipeWire, DopThatWasAllowedForAnotherDefaultStaysThere) {
	NoPipeWire none;
	FakeDevices devices("dopfor", "");
	devices.as_default("{ type arietta_fake  rates [ 44100 176400 ]  formats [ S32_LE ] }");
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.bits = 1;
	dsd.channels = 2;
	dsd.rate = 2822400;
	OutputOptions how;
	how.allow_dop = true;
	how.trust_virtual = true;            // (a stand-in for a card of its own: taken for one)
	how.default_device = std::make_shared<DefaultDevice>(DefaultDevice::Device{"alsa_output.usb-A_DAC-00.analog-stereo", "A DAC"});
	std::string why;
	{
		const auto out = open_output(Route::Shared, "", how, &why);
		ASSERT_TRUE(out) << why;
		EXPECT_FALSE(out->open(dsd, &why)) << "DSD over PCM went to a device it was not allowed for";
		EXPECT_NE(why.find("it is allowed for another output"), std::string::npos) << why;
		EXPECT_EQ(how.default_device->dop_for().name, "A DAC");
	}
	// None was named yet: it is the first this leads to, and is known by that from then on.
	how.default_device = std::make_shared<DefaultDevice>();
	{
		const auto out = open_output(Route::Shared, "", how, &why);
		ASSERT_TRUE(out->open(dsd, &why)) << why;
		EXPECT_EQ(how.default_device->dop_for().id.rfind("alsa:", 0), 0u) << how.default_device->dop_for().id;
		EXPECT_EQ(how.default_device->now().id, how.default_device->dop_for().id);
		out->close();
		EXPECT_TRUE(how.default_device->now().id.empty());
		EXPECT_TRUE(out->open(dsd, &why)) << why;
	}
}

// Where the default leads is said while there is a stream, in a device opened for it or in one that ran on
// from the stream before, and at no other time: DSD over PCM is allowed by that word.
TEST(WithoutPipeWire, WhereTheDefaultLeadsIsSaidForAsLongAsThereIsAStream) {
	NoPipeWire none;
	FakeDevices devices("leads", "");
	devices.as_default("{ type arietta_fake  rates [ 48000 176400 ]  formats [ S32_LE ] }");
	OutputOptions how;
	how.allow_dop = how.dop_only = true;
	how.trust_virtual = how.trust_clock = true;
	how.lead_in = 0.05;                  // (a receiver: its device runs on between two streams)
	how.default_device = std::make_shared<DefaultDevice>(DefaultDevice::Device{"alsa_output.usb-A_DAC-00.analog-stereo", "A DAC"});
	const auto now = [&] { return how.default_device->now().id; };
	std::string why;
	const auto out = open_output(Route::Shared, "", how, &why);
	ASSERT_TRUE(out) << why;
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.bits = 1;
	dsd.channels = 2;
	dsd.rate = 2822400;
	EXPECT_FALSE(out->open(dsd, &why));
	EXPECT_EQ(now(), "") << "nothing plays there";
	out->close();
	EXPECT_EQ(now(), "");
	AudioFormat pcm;
	pcm.kind = SampleKind::PCM;
	pcm.pcm = PcmFormat::S16;
	pcm.bits = 16;
	pcm.rate = 48000;
	pcm.channels = 2;
	std::string first;
	for (int i = 0; i < 3; ++i) {
		SCOPED_TRACE(i);
		ASSERT_TRUE(out->open(pcm, &why)) << why;
		EXPECT_NE(now(), "");
		if (i == 0) first = now();
		EXPECT_EQ(now(), first);
		const std::vector<uint8_t> quiet(48000 / 10 * 4, 0);
		std::atomic<bool> abort{false};
		ASSERT_TRUE(out->write(quiet.data(), quiet.size(), abort));
		out->finish();
		for (int n = 0; n < 1000 && !out->finished(); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		out->close();
		EXPECT_EQ(now(), "");
	}
	EXPECT_EQ(how.default_device->dop_for().name, "A DAC");
	const DeviceCaps system = default_output_now();
	EXPECT_NE(system.id, "default") << "no device, and DSD over PCM would be allowed for it";
}

// Neither PipeWire nor a default device that opens: no output, and why, in words.
TEST(WithoutPipeWire, NothingToPlayToSaysWhy) {
	NoPipeWire none;
	FakeDevices devices("nothing", "");
	devices.as_default("{ type hw  card 77 }");
	std::string why;
	EXPECT_TRUE(list_outputs(Route::Shared, &why).empty());
	EXPECT_NE(why.find("PipeWire"), std::string::npos) << why;
	EXPECT_NE(why.find("default"), std::string::npos) << why;
}

// ALSA's default device leads to PipeWire on most systems of today. Where PipeWire is not there it
// is not opened at all: PipeWire's plugin then starts and stops a thread of its own, and before
// 1.6.12 now and then waited for that thread for ever (on Ubuntu 26.04 the app's tests stood still
// for four hours in it). The stand-in takes the plugin's place and would open.
TEST(WithoutPipeWire, ADefaultDeviceThatLeadsToPipeWireIsNotOpened) {
	NoPipeWire none;
	int n = 0;
	for (const char* definition : {"{ type pipewire }", "{ type plug  slave.pcm { type pipewire } }", "{ type plug  slave.pcm \"arietta_named\" }", "\"arietta_named\"", "{ type asym  playback.pcm \"arietta_named\"  capture.pcm \"null\" }"}) {
		SCOPED_TRACE(definition);
		FakeDevices devices("leads-" + std::to_string(++n), "pcm.arietta_named { type pipewire }\npcm.arietta_card { type hw  card 77 }");
		devices.as_default(std::string(definition) + "\npcm_type.pipewire { lib \"" ARIETTA_FAKE_ALSA_PLUGIN "\"  open \"_snd_pcm_arietta_fake_open\" }");
		std::string why;
		EXPECT_TRUE(list_outputs(Route::Shared, &why).empty());
		EXPECT_NE(why.find("leads to PipeWire, which is not running"), std::string::npos) << why;
		EXPECT_TRUE(alsa_leads_to_pipewire("default"));
		EXPECT_FALSE(alsa_leads_to_pipewire("arietta_card"));
		EXPECT_FALSE(alsa_leads_to_pipewire("null"));
		EXPECT_FALSE(alsa_leads_to_pipewire("hw:0,0"));
		EXPECT_FALSE(alsa_leads_to_pipewire("there-is-no-such-device"));
		AlsaOutput out("default");
		std::string error;
		AudioFormat cd;
		cd.rate = 44100, cd.channels = 2, cd.bits = 16;
		EXPECT_FALSE(out.open(cd, &error));
		EXPECT_NE(error.find("leads to PipeWire, which is not running"), std::string::npos) << error;
	}
}

// A loop of ours is in its thread once start_thread_loop() is back: only then is a stop heard by a
// PipeWire before 1.6.12. Where the thread is not in the loop yet, what is asked of the loop runs in
// the asking thread, which is how this tells (some of the rounds, with pw_thread_loop_start alone).
TEST(PwLoop, IsInItsThreadOnceItIsStarted) {
	pw_init(nullptr, nullptr);
	for (int i = 0; i < 300; ++i) {
		pw_thread_loop* loop = new_thread_loop("arietta-test");
		ASSERT_NE(loop, nullptr);
		start_thread_loop(loop);
		// Asked without waiting inside PipeWire: before 1.6 that wants the loop's lock held, or it hangs.
		static std::atomic<int> ran;   // 1: in the loop's thread, 2: in this one
		ran = 0;
		const std::thread::id here = std::this_thread::get_id();
		pw_loop_invoke(pw_thread_loop_get_loop(loop), [](spa_loop*, bool, uint32_t, const void* asker, size_t, void*) {
			ran = *static_cast<const std::thread::id*>(asker) == std::this_thread::get_id() ? 2 : 1;
			return 0;
		}, 0, &here, sizeof here, false, nullptr);
		for (int waited = 0; ran == 0 && waited < 5000; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		EXPECT_EQ(ran, 1) << "round " << i;
		pw_thread_loop_stop(loop);
		pw_thread_loop_destroy(loop);
	}
}

// A Dolby Digital stream for a receiver, paused and resumed, then a jump: the device runs on with
// pause bursts all the while, so that the receiver keeps the stream (until 2026-12-06 the device
// was stopped, and an AV receiver took half a second to find the stream again each time). What
// the stand-in played is read as a receiver reads it: one burst after the other, each whole
// (every data burst its 1536 frames, every pause burst its 3), with nothing between; the
// stream's bursts in order with none lost or twice (a pause goes on from the burst it was cut
// at), then the new stream's from its first. The pause is cut within a burst or so of being
// asked for: what the device held was taken back, as far as a burst's beginning.
void a_coded_stream_paused_and_moved(const char* format) {
	SCOPED_TRACE(format);
	const std::string name = std::string("coded-") + format;
	FakeDevices devices(name, "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app) << "pcm.arietta_fake_receiver { type arietta_fake  rates [ 48000 ]  channels [ 2 ]  formats [ " << format
	                                                           << " ]  record \"" << record << "\" }\n";
	const std::vector<test_files::Bytes> first = dolby_test::frames(false, 3.0, 71), second = dolby_test::frames(false, 0.6, 72);
	std::vector<test_files::Bytes> bursts;
	for (const auto& f : first) bursts.push_back(dolby_test::burst(false, f));
	const size_t from_first = bursts.size();
	for (const auto& f : second) bursts.push_back(dolby_test::burst(false, f));
	const auto joined = [&](size_t from, size_t to) {
		test_files::Bytes out;
		for (size_t i = from; i < to; ++i) out.insert(out.end(), bursts[i].begin(), bursts[i].end());
		return out;
	};
	AlsaOutput out("arietta_fake_receiver");
	out.set_trust_plugins(true);   // a plugin, standing in for a card's own device
	out.set_trust_clock(true);
	out.set_lead_in(0.1);
	std::string why;
	ASSERT_TRUE(out.open(coded_format(Coding::Ac3, 48000, 6, false), &why)) << why;
	const std::atomic<bool> abort{false};
	const test_files::Bytes a = joined(0, from_first), b = joined(from_first, bursts.size());
	const auto start = std::chrono::steady_clock::now();
	std::thread writer([&] { out.write(a.data(), a.size(), abort); });
	std::this_thread::sleep_until(start + std::chrono::milliseconds(900));
	out.set_paused(true);
	std::this_thread::sleep_until(start + std::chrono::milliseconds(1400));
	out.set_paused(false);
	std::this_thread::sleep_until(start + std::chrono::milliseconds(2000));
	writer.join();
	out.discard();
	ASSERT_TRUE(out.write(b.data(), b.size(), abort));
	out.finish();
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	out.close();

	// The words as the receiver gets them, two to a frame.
	const test_files::Bytes got = read_all(record);
	const size_t sample = std::string(format) == "S32_LE" ? 4 : 2;
	std::vector<uint8_t> words;
	for (size_t i = 0; i + sample <= got.size(); i += sample) words.insert(words.end(), got.begin() + long(i + sample - 2), got.begin() + long(i + sample));
	const size_t frames = words.size() / 4;
	ASSERT_GT(frames, 48000u * 2);
	struct Seen {
		size_t at, span;
		unsigned type;
	};
	std::vector<Seen> seen;
	for (size_t f = 0; f + 1 < frames; ++f)
		if (burst_begins(words.data() + f * 4, 2)) {
			if (!seen.empty()) seen.back().span = f - seen.back().at;
			seen.push_back({f, frames - f, unsigned(words[f * 4 + 4] | words[f * 4 + 5] << 8) & 0x1F});
		}
	ASSERT_FALSE(seen.empty());
	EXPECT_EQ(seen.front().at, 0u) << "something before the first burst";
	EXPECT_EQ(seen.front().type, 3u) << "the silence before the music is not pause bursts";
	// What each data burst is: a burst of the streams, by its bytes.
	std::vector<long> order;
	std::vector<std::pair<double, double>> pauses;   // runs of pause bursts: where they begin, how long (seconds)
	size_t faults = 0;
	for (size_t i = 0; i < seen.size(); ++i) {
		const Seen& s = seen[i];
		if (s.type == 3) {
			if (s.span != 3) ++faults;
			if (i == 0 || seen[i - 1].type != 3) pauses.push_back({s.at / 48000.0, 0});
			pauses.back().second += s.span / 48000.0;
			continue;
		}
		if (s.span != 1536) {
			++faults;
			continue;
		}
		const test_files::Bytes body(words.begin() + long(s.at * 4), words.begin() + long((s.at + 1536) * 4));
		long index = -1;
		for (size_t k = 0; k < bursts.size(); ++k)
			if (bursts[k] == body) index = long(k);
		order.push_back(index);
	}
	EXPECT_EQ(faults, 0u) << "bursts cut short or not where the one before ends";
	std::string runs;
	for (const auto& p : pauses) runs += std::to_string(p.first) + "+" + std::to_string(p.second) + " ";
	// The lead, the pause, the jump's gap.
	ASSERT_EQ(pauses.size(), 3u) << runs;
	EXPECT_NEAR(pauses[0].second, 0.1, 0.01) << runs;
	EXPECT_GT(pauses[1].first, 0.85) << runs;
	EXPECT_LT(pauses[1].first, 0.98) << runs;     // a fifth of a second later if what the device held were not taken back
	EXPECT_NEAR(pauses[1].second, 0.5, 0.08) << runs;
	EXPECT_LT(pauses[2].second, 0.3) << runs;
	// The first stream from its first burst to where the jump came, every burst once; then the
	// second stream whole.
	ASSERT_FALSE(order.empty());
	size_t k = 0;
	for (; k < order.size() && order[k] == long(k); ++k) {}
	EXPECT_GT(k, 40u);
	EXPECT_LT(k, from_first);
	ASSERT_EQ(order.size(), k + bursts.size() - from_first) << "after burst " << k;
	for (size_t j = k; j < order.size(); ++j) EXPECT_EQ(order[j], long(from_first + j - k)) << j;
}

TEST(FakeDevice, ACodedStreamKeepsTheReceiverThroughPausesAndJumps) {
	DOLBY_TEST_NEEDS("ac3");
	a_coded_stream_paused_and_moved("S16_LE");
	a_coded_stream_paused_and_moved("S32_LE");
}

// Jumps one right after the other on an output that keeps a receiver's signal (another click on a
// song a moment after the first): the card runs on with silence through every one and is started
// once, and the last music comes behind nothing but the silence of the jumps. A jump that found
// nothing of the music in the card to fade (only the silence of the jump before it) stopped the
// card until 2026-12-13, and what came next began behind the whole lead again: an AV receiver over
// HDMI had to find the signal anew, and the first half second of the song was not heard.
// Clicks on songs at any moment, as a listener makes them: the player throws away what it
// queued and writes the new song as fast as the output takes it, the next click coming anywhere
// from at once to a second later. A receiver's device must run on through every one of them.
TEST(FakeDevice, AReceiversSignalIsKeptThroughClicksAtAnyMoment) {
	FakeDevices devices("any-clicks", "");
	const std::string starts = devices.path("starts");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_screen { type arietta_fake  rates [ 44100 ]  formats [ S32_LE ]  starts \"" << starts << "\" }\n";
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 44100;
	format.channels = 2;
	format.pcm = PcmFormat::S16;
	format.bits = 16;
	AlsaOutput out("arietta_fake_screen");
	out.set_trust_plugins(true);
	out.set_trust_clock(true);
	out.set_lead_in(0.3);
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
	const std::atomic<bool> abort{false};
	std::vector<uint8_t> piece(441 * 4 * 2, 0);   // 20 ms of 16-bit stereo
	for (size_t i = 0; i < piece.size(); i += 2) piece[i] = 0x40;
	std::mt19937 chance(7);
	const auto play_for = [&](int ms) {
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (std::chrono::steady_clock::now() < until) ASSERT_TRUE(out.write(piece.data(), piece.size(), abort));
	};
	play_for(800);
	for (int click = 0; click < 40; ++click) {
		out.discard();
		play_for((int)(chance() % 600));
	}
	out.discard();
	out.close();
	const test_files::Bytes said = read_all(starts);
	EXPECT_EQ(std::count(said.begin(), said.end(), uint8_t('\n')), 1) << "the card was stopped and started again";
	EXPECT_EQ(out.recovered_underruns(), 0u);
}

// The silence that keeps a receiver's signal is not digital zero: an AV receiver over HDMI mutes on
// zero and unmutes with a fade of its own once it hears something, and lost a quarter second of a
// song so. It is the lowest bit of 24 going up and down (-138 dB), and the music after it is whole.
TEST(FakeDevice, TheSilenceForAReceiverIsNotDigitalZero) {
	FakeDevices devices("faint-lead", "");
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_screen { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  record \"" << record << "\" }\n";
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 48000;
	format.channels = 2;
	format.pcm = PcmFormat::S32;
	format.bits = 24;
	std::vector<uint8_t> music;
	for (size_t i = 0; i < 4800; ++i)
		for (int c = 0; c < 2; ++c) {
			const uint32_t v = uint32_t(1000 + int32_t(i)) << 8;
			for (int b = 0; b < 4; ++b) music.push_back(uint8_t(v >> (8 * b)));
		}
	AlsaOutput out("arietta_fake_screen");
	out.set_trust_plugins(true);
	out.set_trust_clock(true);
	out.set_lead_in(0.2);
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
	const std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(music.data(), music.size(), abort));
	out.finish();
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!out.finished() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	out.close();
	std::ifstream in(record, std::ios::binary);
	const std::vector<uint8_t> got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const size_t lead = 9600, frame = 8;
	ASSERT_GE(got.size(), (lead + 4800) * frame);
	const auto sample = [&](size_t f, int c) {
		int32_t v;
		std::memcpy(&v, got.data() + f * frame + c * 4, 4);
		return v;
	};
	for (size_t f = 0; f < lead; ++f)
		for (int c = 0; c < 2; ++c) ASSERT_EQ(sample(f, c), f % 2 == 0 ? 256 : -256) << "frame " << f;
	EXPECT_TRUE(std::equal(music.begin(), music.end(), got.begin() + lead * frame)) << "the music after it as it was";
}

TEST(FakeDevice, AReceiversSignalIsKeptThroughJumpsOneAfterTheOther) {
	FakeDevices devices("quick-jumps", "");
	const std::string record = devices.path("played.raw"), starts = devices.path("starts");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_screen { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  record \"" << record << "\"  starts \"" << starts << "\" }\n";
	AudioFormat format;
	format.kind = SampleKind::PCM;
	format.rate = 48000;
	format.channels = 2;
	format.pcm = PcmFormat::S32;
	format.bits = 24;
	const auto counted = [](int32_t from, size_t frames) {
		std::vector<uint8_t> bytes;
		for (size_t i = 0; i < frames; ++i)
			for (int c = 0; c < 2; ++c) {
				const uint32_t v = uint32_t(from + int32_t(i)) << 8;
				for (int b = 0; b < 4; ++b) bytes.push_back(uint8_t(v >> (8 * b)));
			}
		return bytes;
	};
	AlsaOutput out("arietta_fake_screen");
	out.set_trust_plugins(true);   // a plugin, standing in for a card's own device
	out.set_trust_clock(true);
	const double lead = 0.4;
	out.set_lead_in(lead);
	std::string why;
	ASSERT_TRUE(out.open(format, &why)) << why;
	const std::atomic<bool> abort{false};
	const std::vector<uint8_t> first = counted(1, 48000 / 2), last = counted(5000001, 48000 / 2);
	ASSERT_TRUE(out.write(first.data(), first.size(), abort));
	std::this_thread::sleep_for(std::chrono::milliseconds(700));   // behind the lead, the music heard
	for (int i = 0; i < 4; ++i) {
		out.discard();
		out.discard();   // nothing of the music in the card: the silence of the jump before
		const std::vector<uint8_t> few = counted(100000 * (i + 1), 48 * 3);
		ASSERT_TRUE(out.write(few.data(), few.size(), abort));
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
	}
	out.discard();
	ASSERT_TRUE(out.write(last.data(), last.size(), abort));
	out.finish();
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(out.finished());
	EXPECT_FALSE(out.failed()) << out.last_error();
	out.close();

	const test_files::Bytes said = read_all(starts);
	EXPECT_EQ(std::count(said.begin(), said.end(), uint8_t('\n')), 1) << "the card was stopped and started again";
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 8 <= got.size(); i += 8)
		left.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24) >> 8);
	while (!left.empty() && std::abs(left.back()) <= 1) left.pop_back();   // (the silence behind the end)
	const auto at = std::find(left.begin(), left.end(), 5000001);
	ASSERT_NE(at, left.end()) << "the last music was not played";
	EXPECT_EQ(left.end() - at, 48000 / 2) << "the last music was not played whole";
	size_t silent = 0;
	for (auto i = at; i != left.begin() && *(i - 1) == 0; --i) ++silent;
	EXPECT_LT(silent / 48000.0, lead - 0.1) << "silence before the last music: the lead again";
	EXPECT_GT(at - left.begin(), 48000 * 0.6) << "the first music was not heard before the jumps";
}

// A receiver's device that takes a buffer of two pieces only always runs "low", and the silence
// that keeps its signal is then written without end: the end of the stream is still told.
TEST(FakeDevice, TheEndIsToldOnAReceiversDeviceWithASmallBuffer) {
	FakeDevices devices("small-buffer", "");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_small { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  most_buffer_bytes 19200 }\n";   // 50 ms
	AlsaOutput out("arietta_fake_small");
	out.set_trust_plugins(true);
	out.set_trust_clock(true);
	out.set_lead_in(0.1);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 48000;
	f.channels = 2;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	const std::vector<uint8_t> bytes(12000 * f.frame_bytes(), 1);
	const std::atomic<bool> abort{false};
	ASSERT_TRUE(out.write(bytes.data(), bytes.size(), abort));
	out.finish();
	for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	EXPECT_TRUE(out.finished());
	EXPECT_EQ(out.played_bytes(), bytes.size());
	EXPECT_FALSE(out.failed()) << out.last_error();
}

// Music of another kind (16 bits, then the floats of a lossy file, then 24 bits) goes on in the
// running card where the card's own format stays the same: started once, so a receiver keeps the
// signal and no lead is waited for again; every sample whole. Another rate starts it anew.
TEST(FakeDevice, AReceiversSignalIsKeptFromOneKindOfMusicToTheNext) {
	FakeDevices devices("kinds-in-a-row", "");
	const std::string record = devices.path("played.raw"), starts = devices.path("starts");
	std::ofstream(devices.path("devices.conf"), std::ios::app)
	    << "pcm.arietta_fake_screen { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  record \"" << record << "\"  starts \"" << starts << "\" }\n";
	AlsaOutput out("arietta_fake_screen");
	out.set_trust_plugins(true);
	out.set_trust_clock(true);
	const double lead = 0.4;
	out.set_lead_in(lead);
	const std::atomic<bool> abort{false};
	const size_t frames = 44100 / 2;
	// Each stream counts in values of its own, whole numbers of 16 bits in every kind.
	const auto play = [&](PcmFormat pcm, unsigned bits, int from, uint32_t rate, bool to_the_end) {
		AudioFormat f;
		f.kind = SampleKind::PCM;
		f.rate = rate;
		f.channels = 2;
		f.pcm = pcm;
		f.bits = bits;
		std::string why;
		ASSERT_TRUE(out.open(f, &why)) << why;
		std::vector<uint8_t> bytes(frames * f.frame_bytes());
		for (size_t i = 0; i < frames * 2; ++i) {
			const int v = from + (int)(i / 2) % 8000;
			if (pcm == PcmFormat::S16) {
				const int16_t s = (int16_t)v;
				std::memcpy(bytes.data() + i * 2, &s, 2);
			} else if (pcm == PcmFormat::S32) {
				const int32_t s = v * 65536;
				std::memcpy(bytes.data() + i * 4, &s, 4);
			} else {
				const float s = (float)v / 32768.0f;
				std::memcpy(bytes.data() + i * 4, &s, 4);
			}
		}
		ASSERT_TRUE(out.write(bytes.data(), bytes.size(), abort));
		if (to_the_end) {
			out.finish();
			for (int i = 0; i < 400 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
			ASSERT_TRUE(out.finished());
			EXPECT_EQ(out.played_bytes(), bytes.size());
		} else std::this_thread::sleep_for(std::chrono::milliseconds(300));   // left in the middle
		out.close();
		std::this_thread::sleep_for(std::chrono::milliseconds(150));       // the next file is looked at
		EXPECT_FALSE(out.failed()) << out.last_error();
	};
	const auto started = [&] {
		const test_files::Bytes said = read_all(starts);
		return std::count(said.begin(), said.end(), uint8_t('\n'));
	};
	play(PcmFormat::S16, 16, 1000, 44100, true);
	play(PcmFormat::F32, 32, 10000, 44100, true);
	play(PcmFormat::S32, 24, 20000, 44100, false);
	play(PcmFormat::S16, 16, -30000, 44100, true);
	EXPECT_EQ(started(), 1) << "the card was stopped between two kinds of music";
	const test_files::Bytes got = read_all(record);
	std::vector<int32_t> left;
	for (size_t i = 0; i + 8 <= got.size(); i += 8)
		left.push_back(int32_t(uint32_t(got[i]) | uint32_t(got[i + 1]) << 8 | uint32_t(got[i + 2]) << 16 | uint32_t(got[i + 3]) << 24));
	size_t ended = 0;
	for (const int from : {1000, 10000, 20000, -30000}) {
		size_t at = ended;
		while (at < left.size() && left[at] != from * 65536) ++at;
		ASSERT_LT(at, left.size()) << from;
		if (ended) {
			EXPECT_LT((double)(at - ended) / 44100, lead) << from << ": the lead again";
			for (size_t i = ended; from != -30000 && i < at; ++i) ASSERT_LE(std::abs(left[i]), 256) << "between two streams, before " << from;
		}
		size_t n = 0;
		while (n < frames && at + n < left.size() && left[at + n] == (from + (int)n % 8000) * 65536) ++n;
		if (from != 20000) EXPECT_EQ(n, frames) << from;
		else EXPECT_GT(n, frames / 4);
		ended = at + n;
	}
	play(PcmFormat::S16, 16, 1000, 48000, true);
	EXPECT_EQ(started(), 2);
}

// The self-test through a card with a loopback (the stand-in's twin that hears what it plays):
// the pattern comes back as sent; through a card that takes 16 bits, dithered to them; with the
// volume down, the gain.
namespace {

std::vector<SelfTestResult> self_test_on(const std::string& out, const std::string& in, uint32_t rate, const std::function<void(Player&)>& configure = {}, unsigned bits = 0) {
	SelfTestOptions how;
	how.seconds = 1.0;
	how.rate = rate;
	how.bits = bits;
	how.capture = in;
	how.output.trust_clock = true;
	how.folder = test_files::temp_dir().generic_string();
	std::atomic<bool> stop{false};
	return self_test(Route::Direct, out, how, configure ? configure : [](Player&) {}, [](const std::string& line) { std::printf("    %s\n", line.c_str()); }, stop);
}

std::string words_of(const Verdict& v) {
	std::string out = v.summary;
	for (const std::string& f : v.findings) out += "\n  " + f;
	return out;
}

bool finds(const Verdict& v, const std::string& words) {
	return std::any_of(v.findings.begin(), v.findings.end(), [&](const std::string& f) { return f.find(words) != std::string::npos; });
}

}  // namespace

TEST(FakeDevice, TheSelfTestThroughACardsLoopback) {
	FakeDevices devices("loop", "");
	const std::string heard = (devices.dir / "heard.raw").generic_string();
	const std::string conf = (devices.dir / "devices.conf").generic_string();
	std::ofstream(conf, std::ios::app) << "pcm.arietta_fake_loop_out { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  record \"" << heard << "\" }\n"
	                                   << "pcm.arietta_fake_loop_in { type arietta_fake  rates [ 44100 48000 ]  formats [ S32_LE ]  listen \"" << heard << "\" }\n"
	                                   << "pcm.arietta_fake_16_out { type arietta_fake  rates [ 48000 ]  formats [ S16_LE ]  record \"" << heard << "\" }\n"
	                                   << "pcm.arietta_fake_16_in { type arietta_fake  rates [ 48000 ]  formats [ S16_LE ]  listen \"" << heard << "\" }\n";
	std::vector<SelfTestResult> results = self_test_on("arietta_fake_loop_out", "arietta_fake_loop_in", 48000);
	ASSERT_EQ(results.size(), 1u);
	EXPECT_TRUE(results[0].clean()) << results[0].error << "\n" << words_of(results[0].verdict);
	EXPECT_TRUE(results[0].said_exact) << results[0].path;
	EXPECT_EQ(results[0].verdict.samples, 96000u);
	EXPECT_EQ(results[0].recorded_from, "arietta_fake_loop_in (recording)");

	// A card of 16 bits gets its own 16 bits at the rate asked for, and they come back as sent.
	results = self_test_on("arietta_fake_16_out", "arietta_fake_16_in", 48000);
	ASSERT_EQ(results.size(), 1u);
	EXPECT_TRUE(results[0].clean()) << results[0].error << "\n" << words_of(results[0].verdict);
	EXPECT_EQ(results[0].verdict.bits_back, 16u) << words_of(results[0].verdict);
	// Asked for 24 bits, the player reduces the pattern with its noise-shaped dither.
	set_noise_shaping(true);
	results = self_test_on("arietta_fake_16_out", "arietta_fake_16_in", 48000, {}, 24);
	ASSERT_EQ(results.size(), 1u);
	EXPECT_FALSE(results[0].clean());
	EXPECT_TRUE(results[0].played) << results[0].error;
	EXPECT_EQ(results[0].verdict.bits_back, 16u) << words_of(results[0].verdict);
	EXPECT_TRUE(finds(results[0].verdict, "noise-shaped dither at 16 bits")) << words_of(results[0].verdict);
	EXPECT_FALSE(finds(results[0].verdict, "gain")) << words_of(results[0].verdict);

	// The volume 6 dB down.
	results = self_test_on("arietta_fake_loop_out", "arietta_fake_loop_in", 44100, [](Player& p) { p.set_volume_db(-6); });
	ASSERT_EQ(results.size(), 1u);
	EXPECT_FALSE(results[0].clean());
	EXPECT_TRUE(finds(results[0].verdict, "a gain of -6.00 dB on every channel")) << words_of(results[0].verdict);
	EXPECT_NE(results[0].path.find("volume -6.0 dB"), std::string::npos) << results[0].path;

	// A capture device that cannot be had: nothing is played that nothing records.
	results = self_test_on("arietta_fake_loop_out", "arietta_fake_no_such_device", 48000);
	ASSERT_EQ(results.size(), 1u);
	EXPECT_FALSE(results[0].played);
	EXPECT_NE(results[0].error.find("the recording could not begin"), std::string::npos) << results[0].error;
	const test_files::Bytes played = read_all(heard);
	EXPECT_TRUE(std::all_of(played.begin(), played.end(), [](uint8_t b) { return b == 0; })) << played.size() << " bytes";

	// A capture device that hears nothing: said, and nothing is taken for bit-perfect.
	std::filesystem::remove(heard);
	std::ofstream(conf, std::ios::app) << "pcm.arietta_fake_deaf_in { type arietta_fake  rates [ 48000 ]  formats [ S32_LE ]  listen \"" << (devices.dir / "nothing.raw").generic_string() << "\" }\n";
	std::ofstream(devices.dir / "nothing.raw").put('\0');
	results = self_test_on("arietta_fake_loop_out", "arietta_fake_deaf_in", 48000);
	ASSERT_EQ(results.size(), 1u);
	EXPECT_FALSE(results[0].clean());
	EXPECT_FALSE(results[0].verdict.found) << words_of(results[0].verdict);
}

// Devices whose sample formats, channel counts and rates go together only in some combinations, as
// a USB device with several settings has them (alt_settings.h). Until 2026-12-24 the direct output
// chose the sample format first, by itself, and then refused the file: "the device does not run at
// 44.1 kHz", of a device that plays 16 bits at 44.1 kHz.
namespace alt {

// Samples no two frames of which are alike for a long way, none of them zero.
std::string counting_wav(const std::string& name, unsigned channels, uint32_t rate, unsigned bits, uint32_t frames, test_files::Bytes* samples = nullptr) {
	test_files::Bytes data;
	const uint32_t most = (1u << (bits - 2)) - 1;
	for (uint32_t i = 0; i < frames * channels; ++i) test_files::put_le(data, 1 + (i * 2654435761u >> 3) % most, int(bits / 8));
	if (samples) *samples = data;
	return test_files::write_file(name, test_files::wav(channels, rate, bits, data));
}

struct Heard {
	struct Track {
		std::string path;
		bool exact;
	};
	std::vector<Track> tracks;
	std::vector<std::string> errors, notices;
	std::vector<uint32_t> rates;               // what the output lists
	bool ended = false;
	bool said(const std::string& words) const {
		return std::any_of(notices.begin(), notices.end(), [&](const std::string& n) { return n.find(words) != std::string::npos; });
	}
};

Heard play(const std::vector<std::string>& files, double limit = 15, int bits = 0) {
	Heard h;
	auto out = std::make_unique<AlsaOutput>("arietta_fake_alt");
	out->set_trust_clock(true);
	h.rates = out->capabilities().rates;
	Player player(std::move(out));
	player.set_output_bits(bits);
	std::mutex m;
	PlayerEvents events;
	events.on_track = [&](const NowPlaying& n) { std::lock_guard lock(m); h.tracks.push_back({n.output_path, n.exact}); };
	events.on_error = [&](const std::string& e) { std::lock_guard lock(m); h.errors.push_back(e); };
	events.on_notice = [&](const std::string& n) { std::lock_guard lock(m); h.notices.push_back(n); };
	player.set_events(events);
	std::vector<TrackRef> queue;
	for (const std::string& f : files) queue.push_back(TrackRef{f});
	std::atomic<bool> done{false};
	std::thread t([&] { player.run(queue); done = true; });
	const auto start = std::chrono::steady_clock::now();
	while (!done && std::chrono::steady_clock::now() - start < std::chrono::duration<double>(limit)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	h.ended = done;
	if (!done) player.stop();
	t.join();
	for (const Heard::Track& track : h.tracks) std::printf("    played: %s\n", track.path.c_str());
	for (const std::string& n : h.notices) std::printf("    notice: %s\n", n.c_str());
	for (const std::string& e : h.errors) std::printf("    error: %s\n", e.c_str());
	return h;
}

// The device's bytes from the first that is no silence on begin with exactly these.
bool holds(const test_files::Bytes& played, const test_files::Bytes& want, size_t frame) {
	size_t from = 0;
	while (from < played.size() && played[from] == 0) ++from;
	from -= from % frame;
	return played.size() - from >= want.size() && std::equal(want.begin(), want.end(), played.begin() + std::ptrdiff_t(from));
}

const std::vector<AltSetting> kNarrowAndWide = {{{SND_PCM_FORMAT_S16_LE}, {2}, {44100, 48000}}, {{SND_PCM_FORMAT_S24_3LE}, {2}, {96000}}};
const char* const kBoth = "rates [ 44100 48000 96000 ]  formats [ S16_LE S24_3LE ]";

// The stand-in that lists all of it, and what it plays.
std::string device(FakeDevices& devices, const std::string& lists) {
	const std::string record = devices.path("played.raw");
	std::ofstream(devices.path("devices.conf"), std::ios::app) << "pcm.arietta_fake_alt { type arietta_fake  " << lists << "  record \"" << record << "\" }\n";
	return record;
}

}  // namespace alt

// 16 bits at 44.1 and 48 kHz where 24-bit samples go with 96 kHz only: in the narrow ones, every
// sample; and 24 bits at the one rate they go with.
TEST(FakeDevice, SamplesGoOutInTheFormatThatGoesWithTheirRate) {
	const AltSettings settings(alt::kNarrowAndWide);
	for (const auto& [bits, rate] : {std::pair{16u, 44100u}, std::pair{16u, 48000u}, std::pair{24u, 96000u}}) {
		SCOPED_TRACE(std::to_string(bits) + " bits, " + std::to_string(rate) + " Hz");
		FakeDevices devices("alt-one-" + std::to_string(rate), "");
		const std::string record = alt::device(devices, alt::kBoth);
		test_files::Bytes samples;
		const alt::Heard h = alt::play({alt::counting_wav("alt-one.wav", 2, rate, bits, rate / 2, &samples)});
		EXPECT_EQ(h.rates, (std::vector<uint32_t>{44100, 48000, 96000}));
		EXPECT_TRUE(h.ended);
		EXPECT_TRUE(h.errors.empty() && h.notices.empty());
		ASSERT_EQ(h.tracks.size(), 1u);
		EXPECT_TRUE(h.tracks[0].exact) << h.tracks[0].path;
		EXPECT_TRUE(alt::holds(read_all(record), samples, 2 * bits / 8));
	}
}

// 24 bits at 44.1 kHz there: they are resampled to the rate their bits go with, and that is said.
// Between two files of 16 bits, which it takes nothing from: those are exact.
TEST(FakeDevice, WhatOneTrackCannotHaveIsNotTakenFromTheNext) {
	const AltSettings settings(alt::kNarrowAndWide);
	FakeDevices devices("alt-sequence", "");
	const std::string record = alt::device(devices, alt::kBoth);
	test_files::Bytes last;
	const std::string a = alt::counting_wav("alt-a16.wav", 2, 44100, 16, 22050), b = alt::counting_wav("alt-b24.wav", 2, 44100, 24, 22050),
	                  c = alt::counting_wav("alt-c16.wav", 2, 44100, 16, 22050, &last);
	const alt::Heard h = alt::play({a, b, c}, 20);
	EXPECT_TRUE(h.ended);
	EXPECT_TRUE(h.errors.empty());
	EXPECT_TRUE(h.said("does not take 24 bits in 2 channels at 44.1 kHz"));
	EXPECT_TRUE(h.said("resamples to 96.0 kHz"));
	EXPECT_FALSE(h.said("cannot run at 44.1 kHz"));          // it can, and does before and after
	ASSERT_EQ(h.tracks.size(), 3u);
	EXPECT_TRUE(h.tracks[0].exact) << h.tracks[0].path;
	EXPECT_FALSE(h.tracks[1].exact);
	EXPECT_NE(h.tracks[1].path.find("reduced to 24 bits"), std::string::npos) << h.tracks[1].path;     // from a resampler's doubles
	EXPECT_TRUE(h.tracks[2].exact) << h.tracks[2].path;
	EXPECT_TRUE(alt::holds(read_all(record), last, 4));      // (each stream writes the record anew: this is the last)
}

// A device of six channels that takes them at 48 kHz only: 5.1 at 44.1 kHz is resampled, in all six.
TEST(FakeDevice, SixChannelsAtARateTheyDoNotGoWithAreResampled) {
	const AltSettings settings({{{SND_PCM_FORMAT_S16_LE}, {2}, {44100, 48000}}, {{SND_PCM_FORMAT_S16_LE}, {6}, {48000}}});
	FakeDevices devices("alt-six", "");
	const std::string record = alt::device(devices, "rates [ 44100 48000 ]  formats [ S16_LE ]  channels [ 2 6 ]  chmaps [ \"FL,FR\" \"FL,FR,FC,LFE,RL,RR\" ]");
	const alt::Heard h = alt::play({alt::counting_wav("alt-six.wav", 6, 44100, 16, 22050)});
	EXPECT_TRUE(h.ended);
	EXPECT_TRUE(h.errors.empty());
	ASSERT_EQ(h.tracks.size(), 1u);
	EXPECT_TRUE(h.said("resamples to 48.0 kHz"));
	EXPECT_NEAR(double(read_all(record).size()) / (6 * 2), 24000.0, 24000 * 0.5);   // half a second, and what silence follows
}

// One whose six channels go with 16 bits only, at every rate it has: 24-bit 5.1 is brought to 16
// bits with dither, at its own rate.
TEST(FakeDevice, SixChannelsThatGoWithFewerBitsOnlyAreReduced) {
	const AltSettings settings({{{SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S24_3LE}, {2}, {44100, 48000}}, {{SND_PCM_FORMAT_S16_LE}, {6}, {44100, 48000}}});
	FakeDevices devices("alt-six-16", "");
	const std::string record = alt::device(devices, "rates [ 44100 48000 ]  formats [ S16_LE S24_3LE ]  channels [ 2 6 ]  chmaps [ \"FL,FR\" \"FL,FR,FC,LFE,RL,RR\" ]");
	const alt::Heard h = alt::play({alt::counting_wav("alt-six24.wav", 6, 48000, 24, 24000)});
	EXPECT_TRUE(h.ended);
	EXPECT_TRUE(h.errors.empty());
	ASSERT_EQ(h.tracks.size(), 1u);
	EXPECT_NE(h.tracks[0].path.find("48.0 kHz, S16_LE"), std::string::npos) << h.tracks[0].path;
	EXPECT_NEAR(double(read_all(record).size()) / (6 * 2), 24000.0, 24000 * 0.5);
}

// A number of bits asked for (--bits) that the card has at no rate: that is said once, as the reason
// why the file does not play. (It was tried, and said, nine times over.) Where another rate goes
// with it, the file is brought there.
TEST(FakeDevice, BitsAskedForThatTheCardLacksAreRefusedOnce) {
	const std::string file = alt::counting_wav("alt-bits.wav", 2, 44100, 24, 22050);
	const std::string faster = alt::counting_wav("alt-bits-faster.wav", 2, 96000, 24, 48000);      // (goes through the resampler)
	for (const auto& [bits, which] : {std::pair{-1, file}, std::pair{24, file}, std::pair{24, faster}}) {
		SCOPED_TRACE(which + " " + std::to_string(bits));
		FakeDevices devices("alt-bits", "");
		alt::device(devices, "rates [ 44100 48000 ]  formats [ S16_LE ]");
		const alt::Heard h = alt::play({which}, 15, bits);
		EXPECT_TRUE(h.ended);
		EXPECT_TRUE(h.tracks.empty());
		ASSERT_EQ(h.errors.size(), 1u);
		EXPECT_NE(h.errors[0].find("no sample format that carries 24 bits"), std::string::npos) << h.errors[0];
		EXPECT_EQ(std::set<std::string>(h.notices.begin(), h.notices.end()).size(), h.notices.size());   // nothing twice
		EXPECT_FALSE(h.said("no sample format")) << "said besides";
	}
	const AltSettings settings({{{SND_PCM_FORMAT_S16_LE}, {2}, {44100, 48000}}, {{SND_PCM_FORMAT_S24_3LE}, {2}, {96000}}});
	FakeDevices devices("alt-bits-96", "");
	alt::device(devices, "rates [ 44100 48000 96000 ]  formats [ S16_LE S24_3LE ]");
	const alt::Heard h = alt::play({file}, 15, 24);
	EXPECT_TRUE(h.ended);
	EXPECT_TRUE(h.errors.empty()) << h.errors[0];
	ASSERT_EQ(h.tracks.size(), 1u);
	EXPECT_NE(h.tracks[0].path.find("resampled to 96.0 kHz by Arietta"), std::string::npos) << h.tracks[0].path;
	EXPECT_EQ(std::set<std::string>(h.notices.begin(), h.notices.end()).size(), h.notices.size());      // nothing twice
}
