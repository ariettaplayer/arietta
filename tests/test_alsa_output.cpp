// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The direct ALSA output, against ALSA's own "file" device: it takes any format and writes every
// byte it is given to a file. No sound device is involved and nothing can be heard.
#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <thread>

#include "engine/alsa_output.h"
#include "engine/device_caps.h"
#include "test_files.h"
#include "dolby_test_frames.h"
#include "engine/bitstream.h"

using namespace arietta;
using test_files::Bytes;

namespace {

struct FileDevice {
	std::string path;
	explicit FileDevice(const std::string& name) : path((std::filesystem::temp_directory_path() / ("arietta-alsa-" + name + ".raw")).generic_string()) {
		std::filesystem::remove(path);
	}
	~FileDevice() { std::filesystem::remove(path); }
	std::string device() const { return "file:FILE=" + path + ",FORMAT=raw"; }
	Bytes written() const {
		std::ifstream f(path, std::ios::binary);
		return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	}
};

AudioFormat pcm(PcmFormat format, unsigned bits, uint32_t rate = 44100, unsigned channels = 2) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = format;
	f.bits = bits;
	return f;
}
AudioFormat dsd64() {
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.rate = 2822400;
	f.channels = 2;
	f.bits = 1;
	return f;
}

Bytes random_bytes(size_t n, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes b(n);
	for (auto& v : b) v = (uint8_t)rng();
	return b;
}

// 16-bit samples as the output sends them: each at the top of a 32-bit sample, nothing else changed.
Bytes in_32_bits(const Bytes& sixteen) {
	Bytes out(sixteen.size() * 2, 0);
	for (size_t i = 0; i + 1 < sixteen.size(); i += 2) {
		out[i * 2 + 2] = sixteen[i];
		out[i * 2 + 3] = sixteen[i + 1];
	}
	return out;
}

// Plays `audio` through the output in pieces of odd sizes and waits until it has all gone out.
// The pieces are queued while the output is paused: the file device takes audio as fast as it is
// given, so a gap between two pieces would count as "no audio in time" and be filled with silence.
void play(AlsaOutput& out, const Bytes& audio, size_t piece = 0) {
	const std::atomic<bool> abort{false};
	// In one piece there is no gap to speak of, and no pause is needed. (A paused DoP stream is not
	// idle either: it sends DSD silence to keep a DAC in DSD mode.)
	const bool hold = piece != 0;
	if (piece == 0) piece = audio.size();
	if (hold) out.set_paused(true);
	for (size_t at = 0; at < audio.size(); at += piece) ASSERT_TRUE(out.write(audio.data() + at, std::min(piece, audio.size() - at), abort));
	out.finish();
	if (hold) out.set_paused(false);
	for (int i = 0; i < 5000 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	ASSERT_TRUE(out.finished());
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
}

}  // namespace

TEST(AlsaOutput, SixteenAndTwentyFourBitsArriveAsTheyAre) {
	{
		FileDevice dev("s16");
		AlsaOutput out(dev.device());
		std::string why;
		ASSERT_TRUE(out.open(pcm(PcmFormat::S16, 16), &why)) << why;
		const Bytes audio = random_bytes(4 * 20000, 1);
		play(out, audio, 4 * 777);
		out.close();
		EXPECT_EQ(dev.written(), in_32_bits(audio));
	}
	{
		FileDevice dev("s24");
		AlsaOutput out(dev.device());
		std::string why;
		ASSERT_TRUE(out.open(pcm(PcmFormat::S32, 24, 96000), &why)) << why;
		Bytes audio = random_bytes(8 * 20000, 2);
		for (size_t i = 0; i < audio.size(); i += 4) audio[i] = 0;   // 24 bits at the top of 32
		play(out, audio, 8 * 1001);
		out.close();
		EXPECT_EQ(dev.written(), audio);
	}
}

// The output counts in bytes of the format it was given, whatever it puts into its ring (16-bit
// audio goes out in 32-bit samples): the player adds what its stages hold, counted in that format,
// to these counts. Until 2026-12-11 they were the ring's, twice as many for 16-bit audio, and a
// crossfade of 4 s between 16-bit tracks was laid as one of 2 (B3 of the audit of 2026-12-11).
TEST(AlsaOutput, CountsInBytesOfTheFormatItWasGiven) {
	FileDevice dev("s16-count");
	AlsaOutput out(dev.device());
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::S16, 16), &why)) << why;
	EXPECT_DOUBLE_EQ(out.bytes_per_second(), 44100.0 * 4);
	const Bytes audio = random_bytes(4 * 20000, 3);
	play(out, audio, 4 * 777);
	EXPECT_EQ(out.written_bytes(), audio.size());
	EXPECT_EQ(out.played_bytes(), audio.size());
	out.close();
	EXPECT_EQ(dev.written(), in_32_bits(audio));
}

// Float has no device format: it is turned into 32-bit integers, exactly as far as 32 bits can hold it.
TEST(AlsaOutput, FloatBecomesThirtyTwoBitIntegers) {
	FileDevice dev("f32");
	AlsaOutput out(dev.device());
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::F32, 32, 48000, 1), &why)) << why;
	const std::vector<float> values = {0.0f, 0.5f, -0.5f, 0.25f, 1.0f / 8388608.0f, -1.0f, 1.0f, 2.0f, -3.0f, 0.123456f};
	Bytes audio(values.size() * 4);
	std::memcpy(audio.data(), values.data(), audio.size());
	play(out, audio);
	out.close();
	const Bytes got = dev.written();
	ASSERT_EQ(got.size(), audio.size());
	const int32_t expected[] = {0, 1 << 30, -(1 << 30), 1 << 29, 256, INT32_MIN, INT32_MAX, INT32_MAX, INT32_MIN};
	for (size_t i = 0; i < 9; ++i) {
		int32_t v;
		std::memcpy(&v, got.data() + i * 4, 4);
		EXPECT_EQ(v, expected[i]) << i;
	}
	int32_t last;
	std::memcpy(&last, got.data() + 9 * 4, 4);
	EXPECT_NEAR(last / 2147483648.0, 0.123456, 1e-7);
}

// A stream that was emptied during a pause and then ended is finished, although the pause goes on.
// (The player once waited here until the listener pressed play again.)
TEST(AlsaOutput, AnEmptiedStreamIsFinishedAlsoWhilePaused) {
	FileDevice dev("paused-empty");
	AlsaOutput out(dev.device());
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::S16, 16), &why)) << why;
	const std::atomic<bool> abort{false};
	const Bytes audio = random_bytes(4 * 3000, 9);
	out.set_paused(true);
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	EXPECT_FALSE(out.finished());                              // paused with audio waiting: not finished
	out.discard();
	out.finish();
	for (int i = 0; i < 2000 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	EXPECT_TRUE(out.finished());
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	out.close();
	EXPECT_TRUE(dev.written().empty());                        // nothing of it reached the device
}

// A device that gives its channels no names (the file device is one): its abilities list the counts
// it takes, with the usual names for one and two channels only, and six channels go out one by one
// in the order they come.
TEST(AlsaOutput, ADeviceWithoutChannelNames) {
	FileDevice dev("six");
	AlsaOutput out(dev.device());
	const DeviceCaps caps = out.capabilities();
	bool stereo = false, six_nameless = false;
	for (const DeviceLayout& l : caps.layouts) {
		stereo = stereo || (l.channels == 2 && l.speakers == ChannelLayout{Channel::FL, Channel::FR});
		six_nameless = six_nameless || (l.channels == 6 && l.speakers == ChannelLayout{});
	}
	EXPECT_TRUE(stereo);
	EXPECT_TRUE(six_nameless);

	AudioFormat f = pcm(PcmFormat::S16, 16, 48000, 6);
	f.layout = {Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::SL, Channel::SR};
	std::string why;
	ASSERT_TRUE(out.open(f, &why)) << why;
	const Bytes audio = random_bytes(12 * 4000, 11);
	play(out, audio, 12 * 333);
	out.close();
	EXPECT_EQ(dev.written(), in_32_bits(audio));
}

// The volume stage in the output: untouched at full volume (the tests above), and below it the
// level is exact and the path says what happens.
TEST(AlsaOutput, Volume) {
	FileDevice dev("volume");
	AlsaOutput out(dev.device());
	EXPECT_TRUE(out.set_gain(0.5));                            // before a stream is open: kept for it
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::S32, 24, 48000), &why)) << why;
	Bytes audio(8 * 4800);
	for (size_t i = 0; i < audio.size() / 4; ++i) {
		const int32_t v = 0x20000000;                          // a quarter of full scale, steady
		std::memcpy(audio.data() + i * 4, &v, 4);
	}
	play(out, audio);
	EXPECT_NE(out.path().text.find("volume -6.0 dB by Arietta"), std::string::npos) << out.path().text;
	EXPECT_FALSE(out.path().unchanged);
	out.close();
	const Bytes got = dev.written();
	ASSERT_EQ(got.size(), audio.size());
	for (size_t i = 0; i < got.size() / 4; ++i) {
		int32_t v;
		std::memcpy(&v, got.data() + i * 4, 4);
		ASSERT_EQ(v, 0x10000000) << i;
	}
	// DSD has no volume: the output says no, and yes to full volume.
	ASSERT_TRUE(out.open(dsd64(), &why)) << why;
	EXPECT_FALSE(out.set_gain(0.5));
	EXPECT_TRUE(out.set_gain(1.0));
	out.close();
}

// DSD goes out in the layout the device has, bit for bit.
TEST(AlsaOutput, NativeDsdInTheDevicesLayout) {
	FileDevice dev("dsd");
	AlsaOutput out(dev.device());
	std::string why;
	ASSERT_TRUE(out.open(dsd64(), &why)) << why;
	const Bytes audio = random_bytes(8 * 5000, 3);            // a whole number of 32-bit groups for two channels
	play(out, audio, 2 * 333);
	EXPECT_NE(out.path().text.find("native DSD (DSD_U32_BE)"), std::string::npos) << out.path().text;
	out.close();
	// DSD_U32_BE: four bytes of one channel, oldest first, then four of the next.
	Bytes expected(audio.size());
	DsdPacker packer;
	packer.configure(2, 4, false);
	packer.pack(audio.data(), expected.data(), audio.size());
	EXPECT_EQ(dev.written(), expected);
}

// DoP: only to a device that passes samples untouched; then every byte is in it and the markers alternate.
TEST(AlsaOutput, DsdOverPcm) {
	{
		FileDevice dev("dop-refused");
		AlsaOutput out(dev.device());
		out.set_dop_only(true);
		std::string why;
		EXPECT_FALSE(out.open(dsd64(), &why));
		EXPECT_NE(why.find("needs a hardware device"), std::string::npos) << why;
	}
	FileDevice dev("dop");
	AlsaOutput out(dev.device());
	out.set_dop_only(true);
	out.set_trust_plugins(true);
	std::string why;
	ASSERT_TRUE(out.open(dsd64(), &why)) << why;
	const Bytes audio = random_bytes(4 * 6000, 4);
	play(out, audio);
	EXPECT_NE(out.path().text.find("DSD over PCM (DoP, 176.4 kHz)"), std::string::npos) << out.path().text;
	out.close();
	const Bytes got = dev.written();
	ASSERT_EQ(got.size(), audio.size() * 2);                  // two DSD bytes per channel in each 32-bit word
	uint8_t previous = 0;
	for (size_t frame = 0; frame < got.size() / 8; ++frame) {
		const uint8_t* w = got.data() + frame * 8;
		ASSERT_TRUE(w[3] == 0x05 || w[3] == 0xFA) << frame;
		ASSERT_EQ(w[3], w[7]) << frame;
		ASSERT_NE(w[3], previous) << frame;
		previous = w[3];
		ASSERT_EQ(w[0], 0);
		ASSERT_EQ(w[4], 0);
		// older byte, newer byte of the left channel; then of the right
		ASSERT_EQ(w[2], audio[frame * 4 + 0]) << frame;
		ASSERT_EQ(w[6], audio[frame * 4 + 1]) << frame;
		ASSERT_EQ(w[1], audio[frame * 4 + 2]) << frame;
		ASSERT_EQ(w[5], audio[frame * 4 + 3]) << frame;
	}
}

// A seek throws away what is queued; afterwards nothing is pending.
// A coded stream for a receiver (bitstream.h): its words leave as they came, at the carrier's
// rate, with no volume in the way; and only through a device that passes them on untouched.
TEST(AlsaOutput, ACodedStreamLeavesAsItCame) {
	DOLBY_TEST_NEEDS("eac3", "truehd");
	const std::vector<Bytes> frames = dolby_test::frames(true, 1.5, 61);
	const Bytes stream = dolby_test::bursts(true, frames);
	const AudioFormat format = coded_format(Coding::Eac3, 48000, 6, false);
	{
		FileDevice dev("coded");
		AlsaOutput out(dev.device());
		std::string why;
		// A device that is no hardware might do anything to the words: refused, unless a test says
		// it is one that writes them down as they are.
		EXPECT_FALSE(out.open(format, &why));
		EXPECT_NE(why.find("hardware device"), std::string::npos) << why;
		out.set_trust_plugins(true);
		out.set_gain(0.5);                                         // a volume kept from the stream before: not for this one
		ASSERT_TRUE(out.open(format, &why)) << why;
		EXPECT_DOUBLE_EQ(out.bytes_per_second(), 192000.0 * 4);
		EXPECT_FALSE(out.set_gain(0.5));                           // a stream for a receiver has no volume here
		EXPECT_TRUE(out.set_gain(1.0));
		const OutputPath path = out.path();
		EXPECT_NE(path.text.find("Dolby Digital Plus stream"), std::string::npos) << path.text;
		EXPECT_NE(path.text.find("not a sound device"), std::string::npos) << path.text;      // a file is none, and that is said
		EXPECT_FALSE(path.exact);
		play(out, stream, 4 * 1777);
		out.close();
		EXPECT_EQ(dev.written(), stream);
	}
	// Dolby TrueHD: eight channels at 192 kHz ("high bit rate"), the words as they came.
	{
		const Bytes units = dolby_test::joined(dolby_test::truehd_units(0.5, 62));
		BurstPacker packer(Coding::TrueHd);
		Bytes bursts;
		packer.put(units.data(), units.size(), bursts);
		packer.finish(bursts);
		FileDevice dev("coded-hbr");
		AlsaOutput out(dev.device());
		out.set_trust_plugins(true);
		std::string why;
		ASSERT_TRUE(out.open(coded_format(Coding::TrueHd, 48000, 6, false), &why)) << why;
		EXPECT_DOUBLE_EQ(out.bytes_per_second(), 192000.0 * 16);
		EXPECT_NE(out.path().text.find("Dolby TrueHD stream"), std::string::npos) << out.path().text;
		play(out, bursts, 16 * 1000);
		out.close();
		EXPECT_EQ(dev.written(), bursts);
	}
}

// A receiver behind HDMI mutes until it has found the signal: silence goes first, whenever the
// device starts, and every sample of the music comes after it; the place heard is not moved by it.
TEST(AlsaOutput, SilenceBeforeTheMusicForAReceiverToFindTheSignal) {
	FileDevice dev("lead-in");
	AlsaOutput out(dev.device());
	out.set_lead_in(0.25);
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::S16, 16), &why)) << why;
	EXPECT_NEAR(out.lead_in_seconds(), 0.25, 1e-4);
	const size_t lead_bytes = (size_t)std::llround(0.25 * 44100) * 8;
	const Bytes first = random_bytes(4 * 9000, 11), second = random_bytes(4 * 7000, 12);
	play(out, first, 4 * 1001);
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	// A jump stops a device that is not one (a file has no receiver to keep): it starts again,
	// and the silence comes again.
	out.discard();
	play(out, second, 4 * 999);
	out.close();
	Bytes expected(lead_bytes, 0);
	const Bytes a = in_32_bits(first), b = in_32_bits(second);
	expected.insert(expected.end(), a.begin(), a.end());
	expected.insert(expected.end(), lead_bytes, 0);
	expected.insert(expected.end(), b.begin(), b.end());
	const Bytes got = dev.written();
	ASSERT_EQ(got.size(), expected.size());
	EXPECT_TRUE(got == expected);
	// Nothing unless asked for, or unless the output feeds a receiver or a screen.
	FileDevice plain_dev("no-lead-in");
	AlsaOutput plain(plain_dev.device());
	ASSERT_TRUE(plain.open(pcm(PcmFormat::S16, 16), &why)) << why;
	EXPECT_EQ(plain.lead_in_seconds(), 0.0);
	play(plain, first, 4 * 1001);
	plain.close();
	EXPECT_TRUE(plain_dev.written() == a);
}

TEST(AlsaOutput, DiscardAndWhatTheDeviceCanDo) {
	FileDevice dev("misc");
	AlsaOutput out(dev.device());
	const DeviceCaps caps = out.capabilities();
	EXPECT_FALSE(caps.hardware);
	EXPECT_NE(std::find(caps.rates.begin(), caps.rates.end(), 44100u), caps.rates.end());
	EXPECT_EQ(caps.max_bits, 32u);
	std::string why;
	ASSERT_TRUE(out.open(pcm(PcmFormat::S16, 16), &why)) << why;
	EXPECT_NE(out.path().text.find("is not a sound device"), std::string::npos) << out.path().text;
	const std::atomic<bool> abort{false};
	const Bytes audio = random_bytes(4 * 1000, 5);
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.discard();
	EXPECT_EQ(out.played_bytes(), out.written_bytes());
	ASSERT_TRUE(out.write(audio.data(), audio.size(), abort));
	out.finish();
	for (int i = 0; i < 5000 && !out.finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	EXPECT_TRUE(out.finished());
	EXPECT_FALSE(out.failed());
	EXPECT_EQ(out.starved_seconds(), 0.0);
	out.close();
	// A device that does not exist says so.
	AlsaOutput missing("hw:CARD=NoSuchCardHere");
	EXPECT_FALSE(missing.open(pcm(PcmFormat::S16, 16), &why));
	EXPECT_FALSE(why.empty());
}

// The HDMI outputs of a graphics card get their device numbers as monitors and receivers come:
// what was device 7 is device 3 after a restart. An output is known by what is connected to it.
TEST(AlsaOutput, AnOutputOfAGraphicsCardIsKnownByWhatIsConnected) {
	const std::string id = monitor_output_id("Card", "A RECEIVER, MODEL 2");
	EXPECT_EQ(id, "monitor:CARD=Card,NAME=A RECEIVER, MODEL 2");
	std::string card, monitor;
	ASSERT_TRUE(monitor_output(id, card, monitor));
	EXPECT_EQ(card, "Card");
	EXPECT_EQ(monitor, "A RECEIVER, MODEL 2");
	EXPECT_FALSE(monitor_output("hw:CARD=Card,DEV=7", card, monitor));
	EXPECT_FALSE(monitor_output("monitor:CARD=Card", card, monitor));
	EXPECT_FALSE(monitor_output("monitor:CARD=,NAME=X", card, monitor));
	EXPECT_FALSE(monitor_output("monitor:CARD=Card,NAME=", card, monitor));

	// A receiver on the first output, a screen on the second, nothing on two more.
	const std::vector<MonitorPlace> now = {{3, "RECEIVER"}, {7, "SCREEN"}, {8, ""}, {9, ""}};
	EXPECT_EQ(device_of_monitor(now, "RECEIVER"), 3);
	EXPECT_EQ(device_of_monitor(now, "SCREEN"), 7);
	EXPECT_EQ(device_of_monitor(now, "ANOTHER"), -1);
	EXPECT_EQ(device_of_monitor(now, ""), -1);                    // "nothing" is on two devices and is no monitor
	EXPECT_EQ(device_of_monitor({{3, "SCREEN"}, {7, "SCREEN"}, {8, "SCREEN"}}, "SCREEN"), -2);

	// A choice kept by its number, with the name it had: the receiver was device 7 then.
	const std::string kept = "hw:CARD=Card,DEV=7";
	EXPECT_EQ(followed_output_id(kept, "Some Card, RECEIVER", "Some Card", now), "monitor:CARD=Card,NAME=RECEIVER");
	// Still on its device: known by its name all the same, for the next time the numbers change.
	EXPECT_EQ(followed_output_id("hw:CARD=Card,DEV=3", "Some Card, RECEIVER", "Some Card", now), "monitor:CARD=Card,NAME=RECEIVER");
	// Switched off at the moment, the screen on its old number: it is the receiver that was
	// chosen, and it is not there. Nothing is played to the screen instead.
	const std::vector<MonitorPlace> off = {{3, ""}, {7, "SCREEN"}, {8, ""}, {9, ""}};
	EXPECT_EQ(followed_output_id(kept, "Some Card, RECEIVER", "Some Card", off), "monitor:CARD=Card,NAME=RECEIVER");
	// An output chosen while nothing was connected to it is its number.
	EXPECT_EQ(followed_output_id(kept, "Some Card, HDMI 1", "Some Card", now), kept);
	EXPECT_EQ(followed_output_id(kept, "Some Card, HDMI 1", "Some Card", off), kept);
	// Two of one name cannot be told apart.
	EXPECT_EQ(followed_output_id(kept, "Some Card, SCREEN", "Some Card", {{3, "SCREEN"}, {7, "SCREEN"}}), kept);
	// A device of the card that says nothing of what is connected (an analogue output beside
	// the HDMI ones), a card that has no such outputs, a name that is not this card's, other
	// kinds of device: as they were.
	EXPECT_EQ(followed_output_id("hw:CARD=Card,DEV=0", "Some Card, Analog", "Some Card", now), "hw:CARD=Card,DEV=0");
	EXPECT_EQ(followed_output_id(kept, "Some Card, RECEIVER", "Some Card", {}), kept);
	EXPECT_EQ(followed_output_id(kept, "Another Card, RECEIVER", "Some Card", now), kept);
	EXPECT_EQ(followed_output_id(kept, "", "Some Card", now), kept);
	EXPECT_EQ(followed_output_id("plughw:CARD=Card,DEV=7", "Some Card, RECEIVER", "Some Card", now), "plughw:CARD=Card,DEV=7");
	EXPECT_EQ(followed_output_id("hw:CARD=Card", "Some Card, RECEIVER", "Some Card", now), "hw:CARD=Card");
	EXPECT_EQ(followed_output_id("hw:CARD=Card,DEV=x", "Some Card, RECEIVER", "Some Card", now), "hw:CARD=Card,DEV=x");
	EXPECT_EQ(followed_output_id("default", "Some Card, RECEIVER", "Some Card", now), "default");
	// Asked of a card that is not there: as it was.
	EXPECT_EQ(alsa_output_id_now("hw:CARD=NoSuchCardHere,DEV=7", "Some Card, RECEIVER"), "hw:CARD=NoSuchCardHere,DEV=7");

	// An output whose receiver is not there says so, and plays nowhere else.
	AlsaOutput gone(monitor_output_id("NoSuchCardHere", "RECEIVER"));
	std::string why;
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	f.rate = 44100;
	f.channels = 2;
	EXPECT_FALSE(gone.open(f, &why));
	EXPECT_NE(why.find("RECEIVER"), std::string::npos) << why;
	EXPECT_TRUE(gone.capabilities().rates.empty());
}

// Which of a card's controls is its playback device's own volume: only where that is certain.
TEST(AlsaOutput, DsdIsLoweredByTheCardsOwnControlByItsScale) {
	constexpr unsigned kDbScale = 1, kDbMinMax = 4;    // SND_CTL_TLVT_DB_SCALE and _DB_MINMAX: the kernel's numbers
	// A USB DAC's volume as its descriptor gives it: 0 to 127, a step a dB from -127 dB.
	const std::vector<unsigned> steps = {kDbScale, 2 * sizeof(unsigned), (unsigned)-12700, 100};
	// 6 dB down from full: the step nearest -6.02 dB.
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {127, 127}, 0.5), (std::vector<long>{121, 121}));
	// From where it stands, channel by channel: 20 dB down from -10 and -12.
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {117, 115}, 0.1), (std::vector<long>{97, 95}));
	// Never below its lowest step; silence is its lowest step.
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {10, 10}, 0.001), (std::vector<long>{0, 0}));
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {127}, 0.0), (std::vector<long>{0}));
	// Never above what was found, whatever is asked.
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {100}, 1.0), (std::vector<long>{100}));
	EXPECT_EQ(card_values_lowered(steps, 0, 127, {100}, 0.98), (std::vector<long>{100}));
	// A scale of minimum and maximum (linear in dB between them): 255 steps from -51 to 0 dB.
	const std::vector<unsigned> range = {kDbMinMax, 2 * sizeof(unsigned), (unsigned)-5100, 0};
	EXPECT_EQ(card_values_lowered(range, 0, 255, {255}, 0.5), (std::vector<long>{225}));
	// No scale in dB: nothing to go by.
	EXPECT_TRUE(card_values_lowered({}, 0, 127, {127}, 0.5).empty());
	EXPECT_TRUE(card_values_lowered({99, 8, 0, 0}, 0, 127, {127}, 0.5).empty());
}

TEST(AlsaOutput, TheCardsOwnVolumeOnlyWhereItIsCertain) {
	// A USB DAC with a volume of its own: one playback device, one playback volume and its switch.
	std::vector<CardControl> dac = {{"PCM Playback Switch", true, 0}, {"PCM Playback Volume", true, 0}, {"Mic Capture Volume", true, 0}, {"IEC958 Playback Default", false, 0}};
	OwnVolume own = own_volume_control(dac, 1);
	EXPECT_EQ(own.volume, 1);
	EXPECT_EQ(own.onoff, 0);
	// Named after the product, without a switch.
	own = own_volume_control({{"Some DAC Playback Volume", true, 0}}, 1);
	EXPECT_EQ(own.volume, 0);
	EXPECT_EQ(own.onoff, -1);
	// A switch of another index is not this volume's.
	own = own_volume_control({{"PCM Playback Volume", true, 0}, {"PCM Playback Switch", true, 1}}, 1);
	EXPECT_EQ(own.onoff, -1);
	// An onboard card: many volumes, and which one the device goes through is not said.
	own = own_volume_control({{"Master Playback Volume", true, 0}, {"Headphone Playback Volume", true, 0}, {"PCM Playback Volume", true, 0}, {"Speaker Playback Volume", true, 0}}, 1);
	EXPECT_EQ(own.volume, -1);
	// Two playback devices on the card: whose volume it is, is not certain either.
	own = own_volume_control(dac, 2);
	EXPECT_EQ(own.volume, -1);
	// An HDMI output: no volume at all. A volume that is not the mixer's does not count.
	EXPECT_EQ(own_volume_control({{"IEC958 Playback Switch", true, 0}, {"ELD", false, 3}}, 1).volume, -1);
	EXPECT_EQ(own_volume_control({{"PCM Playback Volume", false, 0}}, 1).volume, -1);
}
