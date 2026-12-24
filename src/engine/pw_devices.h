// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Asks PipeWire which outputs there are and what each of them can do.
#include <string>
#include <vector>

#include "engine/device_caps.h"

namespace arietta {

// Every audio output (sink) of the sound system with its abilities. The PCM rates are the ones the
// sound system may actually run the device at: its allowed rates (or the one rate it is forced to)
// as far as the device takes them. Takes a few hundredths of a second; returns an empty list and
// sets `error` if the sound system cannot be reached.
std::vector<DeviceCaps> list_pipewire_outputs(std::string* error = nullptr);

// Whether PipeWire can be connected to at all (it is asked nothing).
bool pipewire_is_there();

// For a report about an output (output_report.h): what PipeWire says of the output `target`
// (the default if empty) and of the card's node behind it where it is a part of a card: its
// properties (without serial numbers and the like), the formats it offers and the one it runs
// at, its volumes; the versions and the clock's settings. `alsa_device` is set to the ALSA device
// it plays to ("hw:1,0") where it is a sound card's.
std::string pipewire_report(const std::string& target, std::string* alsa_device = nullptr);
// The card's device ("hw:1,0") behind the output `target` (empty: the default), or "" for an
// output that is no sound card.
std::string pipewire_alsa_device(const std::string& target);

// The output a stream would go to: the one called `target`, or the default one if `target` is empty.
// `id` is empty in the result if there is no such output.
DeviceCaps find_pipewire_output(const std::string& target);

}  // namespace arietta
