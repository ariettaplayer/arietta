// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Decides what may be said about the way from our stream to the device: "bit-perfect" only if
// everything that could change the samples has been looked at and found harmless. This file is pure
// logic; the facts come from the output (pw_graph.h collects them from PipeWire).
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/output.h"
#include "engine/phrase.h"

namespace arietta {

// What is known about the path. Every group has a flag telling whether it is known at all.
struct PathFacts {
	AudioFormat stream;                 // what we hand to the sound system (for DoP: the PCM that carries it)
	// Coded: a stream for a receiver to decode, in the 16-bit words of its carrier (bitstream.h).
	enum class Transport { Pcm, NativeDsd, Dop, Coded } transport = Transport::Pcm;
	std::string dsd_layout;             // native DSD: the layout the device asked for, e.g. "DSD_U32_BE"
	uint32_t graph_rate = 0;            // rate the sound system runs our stream at; 0 = not known yet

	bool have_target = false;           // we know which node the stream is linked to
	std::string target;                 // its description
	std::string target_id;              // what the sound system calls it: tells one output from another
	bool hardware = false;              // it is a sound device (not a filter, a virtual or a network sink)
	bool bluetooth = false;

	bool have_device_format = false;    // the format the device was opened with
	bool device_is_dsd = false;
	std::string device_format;          // e.g. "S32LE"
	uint32_t device_rate = 0, device_channels = 0;
	// Nothing mixes the stream on its way (a direct or exclusive output): its own samples reach
	// the driver, 32-bit ones too, where a sound system's float mixer keeps 24 bits of them.
	bool no_mixer = false;
	ChannelLayout device_layout{};      // which loudspeaker each of its channels is; Unknown where it gives no name
	unsigned device_bits = 0;           // bits of a sample the device format carries
	// The device follows another's clock: the sound system then resamples what it plays all the
	// time, to keep the two together, though every rate reads the same. The other's description;
	// empty where the device keeps its own time.
	std::string clock_of;
	bool clock_open = false;            // it follows another, and whether that has a clock of its own is not known (yet)

	bool have_stream_volume = false;    // volume the sound system applies to our stream (1.0 = none)
	double stream_volume_min = 1.0, stream_volume_max = 1.0;
	bool stream_muted = false;

	bool have_device_volume = false;    // volume the sound system applies in software for the device
	double device_volume_min = 1.0, device_volume_max = 1.0;
	bool device_muted = false;

	// The device's own volume control, where it is known which one it is: what the device does to
	// the level after the driver (in its own chip or after the conversion to analogue; which, is
	// not known here). The samples reach the driver as they are, so it changes nothing of what
	// "bit-perfect" says; it is named so that a lowered level is not a mystery. 1.0: at full.
	bool have_hardware_volume = false;
	double hardware_volume_min = 1.0, hardware_volume_max = 1.0;
	bool hardware_volume_ours = false;   // set there by Arietta, for DSD (AlsaOutput::set_card_volume_for_dsd)
	bool hardware_muted = false;

	// Arietta's own volume stage in the output (volume.h): the volume it applies (1.0 = none), and the
	// bits it brings the samples to while it is at work (0 while it leaves them alone).
	double own_gain = 1.0;
	unsigned own_bits = 0;
	bool own_reduces = false;           // it is at work at full volume too: the audio has more bits than the device takes
	bool own_shaped = false;            // its dither is noise-shaped (dither.h)

	// DSD over PCM goes to one output alone (`dop_tied`), the one it is allowed for (its target_id):
	// the one that was chosen, or for "the default output" the one that was meant. The default may
	// become another device, a stream can be linked to another by hand, and nobody has said that
	// this one understands it. Tied and without a name: none is known yet, and it waits.
	bool dop_tied = false;
	std::string dop_for;
	uint64_t target_serial = 0;         // the target's other name there: an output can be chosen by it too
	// Further outputs our own stream is linked to beside the target, and those that are given what
	// the target is given (by hand in a patch bay, by a filter or a program behind it), by their names.
	std::vector<std::string> also_to, passed_on_to;
	// Where a graph of links leads there: how many of our channels have one of the target's to
	// themselves (-1: not told, or no such graph), and whether any are added up, sent twice or exchanged.
	int linked_channels = -1;
	bool crossed_channels = false;

	// What an ALSA device makes of the samples on their way to the wire ("Dolby Digital"), which no format
	// of it tells; empty: nothing known of.
	std::string encoded_to;
	// What the sound system's own converter in front of the device is set to do beyond that.
	std::vector<Fact> converter;

	std::vector<std::string> others;    // other programs whose audio is mixed into the same device
	// What the sound system may do to the samples that cannot be checked from here (Windows' sound
	// effects for a device, where they are not known to be off).
	std::vector<Fact> unchecked;
};

// What changes the samples (`changes`) and what could not be checked yet (`unknown`).
struct PathFindings {
	std::vector<Fact> changes, unknown;
	bool resampled = false;
};
PathFindings examine_path(const PathFacts& facts);

// The lowest and the highest of a device's channels, in dB, as what the sound system does to its level.
void volume_of_channels(const std::vector<double>& levels_db, PathFacts& facts);

// The line for the listener, the same in its parts (OutputPath::way), and the flags.
// `how`: how the output reaches the device, which goes in brackets behind the rest
// ("direct and exclusive, no sound system in between"); empty: nothing.
OutputPath describe_path(const PathFacts& facts, const Fact& how = {});
// `unchecked` for a stream through Windows' shared audio engine. Never empty: the engine is known
// to hold down peaks near full scale at its end, whatever is switched off (not measured by this
// project), and whether it did so to the music cannot be seen from here. `effects_off`: the device
// says that its sound effects are off.
std::vector<Fact> windows_engine_unchecked(bool effects_off, const std::string& device);
// What the device's own volume control does, for the path line ("the device's own volume at
// -12.0 dB"), or nothing if it is at full or not known.
Fact hardware_volume_said(const PathFacts& facts);
// The end of the path line to a player elsewhere on the network, said once: what it does there is its own affair.
inline constexpr const char* kPlayedThere = "; its own program plays it from there, and may change the rate or the level, which cannot be seen from here";

// DSD over PCM may only be sent if nothing touches the samples. Returns what stands in the way, or an
// empty string if DoP can go out. `facts.stream` must be the PCM format that would carry it.
// trust_virtual: accept a sink that is not a sound device (for tests against a silent sink).
// final_answer: set to true when every check has been made, so that waiting will not change the
// answer by itself; false while something is still unknown.
std::string dop_blocker(const PathFacts& facts, bool trust_virtual = false, bool* final_answer = nullptr);
// The stream leads to another output than the one DSD over PCM is allowed for: it must stop at
// once, whatever else is known or still open.
bool dop_for_another(const PathFacts& facts);

}  // namespace arietta
