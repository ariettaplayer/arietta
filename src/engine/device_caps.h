// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What an output device can do, and how to play a given format on it as well as it allows.
//
// The rule is simple: change as little as possible. A format the device takes goes out untouched.
// Otherwise nothing of the music's band is given up unless the device forces it: the rate becomes
// the lowest one the device has that is not below the source's, and only if there is none, the
// highest it has. DSD goes out as DSD where the device takes that rate; where it has to be converted
// to PCM, it is converted straight to a rate the device has.
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/bitstream.h"

namespace arietta {

struct CodedStream;   // source.h

struct DeviceLayout {
	uint32_t channels = 0;
	ChannelLayout speakers{};
};

struct DeviceCaps {
	std::string id;                    // what selects it (for PipeWire: the node name, as for --target)
	std::string device_id;             // which device it leads to now, where the id does not say (ALSA's "default")
	std::string name;                  // for people
	bool hardware = false;             // a sound device, not a filter or a virtual output
	bool is_default = false;
	// PCM. `rates` holds the rates the device can actually be run at, lowest first: what the device
	// takes, and for a sound system only the rates it is allowed to switch to. Empty: not known.
	std::vector<uint32_t> rates;
	// Nothing is known because the device refused every format it was asked for (not because it
	// was in use): its report says what was asked and what it answered.
	bool refused_all = false;
	unsigned max_bits = 0;             // the widest integer sample it takes (16, 24 or 32); 0: not known
	std::vector<std::string> formats;  // the sample formats as the sound system names them
	uint32_t channels = 0;             // the most channels it takes
	// The arrangements of channels it offers: how many, and which loudspeaker each one is, in the
	// device's own order. A place the device gives no name is Unknown. Empty: nothing is known.
	std::vector<DeviceLayout> layouts;
	// DSD made into PCM goes out at this rate at the most, where that is less than what it takes (a player
	// on the network, of which nobody knows beforehand what it can play); 0: whatever `rates` allow.
	uint32_t most_from_dsd = 0;
	// Native DSD: the DSD rates it takes (2822400 = DSD64, ...), lowest first. Empty: none.
	std::vector<uint32_t> dsd_rates;
	// Why it takes no more channels than it does, where that is not for want of loudspeakers
	// (a receiver with six of them whose network player takes two): words for the listener.
	std::string channels_why;
	// The output lowers DSD itself, with the device's own volume control (AlsaOutput::
	// set_card_volume_for_dsd): DSD may go out as DSD while Arietta's volume is down.
	bool dsd_volume = false;
	// Coded audio that a receiver behind this output decodes itself and can be handed as the file
	// has it (bitstream.h): what the receiver says it takes. Empty: nothing of the kind, or
	// nothing that would mark such a stream as data and not sound.
	std::vector<StreamTaken> streams;
	// Whether a stream in this format can be handed over.
	bool takes_stream(const AudioFormat& coded) const;
	// Whether a stream of the coding would be handed over (at 48 kHz, or the receiver's first rate for it).
	bool takes_coding(Coding coding) const;
	// The coding in which a coded stream goes to this output, if at all: its own, or for DTS-HD
	// the DTS it holds (its core), where the receiver decodes DTS and not DTS-HD or the output
	// cannot carry DTS-HD's eight channels. `playing`: the coded stream the output has open
	// (a track of the same coding and rates joins it, whatever the output says now), or null.
	Coding hand_over_as(const CodedStream& coded, const AudioFormat* playing) const;
	// What the lists above do not say: a device may take 16 bits at 44.1 and 48 kHz and 24 bits at
	// 96 kHz only, or six channels at 48 kHz only (a USB device with several settings). Each time a
	// stream was refused for that: the audio that did not go, by the fewest bits a sample must have
	// to carry it (least_bits). What does not go in few bits does not go in more either.
	struct Refusal {
		unsigned bits;
		uint32_t channels, rate;
	};
	std::vector<Refusal> refusals;
	bool refuses(unsigned bits, uint32_t channels, uint32_t rate) const;
	// These abilities as far as they go with audio of so many bits and channels: the rates left for
	// it; where none is, those left for fewer bits, and no more than those bits.
	DeviceCaps for_audio(unsigned bits, uint32_t channels) const;
	// The rates the device itself takes, also those a sound system may not switch it to (for the direct
	// way to the same device: direct_way). Empty: not known apart from `rates`.
	std::vector<uint32_t> own_rates;
	// It is not the first two outputs of its card, where the direct way puts two channels.
	bool further_part = false;
	// Which of a sound card's outputs it is, where that needs saying, in words for the listener.
	// A card with four outputs that the sound system offers as two outputs of two channels each:
	// "outputs 1 and 2 of 4". The same card taken whole and directly: "4 line outputs: two
	// channels play on outputs 1 and 2". Empty for an ordinary device.
	std::string part;
};

// Whether a device that is played to directly gets this audio exactly as the file has it, as far as is
// known of the device: its rate, its bits, a place for each channel, and for DSD its rate as DSD. Never
// for what is decoded to floating samples (MP3, AAC, Opus), which has none of its own to keep.
bool takes_as_it_is(const DeviceCaps& device, const AudioFormat& audio);

// The fewest bits (16, 24 or 32) a device's samples must have to carry this PCM; `float_to_16`:
// floating samples may go out in 16 (Output::set_float_bits).
unsigned least_bits(const AudioFormat& pcm, bool float_to_16);

// The best rate on a device for audio at `source_rate`; 0 if `rates` is empty.
uint32_t best_rate(uint32_t source_rate, const std::vector<uint32_t>& rates);
// Which rate upsampling goes to (Player::set_upsample_to), among the rates the device has. As
// it is made: the highest that is the source's own times two, four, eight or sixteen (so that
// every sample of the file stays one of those that go out, in time if not in value).
struct UpsampleTo {
	// At most so many times the source's rate (2, 4, 8 or 16; 0: sixteen), and at most
	// `highest_hz` (0: no such limit). "2 times": 44.1 kHz to 88.2, 48 to 96.
	unsigned times = 0;
	uint32_t highest_hz = 0;
	// Also to rates that are no power of two times the source's (44.1 kHz to 192 kHz, by a ratio
	// of 640/147): the highest of all that are higher, within the limits above.
	bool any_rate = false;
	// One rate for everything, whatever the source's and whatever the above: where the device has
	// it and it is higher than the source's (upsampling never lowers a rate); 0: none.
	uint32_t exactly_hz = 0;
	bool operator==(const UpsampleTo&) const = default;
	bool usual() const { return *this == UpsampleTo{}; }
};
// For upsampling: the rate the device has that `to` asks for audio at `source_rate`; 0 if it has
// none (the audio then goes out at its own rate, or as the plan says).
uint32_t upsample_target(uint32_t source_rate, const std::vector<uint32_t>& rates, const UpsampleTo& to = {});
// `to` from the command line's words: "highest", "2x" to "16x", a rate ("192000", "192k") for
// at most that rate, either with ",any" for rates of the other family too, or "=RATE" for exactly
// that rate. False where it is none of those.
bool parse_upsample_to(const std::string& text, UpsampleTo& to);
// The same words for `to` ("highest", "4x", "192k", "176.4k,any", "=192k"), for keeping it: what
// parse_upsample_to() reads back as `to` (a limit by times and by a rate at once has no words: the
// times are kept).
std::string upsample_to_text(const UpsampleTo& to);

struct PlaybackPlan {
	bool native_dsd = false;           // DSD: the device takes this DSD rate
	uint32_t dsd_pcm_rate = 0;         // DSD converted to PCM: the rate to convert to (0: the converter's choice)
	uint32_t rate = 0;                 // the PCM rate that goes out (0: the source's, or the converter's)
	unsigned bits = 0;                 // reduce to this many bits with dither (0: no reduction)
};

// How to play `source` on a device. With nothing known about the device, the plan changes nothing.
PlaybackPlan plan_playback(const AudioFormat& source, const DeviceCaps& caps);

// Where the channels of the audio go on a device. No sample is changed by any of this: channels
// are put in the device's order, given the device's name for a loudspeaker, or set beside
// channels that stay silent. Mixing channels together is not done here.
struct LayoutPlan {
	enum class How {
		Unknown,     // the device says nothing about its channels: send the audio as it is
		AsIs,        // the device has this very arrangement, in this order
		Arranged,    // the same loudspeakers under the device's names or in the device's order
		Placed,      // the device has more channels: ours go where they belong, the rest stay silent
		MonoOnBoth,  // one channel, and the device has left and right but no single middle: on both
		NoFit,       // the device lacks a loudspeaker the audio has (5.1 on a stereo device)
	} how = How::Unknown;
	uint32_t channels = 0;                       // what goes to the device
	ChannelLayout layout{};                      // and which loudspeaker each of those channels is
	std::array<int8_t, kMaxChannels> source{};   // per channel going out: the channel of the audio, or -1 for silence
	bool moves = false;                          // the channels have to be put elsewhere (not only named differently)
};
LayoutPlan fit_layout(const AudioFormat& audio, const DeviceCaps& caps);

// For audio the device has no loudspeakers for (fit_layout says NoFit): the arrangement to mix it
// down to. That is the one with the most channels among those the device names throughout; for a
// card of which only a left and a right are known among more outputs, plain stereo, which
// fit_layout then puts on those two; channels is 0 if there is nothing to mix to (a device that
// gives its channels no names at all).
DeviceLayout downmix_target(const AudioFormat& audio, const DeviceCaps& caps);

}  // namespace arietta
