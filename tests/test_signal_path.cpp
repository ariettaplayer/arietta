// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the signal path line may claim, for the situations a listener can be in.
#include <gtest/gtest.h>

#include <cmath>

#include "engine/graph_routes.h"
#include "engine/signal_path.h"

using namespace arietta;

namespace {

// A 24-bit / 96 kHz stream that reaches a DAC untouched.
PathFacts clean() {
	PathFacts f;
	f.stream.kind = SampleKind::PCM;
	f.stream.rate = 96000;
	f.stream.channels = 2;
	f.stream.pcm = PcmFormat::S32;
	f.stream.bits = 24;
	f.graph_rate = 96000;
	f.have_target = true;
	f.target = "Test DAC";
	f.hardware = true;
	f.have_device_format = true;
	f.device_format = "S32LE";
	f.device_rate = 96000;
	f.device_channels = 2;
	f.device_bits = 32;
	f.have_stream_volume = true;
	f.have_device_volume = true;
	return f;
}

bool contains(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }

}  // namespace

TEST(SignalPath, BitPerfectNeedsEveryCheckToPass) {
	const OutputPath p = describe_path(clean());
	EXPECT_TRUE(p.verified);
	EXPECT_TRUE(p.unchanged);
	EXPECT_FALSE(p.resampled);
	EXPECT_EQ(p.device, "Test DAC");
	EXPECT_EQ(p.text, "bit-perfect to Test DAC (96.0 kHz, S32LE)");
	EXPECT_TRUE(p.exact);
	EXPECT_EQ(p.changes, 0u);
}

// How many things change the samples, for a place too small for the line that names them.
TEST(SignalPath, WhatChangesTheSamplesIsCounted) {
	PathFacts f = clean();
	f.own_gain = 0.5;
	f.own_bits = 24;
	EXPECT_EQ(describe_path(f).changes, 1u);                     // Arietta's own volume, with its dither
	f.stream_volume_min = f.stream_volume_max = 0.25;
	f.others = {"One", "Another"};
	const OutputPath p = describe_path(f);
	EXPECT_EQ(p.changes, 3u) << p.text;
	EXPECT_FALSE(p.unchanged);
	// What is only not known is no change.
	PathFacts g = clean();
	g.have_stream_volume = false;
	EXPECT_EQ(describe_path(g).changes, 0u);
	EXPECT_FALSE(describe_path(g).verified);
}

// A device that takes float (PipeWire's virtual sinks and filters, a WASAPI engine of float) names
// no integer bits the player should bring the audio to: float keeps what it keeps of any audio,
// and a reduction to 24 bits with dither in front of it would only put noise where float keeps
// the quiet detail (the owner's rule of 2026-12-11: nothing done to the samples that the device
// carries). The words still say what the sound system keeps.
TEST(SignalPath, WhatTheSystemTakesFromTheLevelIsSaid) {
	PathFacts f = clean();
	EXPECT_EQ(describe_path(f).system_gain, 1.0);
	f.device_volume_min = f.device_volume_max = 0.5;
	f.stream_volume_min = f.stream_volume_max = 0.5;
	EXPECT_DOUBLE_EQ(describe_path(f).system_gain, 0.25);
	{
		PathFacts one_side = f;                      // one loudspeaker turned down, the other not
		one_side.stream_volume_min = 0.01, one_side.stream_volume_max = 1.0, one_side.device_volume_min = one_side.device_volume_max = 1.0;
		EXPECT_LT(describe_path(one_side).system_gain, 0.02);
	}
	f.device_muted = true;
	EXPECT_EQ(describe_path(f).system_gain, 0.0);
}

TEST(SignalPath, AFloatDeviceNamesNoBitsToReduceTo) {
	PathFacts f = clean();
	f.stream.bits = 32;
	EXPECT_EQ(describe_path(f).device_bits, 32u);
	for (const char* format : {"F32LE", "F32P", "F32_LE", "F64LE"}) {
		f.device_format = format;
		f.device_bits = 24;
		EXPECT_EQ(describe_path(f).device_bits, 0u) << format;
	}
	f.device_format = "S24_32LE";
	EXPECT_EQ(describe_path(f).device_bits, 24u);
}

TEST(SignalPath, NothingIsClaimedBeforeItIsChecked) {
	PathFacts f = clean();
	f.have_target = false;
	f.graph_rate = 0;
	f.have_stream_volume = false;
	const OutputPath p = describe_path(f);
	EXPECT_FALSE(p.verified);
	EXPECT_TRUE(p.unchanged);          // nothing known to be wrong ...
	EXPECT_FALSE(contains(p.text, "bit-perfect"));   // ... but no claim either
	EXPECT_TRUE(contains(p.text, "not checked yet")) << p.text;

	for (int missing = 0; missing < 3; ++missing) {
		PathFacts g = clean();
		if (missing == 0) g.have_device_format = false;
		if (missing == 1) g.have_stream_volume = false;
		if (missing == 2) g.have_device_volume = false;
		const OutputPath q = describe_path(g);
		EXPECT_FALSE(q.verified) << missing;
		EXPECT_FALSE(contains(q.text, "bit-perfect")) << q.text;
	}
}

// What a sound system may do that cannot be checked (Windows' sound effects) keeps the claim away.
TEST(SignalPath, WhatCannotBeCheckedIsSaid) {
	PathFacts f = clean();
	f.unchecked.push_back("Windows' sound effects for the device");
	const OutputPath p = describe_path(f);
	EXPECT_FALSE(p.verified);
	EXPECT_FALSE(p.exact);
	EXPECT_FALSE(contains(p.text, "bit-perfect")) << p.text;
	EXPECT_TRUE(contains(p.text, "Windows' sound effects for the device")) << p.text;
}

// Through Windows' shared engine nothing is ever called bit-perfect: with the device's sound effects
// switched off there is still what the engine itself does to samples near full scale, which cannot
// be seen from here. Past the engine (exclusive) the word stands.
TEST(SignalPath, ThroughWindowsSharedEngineNothingIsCalledBitPerfect) {
	for (const bool effects_off : {true, false}) {
		PathFacts f = clean();
		f.unchecked = windows_engine_unchecked(effects_off, "Speakers (USB DAC)");
		const OutputPath p = describe_path(f);
		EXPECT_FALSE(p.exact) << effects_off;
		EXPECT_FALSE(p.verified) << effects_off;
		EXPECT_FALSE(contains(p.text, "bit-perfect")) << p.text;
		EXPECT_TRUE(contains(p.text, "(its limiter)")) << p.text;
		EXPECT_EQ(contains(p.text, "Windows' sound effects for Speakers (USB DAC)"), !effects_off) << p.text;
	}
	PathFacts exclusive = clean();
	exclusive.no_mixer = true;
	EXPECT_TRUE(describe_path(exclusive).exact);
}

TEST(SignalPath, EachThingThatChangesTheSamplesIsNamed) {
	struct Case {
		const char* expect;
		void (*change)(PathFacts&);
	};
	const Case cases[] = {
		{"resampled by the sound system, 96.0 kHz to 48.0 kHz", [](PathFacts& f) { f.graph_rate = 48000; f.device_rate = 48000; }},
		{"the device runs at 48.0 kHz", [](PathFacts& f) { f.device_rate = 48000; }},
		{"stream volume -6.0 dB", [](PathFacts& f) { f.stream_volume_min = f.stream_volume_max = 0.5012; }},
		{"the stream is muted", [](PathFacts& f) { f.stream_muted = true; }},
		{"device volume -20.0 dB applied in software", [](PathFacts& f) { f.device_volume_min = f.device_volume_max = 0.1; }},
		{"the device is muted in software", [](PathFacts& f) { f.device_muted = true; }},
		{"resampled by the sound system to follow the clock of \"A microphone\"", [](PathFacts& f) { f.clock_of = "A microphone"; }},
		{"shared with Firefox, Notifications", [](PathFacts& f) { f.others = {"Firefox", "Notifications"}; }},
		{"\"Equalizer Sink\" is not a sound device", [](PathFacts& f) { f.hardware = false; f.target = "Equalizer Sink"; }},
		{"Bluetooth", [](PathFacts& f) { f.bluetooth = true; }},
		{"the device format S16LE carries 16 of the 24 bits", [](PathFacts& f) { f.device_format = "S16LE"; f.device_bits = 16; }},
		{"2 channels sent to a 6-channel output", [](PathFacts& f) { f.device_channels = 6; }},
		{"the sound system keeps 24 of the 32 bits", [](PathFacts& f) { f.stream.bits = 32; }},
		{"encoded to Dolby Digital by ALSA", [](PathFacts& f) { f.encoded_to = "Dolby Digital"; }},
		{"adds noise", [](PathFacts& f) { f.converter = {"the sound system adds noise"}; }},
		{"the device is open for DSD", [](PathFacts& f) { f.device_is_dsd = true; }},
	};
	for (const Case& c : cases) {
		PathFacts f = clean();
		c.change(f);
		const OutputPath p = describe_path(f);
		EXPECT_FALSE(p.verified) << c.expect;
		EXPECT_FALSE(p.unchanged) << c.expect;
		EXPECT_TRUE(contains(p.text, "not bit-perfect")) << p.text;
		EXPECT_TRUE(contains(p.text, c.expect)) << "wanted: " << c.expect << "\n   got: " << p.text;
	}
}

// A balance to one side: one channel lower, whatever the level of the whole says.
TEST(SignalPath, OneChannelLowerIsNamed) {
	PathFacts f = clean();
	volume_of_channels({0.0, 0.0}, f);
	EXPECT_TRUE(describe_path(f).unchanged);
	volume_of_channels({0.0, -6.0}, f);
	EXPECT_FALSE(describe_path(f).unchanged);
	EXPECT_TRUE(contains(describe_path(f).text, "applied in software")) << describe_path(f).text;
	PathFacts none = clean();
	volume_of_channels({}, none);                  // nothing known: as it was
	EXPECT_TRUE(describe_path(none).unchanged);
}

// A direct or exclusive output has no mixer: 32-bit samples reach the driver whole. And a device
// that names none of its loudspeakers (a USB interface of numbered outputs, taken with no channel
// mask) takes stereo placed on its first two of four outputs as it is.
TEST(SignalPath, NothingMixesOnADirectWay) {
	PathFacts f = clean();
	f.stream.bits = 32;
	f.no_mixer = true;
	OutputPath p = describe_path(f);
	EXPECT_TRUE(p.verified) << p.text;
	EXPECT_TRUE(contains(p.text, "bit-perfect")) << p.text;
	f = clean();
	f.no_mixer = true;
	f.stream.channels = 4;
	f.stream.layout = {Channel::FL, Channel::FR, Channel::BL, Channel::BR};
	f.device_channels = 4;
	p = describe_path(f);
	EXPECT_TRUE(p.verified) << p.text;
}

TEST(SignalPath, SeveralProblemsAreAllListed) {
	PathFacts f = clean();
	f.graph_rate = 48000;
	f.stream_volume_min = 0.25;
	f.stream_volume_max = 0.5;
	f.others = {"Browser"};
	const OutputPath p = describe_path(f);
	EXPECT_TRUE(p.resampled);
	EXPECT_TRUE(contains(p.text, "resampled"));
	EXPECT_TRUE(contains(p.text, "stream volume -12.0 dB to -6.0 dB")) << p.text;
	EXPECT_EQ(in_english(fact(Phrase::StreamVolume, {0, 1})), "stream volume silent to at full");
	EXPECT_EQ(in_english(fact(Phrase::StreamVolume, {0, 0})), "stream volume silent");
	EXPECT_TRUE(contains(p.text, "shared with Browser"));
}

TEST(SignalPath, FloatAudioIsCalledUnprocessedNotBitPerfect) {
	PathFacts f = clean();
	f.stream.pcm = PcmFormat::F32;      // what a lossy decoder gives
	f.stream.bits = 32;
	f.device_format = "S16LE";          // fewer bits than a float, but there are no file bits to lose
	f.device_bits = 16;
	const OutputPath p = describe_path(f);
	EXPECT_TRUE(p.verified);
	EXPECT_EQ(p.text, "unprocessed to Test DAC (96.0 kHz, S16LE)");
	EXPECT_FALSE(describe_path(f).exact);       // decoded from a lossy codec: there are no samples of the file to keep
}

TEST(SignalPath, NativeDsd) {
	PathFacts f;
	f.stream.kind = SampleKind::DSD;
	f.stream.rate = 2822400;
	f.stream.channels = 2;
	f.transport = PathFacts::Transport::NativeDsd;
	f.dsd_layout = "DSD_U32_BE";
	f.have_target = true;
	f.target = "Test DAC";
	f.hardware = true;
	f.have_device_format = true;
	f.device_is_dsd = true;
	OutputPath p = describe_path(f);
	EXPECT_TRUE(p.verified);            // no volume or rate to check: DSD is passed through or not at all
	EXPECT_TRUE(p.exact);               // the bits of the file: what a window lights its mark for
	EXPECT_EQ(p.text, "native DSD (DSD_U32_BE) to Test DAC");
	f.have_device_format = false;
	p = describe_path(f);
	EXPECT_FALSE(p.verified);
	EXPECT_FALSE(p.exact);
	f.have_device_format = true;
	f.device_is_dsd = false;
	EXPECT_FALSE(describe_path(f).unchanged);
	// A plugin on the way that takes DSD, of which nobody knows what it does with it.
	PathFacts through = f;
	through.unchecked.push_back(windows_engine_unchecked(true, "x").front());
	EXPECT_FALSE(describe_path(through).exact);
}

// A filter or virtual output is never bit-perfect, but its software volume is still worth telling.
TEST(SignalPath, VolumeOfAVirtualOutputIsNamedToo) {
	PathFacts f = clean();
	f.hardware = false;
	f.target = "Equaliser";
	f.device_volume_min = f.device_volume_max = 0.5;
	const OutputPath p = describe_path(f);
	EXPECT_FALSE(p.unchanged);
	EXPECT_TRUE(contains(p.text, "\"Equaliser\" is not a sound device"));
	EXPECT_TRUE(contains(p.text, "device volume -6.0 dB applied in software"));
	// Without a known volume a virtual output is not asked for one.
	f.have_device_volume = false;
	EXPECT_FALSE(contains(describe_path(f).text, "not checked yet"));
}

// Opening DoP waits while checks are open and gives up quickly once the answer is certain.
TEST(SignalPath, DopBlockerSaysWhenWaitingCannotHelp) {
	PathFacts f = clean();
	f.transport = PathFacts::Transport::Dop;
	f.stream.rate = 176400;
	f.graph_rate = 176400;
	f.device_rate = 176400;
	bool final_answer = false;
	EXPECT_EQ(dop_blocker(f, false, &final_answer), "");
	EXPECT_TRUE(final_answer);

	f.stream_volume_min = f.stream_volume_max = 0.5;          // certain: somebody set a volume
	EXPECT_NE(dop_blocker(f, false, &final_answer), "");
	EXPECT_TRUE(final_answer);

	f.graph_rate = 0;                                         // the sound system has not started yet
	EXPECT_NE(dop_blocker(f, false, &final_answer), "");
	EXPECT_FALSE(final_answer);

	// A device that is just being reopened still shows its old rate: a reason, but not a final one.
	f = clean();
	f.transport = PathFacts::Transport::Dop;
	f.stream.rate = 176400;
	f.graph_rate = 0;
	EXPECT_TRUE(contains(dop_blocker(f, false, &final_answer), "the device runs at 96.0 kHz"));
	EXPECT_FALSE(final_answer);

	f.device_rate = 176400;                                   // only the open check is left
	EXPECT_TRUE(contains(dop_blocker(f, false, &final_answer), "could not check"));
	EXPECT_FALSE(final_answer);
}

TEST(SignalPath, DopOnlyOverAnUntouchedPath) {
	PathFacts f = clean();
	f.stream.rate = f.graph_rate = f.device_rate = 176400;
	EXPECT_EQ(dop_blocker(f), "");
	f.transport = PathFacts::Transport::Dop;
	EXPECT_EQ(describe_path(f).text, "DSD over PCM (DoP, 176.4 kHz) to Test DAC");
	EXPECT_EQ(dop_blocker(f), "");

	PathFacts g = f;
	g.stream_volume_min = g.stream_volume_max = 0.9;
	EXPECT_TRUE(contains(dop_blocker(g), "stream volume"));
	g = f;
	g.others = {"Browser"};
	EXPECT_TRUE(contains(dop_blocker(g), "shared with Browser"));
	g = f;
	g.graph_rate = 96000;
	EXPECT_TRUE(contains(dop_blocker(g), "resampled"));
	g = f;
	g.device_format = "S16LE";
	g.device_bits = 16;
	EXPECT_TRUE(contains(dop_blocker(g), "carries 16 of the 24 bits"));
	g = f;
	g.have_device_volume = false;       // not knowing is as bad as knowing it is wrong
	EXPECT_TRUE(contains(dop_blocker(g), "could not check"));
	g = f;
	g.have_target = false;
	EXPECT_NE(dop_blocker(g), "");

	// A sink that is not a device is refused, unless a test says it may be trusted.
	g = f;
	g.hardware = false;
	g.have_device_volume = false;
	EXPECT_TRUE(contains(dop_blocker(g), "not a sound device"));
	EXPECT_EQ(dop_blocker(g, true), "");
	g.bluetooth = true;
	EXPECT_NE(dop_blocker(g, true), "");
}

// PipeWire keeps a card that follows another device's clock in step by resampling, at equal rates
// too. DSD handed over as DSD it leaves alone.
TEST(SignalPath, AnotherDevicesClock) {
	PathFacts f = clean();
	f.clock_of = "A microphone";
	OutputPath p = describe_path(f);
	EXPECT_FALSE(p.exact);
	EXPECT_FALSE(p.resampled);          // there is no other rate to go to: the player is not to open again for it
	EXPECT_EQ(p.text, "96.0 kHz to Test DAC; not bit-perfect: resampled by the sound system to follow the clock of \"A microphone\"");
	EXPECT_TRUE(contains(dop_blocker(f), "the clock of \"A microphone\""));
	f.transport = PathFacts::Transport::NativeDsd;
	f.device_is_dsd = true;
	EXPECT_TRUE(describe_path(f).exact);
	// It follows another, and whether that keeps a time of its own is not known: nothing is claimed.
	f = clean();
	f.clock_open = true;
	p = describe_path(f);
	EXPECT_FALSE(p.verified);
	EXPECT_TRUE(contains(p.text, "not checked yet: whose clock the device follows")) << p.text;
	bool final_answer = true;
	EXPECT_FALSE(dop_blocker(f, false, &final_answer).empty());
	EXPECT_FALSE(final_answer);
}

// "The default output" becomes another device: DSD over PCM was allowed for the one before.
TEST(SignalPath, DopStaysWithTheOutputItWasAllowedFor) {
	PathFacts f = clean();
	f.stream.rate = f.graph_rate = f.device_rate = 176400;
	f.transport = PathFacts::Transport::Dop;
	f.target_id = "dac";
	EXPECT_FALSE(dop_for_another(f));   // (an output that is a device's own way: none other can come in its place)
	f.dop_for = "dac";
	EXPECT_FALSE(dop_for_another(f));
	EXPECT_EQ(dop_blocker(f), "");
	f.target_id = "another";
	f.target = "Another device";
	EXPECT_TRUE(dop_for_another(f));
	EXPECT_EQ(dop_blocker(f), "it is allowed for another output, not for \"Another device\"");
	EXPECT_EQ(dop_blocker(f, true), "it is allowed for another output, not for \"Another device\"");
	EXPECT_FALSE(describe_path(f).exact);
	f.have_target = false;              // between two outputs: not known yet, and nothing goes out
	EXPECT_FALSE(dop_for_another(f));
	EXPECT_FALSE(dop_blocker(f).empty());
}

// A stream can be linked to more than one output (by hand, in a patch bay), and what an output is
// given can be led on to another: DSD over PCM is noise there.
TEST(SignalPath, DopGoesToOneOutputAlone) {
	PathFacts f = clean();
	f.stream.rate = f.graph_rate = f.device_rate = 176400;
	f.transport = PathFacts::Transport::Dop;
	f.target_id = f.dop_for = "dac";
	f.dop_tied = true;
	bool final_answer = false;
	EXPECT_EQ(dop_blocker(f), "");
	PathFacts g = f;
	g.also_to = {"Another device"};
	EXPECT_EQ(dop_blocker(g, false, &final_answer), "it goes to \"Another device\" as well");
	EXPECT_TRUE(final_answer);
	EXPECT_NE(dop_blocker(g, true), "");
	EXPECT_FALSE(describe_path(g).exact);
	g = f;
	g.passed_on_to = {"Another device"};
	EXPECT_EQ(dop_blocker(g, false, &final_answer), "\"Another device\" is given what \"Test DAC\" is given");
	EXPECT_TRUE(final_answer);
	EXPECT_FALSE(describe_path(g).exact);        // (and the path says so too, not only the switch behind it)
	EXPECT_NE(describe_path(g).text.find("is given what"), std::string::npos);
	// Tied to one output, and none has been named yet: it waits.
	g = f;
	g.dop_for.clear();
	EXPECT_NE(dop_blocker(g, false, &final_answer), "");
	EXPECT_FALSE(final_answer);
	// PCM may go to several, but it is no longer known what becomes of all of it.
	g = clean();
	EXPECT_TRUE(describe_path(g).exact);
	g.passed_on_to = {"Another device"};         // what the device is given is as it was
	EXPECT_TRUE(describe_path(g).exact);
	g.also_to = {"Another device"};
	EXPECT_FALSE(describe_path(g).exact);
}

// Every channel has a link of its own to its own place: else some are missing, added up or exchanged, whatever
// the two ends say of themselves.
TEST(SignalPath, EveryChannelHasALinkOfItsOwn) {
	PathFacts f = clean();
	f.linked_channels = 2;
	EXPECT_TRUE(describe_path(f).exact);
	f.linked_channels = 1;
	EXPECT_FALSE(describe_path(f).exact);
	EXPECT_NE(describe_path(f).text.find("the links of all 2 channels (there is one)"), std::string::npos) << describe_path(f).text;
	bool final_answer = true;
	EXPECT_NE(dop_blocker(f, false, &final_answer), "");
	EXPECT_FALSE(final_answer);                  // (they come one after the other)
	f.linked_channels = 2;
	f.crossed_channels = true;
	EXPECT_NE(describe_path(f).text.find("not linked one to one"), std::string::npos) << describe_path(f).text;
	EXPECT_NE(dop_blocker(f, false, &final_answer), "");
	EXPECT_TRUE(final_answer);
	// More of ours than the device has are mixed, which is said; the links are all there are to it.
	f = clean();
	f.stream.channels = 6;
	f.linked_channels = 2;
	EXPECT_EQ(describe_path(f).text.find("the links of all"), std::string::npos);
}

TEST(GraphRoutes, HowTwoNodesAreJoined) {
	const std::map<uint32_t, GraphPort> ports = {{100, {1, "FL"}}, {101, {1, "FR"}}, {200, {2, "FL"}}, {201, {2, "FR"}}, {300, {3, "AUX0"}}, {301, {3, "AUX1"}}};
	const auto joined = [&](std::vector<GraphLink> links, uint32_t to = 2) {
		std::map<uint32_t, GraphLink> all;
		for (const GraphLink& l : links) all[(uint32_t)all.size() + 10] = l;
		const Wiring w = wiring(all, ports, 1, to);
		return std::to_string(w.channels) + (w.crossed ? " crossed" : "");
	};
	EXPECT_EQ(joined({}), "0");
	EXPECT_EQ(joined({{1, 100, 2, 200}}), "1");
	EXPECT_EQ(joined({{1, 100, 2, 200}, {1, 101, 2, 201}}), "2");
	EXPECT_EQ(joined({{1, 100, 2, 200}, {1, 101, 2, 200}}), "1 crossed");                    // added up
	EXPECT_EQ(joined({{1, 100, 2, 200}, {1, 100, 2, 201}}), "1 crossed");                    // one on both sides
	EXPECT_EQ(joined({{1, 100, 2, 201}, {1, 101, 2, 200}}), "2 crossed");                    // left for right
	EXPECT_EQ(joined({{1, 100, 2, 200}, {1, 101, 2, 201}, {1, 101, 2, 200}}), "2 crossed");
	EXPECT_EQ(joined({{1, 100, 3, 300}, {1, 101, 3, 301}}, 3), "2");                          // a card that names no loudspeakers
	EXPECT_EQ(joined({{1, 100, 2, 200}, {1, 101, 2, 201}, {1, 100, 3, 300}}), "2");           // (what goes elsewhere is another matter)
	// A card offered in parts, and the part led to the other part's outputs.
	const std::map<uint32_t, GraphLink> elsewhere = {{10, {1, 100, 3, 300}}, {11, {1, 101, 3, 301}}};
	EXPECT_FALSE(wiring(elsewhere, ports, 1, 3, {"AUX0", "AUX1"}).crossed);
	EXPECT_TRUE(wiring(elsewhere, ports, 1, 3, {"AUX2", "AUX3"}).crossed);
	EXPECT_EQ(joined({{1, 7, 2, 8}, {1, 9, 2, 10}}), "2");                                    // ports nobody told of
}

// Whatever lies between, an output that is given what another is given is found, and none that is not.
TEST(GraphRoutes, OutputsBehindAnother) {
	// 1 ours, 2 the DAC, 3 and 4 other sinks, 5 a filter in one node, 6 and 7 the two streams of a loopback, 8 a recorder, 9 a microphone
	const std::map<uint32_t, GraphNode> nodes = {{1, {false, 50}}, {2, {true, 40}}, {3, {true, 40}}, {4, {true, 40}}, {5, {false, 51}}, {6, {false, 52}}, {7, {false, 52}}, {8, {false, 53}}, {9, {false, 40}}};
	const auto behind = [&](std::vector<std::pair<uint32_t, uint32_t>> links) {
		std::map<uint32_t, GraphLink> all;
		for (const auto& [from, to] : links) all[(uint32_t)all.size() + 10] = {from, from * 100, to, to * 100};
		std::string found;
		for (const uint32_t id : outputs_behind(all, nodes, {2}, 1)) found += (found.empty() ? "" : " ") + std::to_string(id);
		return found;
	};
	EXPECT_EQ(behind({{1, 2}}), "");
	EXPECT_EQ(behind({{1, 2}, {2, 3}}), "3");
	EXPECT_EQ(behind({{1, 2}, {2, 5}, {5, 3}}), "3");
	EXPECT_EQ(behind({{1, 2}, {2, 6}, {7, 3}}), "3");
	EXPECT_EQ(behind({{1, 2}, {2, 5}, {5, 6}, {7, 3}, {3, 4}}), "3 4");
	EXPECT_EQ(behind({{1, 2}, {2, 8}}), "");                                  // a recorder
	EXPECT_EQ(behind({{1, 2}, {2, 5}, {5, 2}}), "");                          // a ring: what comes back is mixed in, which is said elsewhere
	EXPECT_EQ(behind({{1, 2}, {2, 5}, {5, 5}, {5, 6}, {7, 5}}), "");
	EXPECT_EQ(behind({{1, 2}, {9, 8}, {9, 3}}), "");                          // the session manager's nodes are not one program's
	EXPECT_EQ(behind({{1, 2}, {1, 3}, {3, 4}}), "");                          // (linked to our stream itself: told as that)
	EXPECT_EQ(behind({{7, 3}, {6, 4}, {1, 2}}), "");
}

// A factor that is nearly one changes the samples: it takes the marker off a word of DSD over PCM,
// and nothing it touched is bit-perfect.
TEST(SignalPath, AGainIsFullOnlyAtExactlyOne) {
	for (const double gain : {0.99995, 0.9999999, 1.0000001, 1.00005}) {
		SCOPED_TRACE(gain);
		const char* const words = gain < 1 ? "just below full" : "just above full";
		for (int which = 0; which < 5; ++which) {
			SCOPED_TRACE(which);
			PathFacts f = clean();
			if (which == 0) f.stream_volume_min = f.stream_volume_max = gain;
			if (which == 1) (gain < 1 ? f.stream_volume_min : f.stream_volume_max) = gain;     // of one channel
			if (which == 2) f.device_volume_min = f.device_volume_max = gain;
			if (which == 3) (gain < 1 ? f.device_volume_min : f.device_volume_max) = gain;
			if (which == 4) f.own_gain = gain;
			const OutputPath p = describe_path(f);
			EXPECT_FALSE(p.exact) << p.text;
			EXPECT_FALSE(p.verified);
			EXPECT_TRUE(contains(p.text, words)) << p.text;
			EXPECT_FALSE(contains(p.text, "0.0 dB")) << p.text;
			f.stream.rate = f.graph_rate = f.device_rate = 176400;
			f.transport = PathFacts::Transport::Dop;
			EXPECT_TRUE(contains(dop_blocker(f), words)) << dop_blocker(f);
			EXPECT_TRUE(contains(dop_blocker(f, true), words));
		}
	}
	// (What the first of them makes of a word with the marker 0x05 and no bit behind it.)
	EXPECT_NE((int64_t)std::llround(0x05000000 * 0.99995) >> 24, 0x05);
}

// Arietta's own volume is wanted by the listener, but it changes the samples, and the line says so.
TEST(SignalPath, OurOwnVolumeIsNamed) {
	PathFacts f = clean();
	f.own_gain = 0.25;
	f.own_bits = 24;
	OutputPath p = describe_path(f);
	EXPECT_FALSE(p.unchanged);
	EXPECT_TRUE(contains(p.text, "volume -12.0 dB by Arietta, with dither to 24 bits")) << p.text;
	EXPECT_FALSE(contains(p.text, "bit-perfect to")) << p.text;
	f.own_gain = 0.0;
	EXPECT_TRUE(contains(describe_path(f).text, "muted by Arietta"));
	// Full volume on a device with fewer bits than the audio: the stage reduces them.
	f.own_gain = 1.0;
	f.own_bits = 16;
	f.own_reduces = true;
	p = describe_path(f);
	EXPECT_TRUE(contains(p.text, "reduced to 16 bits with dither by Arietta")) << p.text;
	// Its dither noise-shaped (dither.h), turned down or not.
	f.own_shaped = true;
	EXPECT_TRUE(contains(describe_path(f).text, "reduced to 16 bits with noise-shaped dither by Arietta")) << describe_path(f).text;
	f.own_gain = 0.5;
	EXPECT_TRUE(contains(describe_path(f).text, "volume -6.0 dB by Arietta, with noise-shaped dither to 16 bits")) << describe_path(f).text;
	f.own_gain = 1.0;
	f.own_shaped = false;
	// Just set back to full: for a few milliseconds the stage still glides, and nothing is "reduced".
	f.own_reduces = false;
	f.own_bits = 24;
	p = describe_path(f);
	EXPECT_TRUE(contains(p.text, "volume gliding back to full")) << p.text;
	EXPECT_FALSE(contains(p.text, "reduced")) << p.text;
	// Full volume and nothing to reduce: it is not there at all.
	f.own_bits = 0;
	EXPECT_EQ(describe_path(f).text, "bit-perfect to Test DAC (96.0 kHz, S32LE)");
	// DoP must not go out with a volume on it.
	f = clean();
	f.transport = PathFacts::Transport::Dop;
	f.stream.rate = f.graph_rate = f.device_rate = 176400;
	EXPECT_TRUE(dop_blocker(f).empty());
	f.own_gain = 0.5;
	EXPECT_FALSE(dop_blocker(f).empty());
}

// A sink that says a format without a rate: a relay in front of a device (a sound card with four
// outputs that the sound system offers as two sinks of two), a filter. The first version read
// "no rate" as a rate of zero: "the device runs at 0.0 kHz, so its driver resamples", on a card
// that ran at the file's own rate (a USB interface, 2026-12-02), and the player then took the
// stream for resampled.
TEST(SignalPath, ARateThatIsNotSaidIsNotARateOfZero) {
	PathFacts f = clean();
	f.device_rate = 0;
	OutputPath p = describe_path(f);
	EXPECT_FALSE(p.resampled);
	EXPECT_FALSE(p.verified);                                       // of a sound device the rate is still to be known
	EXPECT_FALSE(contains(p.text, "0.0 kHz")) << p.text;
	EXPECT_FALSE(contains(p.text, "resampl")) << p.text;
	EXPECT_TRUE(contains(p.text, "not checked yet: the rate of the device")) << p.text;
	// What is no sound device is said to be none; of its rate nothing is said at all.
	f.hardware = false;
	f.have_device_volume = true;
	p = describe_path(f);
	EXPECT_FALSE(p.resampled);
	EXPECT_FALSE(contains(p.text, "0.0 kHz")) << p.text;
	EXPECT_FALSE(contains(p.text, "the rate of the device")) << p.text;
	EXPECT_TRUE(contains(p.text, "not a sound device")) << p.text;
}

// One part of a device as the watch gives it (pw_graph.h): the rate and the sample format of the
// card, the two channels of the part. Nothing is mixed: two channels go to two.
TEST(SignalPath, OnePartOfASoundCardWithMoreOutputs) {
	PathFacts f = clean();
	f.stream.rate = f.graph_rate = f.device_rate = 44100;
	f.target = "Card Line A";
	f.device_channels = 2;
	f.device_layout = {Channel::FL, Channel::FR};
	const OutputPath p = describe_path(f);
	EXPECT_TRUE(p.exact);
	EXPECT_EQ(p.text, "bit-perfect to Card Line A (44.1 kHz, S32LE)");
	// The card runs at another rate than the file's (another program holds it there).
	f.graph_rate = f.device_rate = 48000;
	EXPECT_TRUE(describe_path(f).resampled);
	EXPECT_TRUE(contains(describe_path(f).text, "resampled by the sound system, 44.1 kHz to 48.0 kHz"));
}

// A coded stream for a receiver (bitstream.h): the receiver gets the file's own bits where the
// device runs at the carrier's rate and nothing touches the words; what it makes of them is its own.
TEST(SignalPath, ACodedStreamForAReceiver) {
	PathFacts f = clean();
	f.transport = PathFacts::Transport::Coded;
	f.stream.kind = SampleKind::Coded;
	f.stream.coding = Coding::Eac3;
	f.stream.rate = f.graph_rate = f.device_rate = 192000;
	f.stream.pcm = PcmFormat::S16;
	f.stream.bits = 16;
	f.device_format = "S16_LE";
	f.device_bits = 16;
	f.target = "Receiver";
	OutputPath p = describe_path(f);
	EXPECT_TRUE(p.exact);
	EXPECT_EQ(p.text, "Dolby Digital Plus stream to Receiver, as the file has it, for the receiver to decode");
	f.stream.objects = true;
	EXPECT_EQ(describe_path(f).text, "Dolby Digital Plus stream with Atmos to Receiver, as the file has it, for the receiver to decode");
	f.stream.objects = false;
	// Anything on the way that would change the words is said, and then nothing is claimed.
	f.device_volume_max = f.device_volume_min = 0.5;
	p = describe_path(f);
	EXPECT_FALSE(p.exact);
	EXPECT_TRUE(contains(p.text, "Dolby Digital Plus stream to Receiver; not bit-perfect: device volume")) << p.text;
}

// The device's own volume control: named behind the rest when it lowers the level, and it takes
// nothing from "bit-perfect" (the samples reach the driver as they are).
TEST(SignalPath, TheDevicesOwnVolumeIsNamed) {
	PathFacts f = clean();
	f.have_hardware_volume = true;
	f.hardware_volume_min = f.hardware_volume_max = 0.25119;   // -12 dB
	OutputPath p = describe_path(f);
	EXPECT_EQ(p.text, "bit-perfect to Test DAC (96.0 kHz, S32LE); then the device's own volume control at -12.0 dB");
	EXPECT_TRUE(p.exact);
	// How the output reaches the device goes in brackets before it.
	p = describe_path(f, "direct and exclusive, no sound system in between");
	EXPECT_EQ(p.text, "bit-perfect to Test DAC (96.0 kHz, S32LE) (direct and exclusive, no sound system in between); then the device's own volume control at -12.0 dB");
	// Channels at different levels; muted; at full (nothing said); unknown (nothing said).
	f.hardware_volume_min = 0.1;
	EXPECT_TRUE(contains(describe_path(f).text, "the device's own volume control at -20.0 to -12.0 dB"));
	f.hardware_muted = true;
	EXPECT_TRUE(contains(describe_path(f).text, "; then the device's own volume control is muted"));
	f.hardware_muted = false;
	f.hardware_volume_min = f.hardware_volume_max = 1.0;
	EXPECT_EQ(describe_path(f).text, "bit-perfect to Test DAC (96.0 kHz, S32LE)");
	f.hardware_volume_min = f.hardware_volume_max = 0.5;
	// Set there by Arietta (the volume of DSD by the card's own control): said, the bars still lit.
	f.hardware_volume_ours = true;
	EXPECT_TRUE(contains(describe_path(f).text, "; then the device's own volume control at -6.0 dB, set there by Arietta for DSD"));
	EXPECT_TRUE(describe_path(f).exact);
	f.hardware_volume_ours = false;
	f.have_hardware_volume = false;
	EXPECT_EQ(describe_path(f).text, "bit-perfect to Test DAC (96.0 kHz, S32LE)");
	// A stream for a receiver to decode: a volume of the card is not what the receiver does.
	f.have_hardware_volume = true;
	f.transport = PathFacts::Transport::Coded;
	EXPECT_FALSE(contains(describe_path(f).text, "own volume"));
	// Also behind what changes the samples.
	f = clean();
	f.have_hardware_volume = true;
	f.hardware_volume_min = f.hardware_volume_max = 0.5;
	f.graph_rate = 48000;
	p = describe_path(f);
	EXPECT_FALSE(p.exact);
	EXPECT_TRUE(p.text.ends_with("; then the device's own volume control at -6.0 dB")) << p.text;
}
