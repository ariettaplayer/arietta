// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Recording what an output sends, for the bit-perfect self-test (self_test.h): where the way to
// the device can be listened back to. Through PipeWire that is the monitor of the sink played to
// (what PipeWire hands the device, before the device's own volume); on the direct way it is a
// capture device the listener chooses and has cabled to the output (a digital output looped back
// into a digital input, or a card's own loopback).
//
// Nothing here plays anything, and a capture opens nothing the listener has not named: the
// monitor of the output in use, or the capture device given.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/device_caps.h"
#include "engine/system_audio.h"

namespace arietta {

struct Recording {
	uint32_t rate = 0;
	uint32_t channels = 0;
	ChannelLayout layout{};         // where its channels belong, where the recording says
	std::vector<int32_t> samples;   // interleaved, 32 bits a sample (a 16-bit capture's moved up)
	unsigned bits = 32;             // what the capture holds of a sample (16 for a 16-bit device): no more can be told
	unsigned gaps = 0;              // times the recording itself lost samples (its device overran)
	bool cut = false;               // it reached the longest it may be and stopped there
	std::string error;              // what went wrong while it recorded
	size_t frames() const { return channels ? samples.size() / channels : 0; }
};

class Capture {
public:
	virtual ~Capture() = default;
	// Begins recording at this rate and in these channels (where it can: a device may refuse,
	// which `error` then says), for `longest` seconds at most. Returns once it records.
	virtual bool start(uint32_t rate, uint32_t channels, const ChannelLayout& layout, double longest, std::string* error) = 0;
	// Stops, and what came.
	virtual Recording stop() = 0;
	// Where it records from, for people ("PipeWire's monitor of <sink>", "<card>, capture").
	virtual std::string name() const = 0;
};

// What the self-test records from, for an output of a way. `device`: a capture device the
// listener chose (its id from list_inputs()); empty: the output's own monitor, where the way has
// one. Null with the reason where there is nothing to record from.
std::unique_ptr<Capture> open_capture(Route route, const std::string& output_id, const std::string& device, std::string* why = nullptr);

// Whether the way records its own output without a capture device being named (a sound system's
// monitor).
bool has_monitor(Route route);

// The capture devices of this computer that can be chosen for it.
std::vector<DeviceCaps> list_inputs();

}  // namespace arietta
