// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A report about an output, for whoever looks into a fault on a device they do not have: what
// Arietta makes of the device, and what the system, its sound layer and the driver say of it, as
// plain text that the listener reads before handing it on (`arietta-play --report`, and the
// app's "Report about this output"). Sound devices differ in ways no test here can foresee; a
// fault on one that nobody here has is found from such a report.
//
// It names no music, no person and no computer: no host or user name, no serial number or
// unique id of a device, no path of a file. Device names stay: they are what the report is about.
#include <string>
#include <vector>

#include "engine/device_caps.h"
#include "engine/system_audio.h"

namespace arietta {

// "44.1, 48, 96 kHz"
std::string rate_list(const std::vector<uint32_t>& rates);
// What a device can do, in the lines `arietta-play --outputs` shows under it (without indent).
std::vector<std::string> ability_lines(const DeviceCaps& caps);

// The whole report about the output `id` of a way (Shared with an empty id: the default one).
std::string output_report(Route route, const std::string& id);
// Its first lines: which Arietta, which system, which FFmpeg.
std::string report_head();

// Each system's own part (system_audio_linux.cpp, system_audio_windows.cpp, system_audio_none.cpp):
// what the system is and the versions of what plays sound on it, a line each;
std::vector<std::string> system_lines();
// and what the sound layer and the driver say of the device, as text (lines ending in '\n').
std::string output_details(Route route, const std::string& id);

}  // namespace arietta
