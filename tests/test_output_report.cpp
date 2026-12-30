// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The report about an output (engine/output_report.h): what a device can do in the words of
// --outputs, and a report that says which Arietta and which system it comes from without naming
// the computer. What PipeWire says of a sink is checked in tests/pw_integration.py (the scenario
// a_report_says_what_the_sound_system_says_of_an_output), against a sound system of its own.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <regex>
#include <string>
#include <filesystem>

#ifdef __linux__
#include <unistd.h>
#endif

#include "engine/device_check.h"
#include "engine/null_output.h"
#include "engine/output_report.h"
#include "engine/version.h"

using namespace arietta;

TEST(OutputReport, WhatADeviceCanDoInWords) {
	DeviceCaps caps;
	caps.rates = {44100, 48000, 96000};
	caps.max_bits = 24;
	caps.channels = 2;
	caps.layouts = {{2, ChannelLayout{Channel::FL, Channel::FR}}};
	caps.dsd_rates = {2822400, 3072000, 5644800};
	const std::vector<std::string> lines = ability_lines(caps);
	ASSERT_EQ(lines.size(), 3u);
	EXPECT_EQ(lines[0], "PCM  up to 24 bits, 2 channels, at 44.1, 48, 96 kHz");
	EXPECT_EQ(lines[1], "Loudspeakers  stereo");
	EXPECT_EQ(lines[2], "DSD  native: DSD64, DSD128 (and the same at the rates of the 48 kHz family)");

	// A device that somebody else has open says nothing of itself.
	const std::vector<std::string> busy = ability_lines(DeviceCaps{});
	ASSERT_EQ(busy.size(), 1u);
	EXPECT_NE(busy[0].find("in use at the moment"), std::string::npos);

	EXPECT_EQ(rate_list({44100, 352800, 768000}), "44.1, 352.8, 768 kHz");
}

TEST(OutputReport, ItSaysWhichArietta) {
	const std::string head = report_head();
	EXPECT_EQ(head.rfind("Arietta " + arietta_version(), 0), 0u) << head;
	EXPECT_NE(head.find("\nSystem: "), std::string::npos) << head;
	EXPECT_NE(head.find("\nFFmpeg "), std::string::npos) << head;
	const std::string version = arietta_version();
	EXPECT_TRUE(std::regex_search(version, std::regex("^[0-9]+\\.[0-9]+\\.[0-9]+( |$)"))) << version;
}

#ifdef __linux__
// A device that is no sound card (ALSA's file device): what ALSA says it takes, and the
// computer's name nowhere.
TEST(OutputReport, WhatALinuxDeviceSaysOfItself) {
	const std::string path = (std::filesystem::temp_directory_path() / "arietta-report.raw").generic_string();
	const std::string device = "file:FILE=" + path + ",FORMAT=raw";
	const std::string report = output_report(Route::Direct, device);
	std::filesystem::remove(path);
	EXPECT_NE(report.find("(Linux "), std::string::npos) << report;
	EXPECT_NE(report.find("not among the outputs listed now"), std::string::npos) << report;
	EXPECT_NE(report.find("ALSA "), std::string::npos) << report;
	EXPECT_NE(report.find("What it takes, asked by Arietta:"), std::string::npos) << report;
	EXPECT_NE(report.find("Formats: "), std::string::npos) << report;
	EXPECT_NE(report.find("S16_LE"), std::string::npos) << report;
	char host[256] = {};
	if (gethostname(host, sizeof host - 1) == 0 && std::strlen(host) >= 4) EXPECT_EQ(report.find(host), std::string::npos) << "the computer's name is in the report";
}
#endif

// The silent check (engine/device_check.h): what it tries, and what it calls not as asked.
TEST(DeviceCheck, WhatTheKernelSays) {
	const KernelView k = parse_hw_params("access: RW_INTERLEAVED\nformat: S32_LE\nsubformat: STD\nchannels: 2\nrate: 44100 (44100/1)\nperiod_size: 1102\nbuffer_size: 8820\n");
	EXPECT_TRUE(k.known);
	EXPECT_EQ(k.format, "S32_LE");
	EXPECT_EQ(k.rate, 44100u);
	EXPECT_EQ(k.channels, 2u);
	EXPECT_EQ(k.period, 1102u);
	EXPECT_EQ(k.buffer, 8820u);
	EXPECT_FALSE(parse_hw_params("closed\n").known);
	EXPECT_FALSE(parse_hw_params("").known);
}

TEST(DeviceCheck, WhatIsTried) {
	DeviceCaps caps;
	caps.rates = {44100, 48000, 96000, 176400, 352800};
	caps.max_bits = 32;
	caps.channels = 2;
	caps.layouts = {{2, ChannelLayout{Channel::FL, Channel::FR}}};
	caps.dsd_rates = {2822400, 5644800};
	CheckOptions how;
	std::vector<CheckTry> tries = check_tries(caps, how);
	ASSERT_EQ(tries.size(), 7u);   // five rates at 24 bits, 16 bits at 44.1 and 48
	EXPECT_EQ(tries[0].format.rate, 44100u);
	EXPECT_EQ(tries[0].format.bits, 24u);
	EXPECT_EQ(tries[5].format.bits, 16u);
	for (const CheckTry& t : tries) EXPECT_EQ(t.format.kind, SampleKind::PCM);
	how.dsd = true;
	how.dop = true;
	tries = check_tries(caps, how);
	ASSERT_EQ(tries.size(), 11u);   // and DSD64, DSD128 natively and over PCM (carried at 176.4 and 352.8)
	EXPECT_EQ(tries[7].format.kind, SampleKind::DSD);
	EXPECT_FALSE(tries[7].dop);
	EXPECT_TRUE(tries[9].dop);
	EXPECT_EQ(tries[10].format.rate, 5644800u);

	// A card of six channels is also tried with all of them, as it names them.
	caps.dsd_rates.clear();
	caps.layouts.push_back({6, ChannelLayout{Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::SL, Channel::SR}});
	tries = check_tries(caps, CheckOptions{});
	ASSERT_EQ(tries.size(), 8u);
	EXPECT_EQ(tries.back().format.channels, 6u);
	EXPECT_EQ(tries.back().format.rate, 48000u);
	EXPECT_EQ(tries.back().format.layout[3], Channel::LFE);

	// One that says nothing of its rates (in use) is not tried at all.
	EXPECT_TRUE(check_tries(DeviceCaps{}, CheckOptions{}).empty());
}

// Where the output cannot be opened again for DSD over PCM (the card not given back yet, a
// reservation refused, the output gone), that is said, and its tries count as refused: the
// summary said "N tried: N as asked" without them, and the command line ended without a fault.
TEST(DeviceCheck, ADopOutputThatCannotBeOpenedIsSaid) {
	DeviceCaps caps;
	caps.rates = {44100, 176400};
	caps.max_bits = 24;
	CheckOptions how;
	how.dop = true;
	how.seconds = 0.05;
	const std::vector<CheckTry> tries = check_tries(caps, how);
	const size_t dop = (size_t)std::count_if(tries.begin(), tries.end(), [](const CheckTry& t) { return t.dop; });
	ASSERT_EQ(dop, 1u);
	std::vector<std::string> said;
	std::atomic<bool> stop{false};
	const std::vector<CheckResult> results = run_check_tries(
	    std::make_unique<NullOutput>(), tries, "", false, how,
	    [](const OutputOptions& o, std::string* why) -> std::unique_ptr<Output> {
		    EXPECT_TRUE(o.dop_only);
		    *why = "the card is busy";
		    return nullptr;
	    },
	    [&](const std::string& line) { said.push_back(line); }, stop);
	ASSERT_EQ(results.size(), tries.size());
	EXPECT_FALSE(results.back().opened);
	EXPECT_TRUE(results.back().tried.dop);
	EXPECT_NE(results.back().error.find("the card is busy"), std::string::npos) << results.back().error;
	bool told = false;
	for (const std::string& l : said) told = told || l.find("the card is busy") != std::string::npos;
	EXPECT_TRUE(told);
	EXPECT_NE(said.back().find("1 refused"), std::string::npos) << said.back();
}

TEST(DeviceCheck, WhatIsNotAsAsked) {
	CheckResult r;
	r.tried.format.kind = SampleKind::PCM;
	r.tried.format.rate = 96000;
	r.tried.format.channels = 2;
	r.tried.format.bits = 24;
	r.opened = true;
	r.kernel = parse_hw_params("format: S32_LE\nchannels: 2\nrate: 96000 (96000/1)\n");
	r.clock = 1.001;
	EXPECT_TRUE(judge(r, true).empty());

	// A driver that took the rate and runs the card at another.
	r.kernel.rate = 48000;
	std::vector<std::string> found = judge(r, true);
	ASSERT_EQ(found.size(), 1u);
	EXPECT_NE(found[0].find("runs at 48000 Hz, not at 96000 Hz"), std::string::npos) << found[0];
	// Through a sound system that says it resamples to 48 kHz, that is what was to be expected.
	r.path.resampled = true;
	r.path.system_rate = 48000;
	EXPECT_TRUE(judge(r, false).empty());
	r.path = {};
	r.kernel.rate = 96000;

	// A clock that runs as if the rate were another.
	r.clock = 0.918;
	found = judge(r, true);
	ASSERT_EQ(found.size(), 1u);
	EXPECT_NE(found[0].find("0.918 times"), std::string::npos) << found[0];
	EXPECT_NE(found[0].find("about 88128 Hz"), std::string::npos) << found[0];
	r.clock = 1.0;

	// Other channels than asked for, on the direct way.
	r.kernel.channels = 8;
	EXPECT_EQ(judge(r, true).size(), 1u);
	EXPECT_TRUE(judge(r, false).empty());     // a sound system may open a card with all its channels
	r.kernel.channels = 2;

	// Native DSD that the card was set up for as PCM, and DSD64 at the wrong rate of words.
	r.tried.format.kind = SampleKind::DSD;
	r.tried.format.rate = 2822400;
	r.kernel = parse_hw_params("format: S32_LE\nchannels: 2\nrate: 88200 (88200/1)\n");
	found = judge(r, true);
	ASSERT_EQ(found.size(), 1u);
	EXPECT_NE(found[0].find("not a DSD format"), std::string::npos) << found[0];
	r.kernel = parse_hw_params("format: DSD_U32_BE\nchannels: 2\nrate: 88200 (88200/1)\n");
	EXPECT_TRUE(judge(r, true).empty());
	r.kernel.rate = 176400;
	EXPECT_EQ(judge(r, true).size(), 1u);
	// The same DSD over PCM: S32 at a sixteenth of the DSD rate.
	r.tried.dop = true;
	r.kernel = parse_hw_params("format: S32_LE\nchannels: 2\nrate: 176400 (176400/1)\n");
	EXPECT_TRUE(judge(r, true).empty());

	// Refused although it says it takes it.
	CheckResult refused;
	refused.tried = r.tried;
	refused.error = "Invalid argument";
	ASSERT_EQ(judge(refused, true).size(), 1u);
	EXPECT_NE(check_words(refused).find("refused (Invalid argument)"), std::string::npos);
}

// The report is pasted into public bug reports: no serial number, Bluetooth address or endpoint id
// that tells one unit or computer from another may be left in it. Sound systems name a USB card
// by its udev serial ("<maker>_<model>_<the unit's serial number>"), a Bluetooth sink by its
// address, and Windows an endpoint by a number of its own; the description of the device stays.
TEST(OutputReport, NoSerialNumberAddressOrEndpointIdIsLeftInIt) {
	const std::string text =
	    "  --target alsa_output.usb-Maker_Model_SN0123456789-00.analog-stereo\n"
	    "  node.name = \"alsa_output.usb-Maker_Model_SN0123456789-00.analog-stereo\"\n"
	    "  device.name = alsa_card.usb-Maker_Model_SN0123456789-00\n"
	    "  Listed: alsa_input.usb-Maker_Model_SN0123456789-00.analog-stereo, bluez_output.AA_BB_CC_DD_EE_FF.1\n"
	    "  api.bluez5.address = AA:BB:CC:DD:EE:FF\n"
	    "  other = 0a-1b-2c-3d-4e-5f\n"
	    "  WASAPI, device {0.0.0.00000000}.{6a5b3f0e-1c2d-4e3f-8a9b-0c1d2e3f4a5b}\n";
	const std::string clean = without_ids(text);
	for (const char* id : {"SN0123456789", "AA_BB_CC_DD_EE_FF", "AA:BB:CC:DD:EE:FF", "0a-1b-2c-3d-4e-5f", "6a5b3f0e", "0c1d2e3f4a5b"})
		EXPECT_EQ(clean.find(id), std::string::npos) << id << " in\n" << clean;
	for (const char* stays : {"alsa_output.usb-", "-00.analog-stereo", "alsa_card.usb-", "bluez_output.", "{0.0.0.00000000}", "WASAPI, device"})
		EXPECT_NE(clean.find(stays), std::string::npos) << stays << " not in\n" << clean;
	// What names no unit comes back as it was.
	for (const std::string kept : {"HDA Intel PCH at 0xf7210000 irq 31\n", "  api.alsa.path = usb-0000:0e:00.0-4\n", "  USB id 0d8c:0102, 44.1 kHz at 12:34:56\n",
	                               "  device.description = \"Some DAC_2 Analog Stereo\"\n"})
		EXPECT_EQ(without_ids(kept), kept);
	// A maker's name with a dot in it, as real ones have ("Apple Inc."): the name was cut at its
	// first dot, and the serial behind it stayed. The unit's name ends at its interface number.
	for (const auto& [given, stays] : std::vector<std::pair<std::string, std::string>>{
	         {"node.name = alsa_output.usb-Maker__Inc._USB-C_to_3.5mm_Adapter_SN0123456789-00.analog-stereo\n", "-00.analog-stereo\n"},
	         {"node.name = alsa_output.usb-Maker_Co._Ltd._DAC_SN0123456789-01.analog-surround-51\n", "-01.analog-surround-51\n"},
	         {"device.name = alsa_card.usb-Maker_Inc._DAC_SN0123456789-00\n", "-00\n"},
	         {"node.name = alsa_output.usb-Maker_Inc._DAC_SN0123456789.analog-stereo\n", "(left out)\n"}}) {
		const std::string clean_one = without_ids(given);
		EXPECT_EQ(clean_one.find("SN0123456789"), std::string::npos) << clean_one;
		EXPECT_EQ(clean_one.find("Maker"), std::string::npos) << clean_one;
		EXPECT_NE(clean_one.find(stays), std::string::npos) << clean_one;
	}
	// The report as a whole goes through it: the scenario a_report_says_what_the_sound_system_says_of_an_output
	// (tests/pw_integration.py) asks a sink of such a name in a sound system of its own.
}
