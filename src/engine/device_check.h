// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A silent check of a sound device: digital silence in every format and at every rate the device
// says it takes, through the very output Arietta plays with, and then what really happened:
// whether it opened, what the output says of the way to the device (the path line), what the
// kernel's driver set the card to while it ran, and how fast the device took the samples by
// the computer's clock. Drivers that claim more than they do show up here: a rate refused when
// it is set, a card that runs at another rate or with other channels than it was asked for, a
// clock far off.
//
// Nothing is heard but silence. The listener is told to turn the volume down all the same: a
// device that misreads a format can make noise of silence, and DSD silence read as PCM is a
// thump. Native DSD is tried only when asked for, DSD over PCM only where the listener says
// the DAC understands it (the same rule as for playing).
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/device_caps.h"
#include "engine/output.h"
#include "engine/system_audio.h"

namespace arietta {

struct CheckOptions {
	bool dsd = false;        // native DSD at every DSD rate the device names
	bool dop = false;        // DSD over PCM: only for a DAC the listener says understands it
	double seconds = 1.2;    // silence per format, measured once the device has begun to take it
	OutputOptions output;    // as for playing (a lead-in; the tests' trust in a plugin's clock)
};

// What the kernel says a card runs at (on Linux /proc/asound/cardC/pcmDp/sub0/hw_params).
struct KernelView {
	bool known = false;      // the device was open and said so
	std::string format;      // "S32_LE", "DSD_U32_BE"
	uint32_t rate = 0;
	unsigned channels = 0;
	unsigned long period = 0, buffer = 0;
};
// The kernel's text, as /proc has it ("closed" for a device nobody has open).
KernelView parse_hw_params(const std::string& text);

// One format tried.
struct CheckTry {
	AudioFormat format;
	bool dop = false;        // the DSD goes inside PCM
};
struct CheckResult {
	CheckTry tried;
	bool opened = false;
	std::string error;                  // why it did not open, or what went wrong while it ran
	OutputPath path;                    // what the output said of the way while the silence played
	KernelView kernel;                  // what the kernel said of the card meanwhile
	double clock = 0;                   // the device's pace by the computer's clock (1: as asked); 0: not measured
	std::vector<std::string> findings;  // what was not as asked, in words
};

// The formats a check tries on a device that says `caps` of itself: 24-bit PCM in two channels
// at every rate, 16-bit at 44.1 and 48 kHz, the most channels it names at one rate; native DSD
// at its DSD rates and DSD over PCM where its rates carry it, if asked for.
std::vector<CheckTry> check_tries(const DeviceCaps& caps, const CheckOptions& options);
// The channels a check sends where it sends "two": two where the device takes two; a device that
// takes fewer, or names only arrangements of more, as it is (the most it names). The self-test's
// one rate goes by it too.
struct CheckPair {
	uint32_t channels = 2;
	ChannelLayout layout{};
};
CheckPair check_pair(const DeviceCaps& caps);
// The tries on `out` (opened for PCM), then on the output opened again by `open_dop` for DSD over
// PCM where the tries have it, each said as it goes, and the summary. check_device is this on an
// output of the system.
using OpenForDop = std::function<std::unique_ptr<Output>(const OutputOptions&, std::string* why)>;
std::vector<CheckResult> run_check_tries(std::unique_ptr<Output> out, const std::vector<CheckTry>& tries, const std::string& kernel, bool direct,
                                         const CheckOptions& options, const OpenForDop& open_dop, const std::function<void(const std::string&)>& say,
                                         const std::atomic<bool>& stop);
// What is not as asked (pure logic): the rate, format family and channels the kernel set
// against what the output was opened for, and the clock. `direct`: nothing between Arietta and
// the card, so the kernel must show the stream's own rate and channels.
std::vector<std::string> judge(const CheckResult& result, bool direct);
// One result in words, on one line (findings follow on lines of their own).
std::string check_words(const CheckResult& result);

// Runs the check on the output `id` of a way (Shared with an empty id: the default), says what
// it does through `say` as it goes, and returns the results. `stop` ends it early.
std::vector<CheckResult> check_device(Route route, const std::string& id, const CheckOptions& options,
                                      const std::function<void(const std::string&)>& say, const std::atomic<bool>& stop);

// Per system: the kernel's device behind an output ("hw:1,0"), or "" where there is none or it
// cannot be known; and what the kernel says of that device now ("" if nothing).
std::string kernel_device_of(Route route, const std::string& id);
std::string kernel_params_now(const std::string& device);

}  // namespace arietta
