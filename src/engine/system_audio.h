// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The ways to the sound devices of the system Arietta runs on, whichever system that is. The app
// and the command line ask here and name no sound system themselves.
//
// Every system has two ways:
//   Shared: through the system's own sound layer, together with other programs (PipeWire on
//           Linux, WASAPI in shared mode on Windows). The layer may mix and change the rate; the
//           output finds out whether it does and says so.
//   Direct: to the device alone, past the layer (ALSA's hardware devices on Linux, WASAPI in
//           exclusive mode on Windows). Nothing else plays meanwhile, and nothing is changed
//           on the way.
// Windows has a third:
//   Asio:   through an ASIO® driver, the device maker's own way to it alone (asio_output.h; ASIO
//           is a registered trademark of Steinberg Media Technologies GmbH). Elsewhere there are
//           no such outputs, and the name is no way.
// One file per system implements this (system_audio_linux.cpp, system_audio_windows.cpp); a
// system without one gets system_audio_none.cpp, which offers nothing.
#include <memory>
#include <string>
#include <vector>

#include "engine/default_device.h"
#include "engine/device_caps.h"
#include "engine/output.h"

namespace arietta {

enum class Route { Shared, Direct, Asio };

// The name of a way as settings keep it ("pipewire" and "alsa" on Linux, "wasapi",
// "wasapi-exclusive" and "asio" on Windows), and the way a name means; false for a name of no
// way here.
std::string route_kind(Route route);
bool route_of(const std::string& kind, Route& route);
// For people: "Through the sound system (PipeWire), shared with other programs".
std::string route_words(Route route);
// The sound layer's own name ("PipeWire"), and what the command line calls a device of each
// way ("--target", "--alsa", "--asio").
std::string sound_system_name();
std::string route_option(Route route);

// The devices of a way, the system's default (if it says) marked. Empty with the reason where
// there are none or the layer cannot be asked.
std::vector<DeviceCaps> list_outputs(Route route, std::string* why = nullptr);

// The system's default output as it is now; without an id where there is none, or it cannot be told
// ("default" is no device: it is whichever the system says at the moment).
inline DeviceCaps default_output_now() {
	for (DeviceCaps& o : list_outputs(Route::Shared))
		if (o.is_default) {
			if (!o.device_id.empty() || o.id == "default") o.id = o.device_id;
			return std::move(o);
		}
	return {};
}

// The direct way to the device behind an output of the shared way (empty: the system's default): that
// output of Route::Direct, with what is known of the device (rates it takes itself, not only those the
// sound system switches to). Without an id where there is none: a filter, a virtual or Bluetooth output,
// outputs of a card that the direct way does not play on, or a system that names no device.
DeviceCaps direct_way(const std::string& shared_id);

// The id under which an output is known now that was kept under `id` with the name it had
// then. Most are known as ever. Not so the outputs of a graphics card on Linux: they were
// kept by a device number that the system deals out anew as monitors and receivers come and
// go, and are known by what is connected to them now (alsa_output.h).
std::string output_id_now(Route route, const std::string& id, const std::string& name);

struct OutputOptions {
	bool allow_dop = false;      // DSD may go inside PCM to a device the listener says understands that
	// For the system's default output: where the outputs opened one after the other say which device
	// it is, and the one that DSD over PCM is allowed for (another is never sent it, whatever is the
	// default later). None given: each output by itself takes the first device its stream leads to.
	std::shared_ptr<DefaultDevice> default_device;
	bool dop_only = false;       // never native DSD, only DoP (tests, and DACs that misreport)
	bool trust_virtual = false;  // tests only: DoP may go to what is not a sound device
	// Seconds of silence before a stream's first audio on the direct way, so that a receiver or
	// a screen has found the signal when the music comes (an HDMI receiver mutes for half a
	// second or so while it does). Below zero: as the output needs, which is kLeadInHdmi on an
	// output of a graphics card with something connected, and nothing on any other.
	double lead_in = -1;
	bool trust_clock = false;    // tests only: a device that is a sound server's plugin counts as hardware with a clock
	// Arietta's volume for DSD with the card's own volume control (direct ALSA output only:
	// AlsaOutput::set_card_volume_for_dsd). Off unless the listener asks.
	bool card_volume_for_dsd = false;
};

// An output to the device `id` of a way (Shared with an empty id: the system's default). Null
// with the reason where this system has no such way.
std::unique_ptr<Output> open_output(Route route, const std::string& id, const OutputOptions& options, std::string* why = nullptr);

}  // namespace arietta
