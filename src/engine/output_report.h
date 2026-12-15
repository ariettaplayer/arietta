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

// An output's id as a word to type after its option: in double quotes where a shell would take
// it apart otherwise. A Windows id has braces ("{0.0.0.00000000}.{...}"), which PowerShell reads
// as a script block and leaves out: given unquoted, the endpoint took the option after it for the
// id (2026-12-13).
std::string shell_word(const std::string& id);

// The output among `outputs` that `given` names: the one whose id it is, else the only one whose
// name has it, capitals aside ("usb dac" for "Speakers (USB DAC)"). Null where none
// does, or where several names have it (`several` then holds them).
const DeviceCaps* output_named(const std::vector<DeviceCaps>& outputs, const std::string& given, std::vector<std::string>* several = nullptr);

// The whole report about the output `id` of a way (Shared with an empty id: the default one).
std::string output_report(Route route, const std::string& id);
// Its first lines: which Arietta, which system, which FFmpeg.
std::string report_head();
// The text with what tells one unit or computer from another left out (the report is pasted into
// public bug reports): the serial in a USB card's name ("alsa_output.usb-<maker>_<model>_<serial>-00
// .analog-stereo"), six two-digit hex numbers in a row (a Bluetooth or network address), and a
// GUID in braces (a Windows endpoint's number). The whole report goes through it.
std::string without_ids(std::string text);

// Each system's own part (system_audio_linux.cpp, system_audio_windows.cpp, system_audio_none.cpp):
// what the system is and the versions of what plays sound on it, a line each;
std::vector<std::string> system_lines();
// and what the sound layer and the driver say of the device, as text (lines ending in '\n').
std::string output_details(Route route, const std::string& id);

}  // namespace arietta
