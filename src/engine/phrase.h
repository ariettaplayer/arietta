// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What is said of the way from the file to the device, as facts beside the words: which thing is said, with its
// numbers and names. The engine's own words are English (in_english, one place for all of them): the path line of the
// command line, the logs and the reports. A window makes its words from the same facts in its own language
// (src/app/path_words.h), and takes the English where it has none, so nothing is ever taken out of a sentence again.
//
// A new thing to say: a name here (at the end of the list, since an endpoint sends the numbers of these names to an
// Arietta that may be older or newer), its English in phrase.cpp, its words in path_words.cpp with their translations,
// and an example in tests/phrases.h. The compiler warns where one of the two switches lacks it; PathWords.* in
// the tests go through all of them in every language.
#include <cstdint>
#include <string>
#include <vector>

namespace arietta {

enum class Phrase : uint16_t {
	Words = 0,            // only its words: nothing a window could say in another language

	// What Arietta does to the samples, stage by stage. Rates and frequencies are in Hz, levels in dB; a flag is 0 or 1.
	DsdByFfmpeg,          //
	DsdToPcm,             // DSD's multiple (64), the PCM's rate, flat to, nothing above; 6 dB up
	Dithered,             // bits before (0: float audio), after; noise-shaped
	Resampled,            // from, to, flat to, nothing above; ringing before a sound: 0 as much as behind it, 1 little, 2 none
	MonoOnBoth,           //
	Placed,               // [layout]; the device's channels
	DeviceOrder,          //
	MixedDown,            // [from, to]; the bass channel: 0 none, 1 left out, 2 mixed in; the centre's level named, that level;
	                      // the surrounds' level: 0 as usual, 1 named, 2 left out, that level; lowered by
	Equalised,            // [the profile, "" for none]; filters, lowered by (0: not)
	Corrected,            // [the filter, ""]; points, made for, the rate here, nothing above (0: not so), lowered above (0), lowered by (0)
	MadeMono,             //
	Crossfed,             // ["light", "medium", "strong" or ""]; Hz, dB, lowered by
	MadeIntoDsd,          // the PCM's rate, DSD's multiple, flat to, ringing as above, the modulator's order, it looks ahead, its band
	VolumeBeforeDsd,      // dB
	SilentBeforeDsd,      //
	Deemphasised,         //
	SpedUp,               // times its speed (1: as recorded), semitones (0: at its pitch)
	Crossfaded,           // seconds
	Levelled,             // dB, by the album's loudness, less than wanted, what was wanted
	RoomForPeaks,         // dB, by the album's peaks, at its own rate (a lossy file's own peaks)

	// Why a track is at its own level though "everything equally loud" is on.
	NotMeasuredDisc,      //
	LoudnessNotKnown,     //
	DsdAsDsd,             //

	// What reaches which device ("" where that is not known yet).
	NoSound,              //
	NativeDsd,            // [device, the device's layout of the bits or ""]
	Dop,                  // [device]; the carrier's rate
	CodedStream,          // [device, "Dolby Digital Plus", "Atmos" or ""]; checked to the device
	BitPerfect,           // [device, its format or ""]; rate
	Unprocessed,          // the same, for audio decoded from a lossy file
	PcmTo,                // [device]; rate: something changes it, or is not known

	// What changes the samples from there on.
	OverBluetooth,        //
	NoSoundDevice,        // [device]
	EncodedByAlsa,        // ["Dolby Digital"]
	NotOpenForDsd,        //
	OtherOutputsDsd,      // [device]: DSD over PCM is allowed for another
	GoesAlsoTo,           // [devices]
	ChannelsCrossed,      //
	SystemResamples,      // from, to
	FollowsClock,         // [the other device]
	OpenForDsd,           //
	DriverResamples,      // the device's rate
	FewerBits,            // [the device's format]; bits it carries, of how many
	ToMoreChannels,       // ours, the device's
	SystemMixesDown,      // ours, the device's
	OtherSpeakers,        // [our layout, the device's]
	FloatMixer,           //
	MutedHere,            //
	VolumeHere,           // the volume as a factor, bits it is dithered to (0: not), noise-shaped
	ReducedHere,          // bits, noise-shaped
	VolumeGliding,        //
	StreamMuted,          //
	StreamVolume,         // the lowest and the highest channel, as factors
	DeviceMuted,          //
	DeviceVolume,         // the same
	SystemAddsNoise,      //
	SystemFilters,        //
	SystemDithers,        // [its method]
	SharedWith,           // [programs]
	PassedOn,             // [device, then those given the same]

	// What could not be looked at (yet).
	WhichDevice,          //
	DeviceFormat,         //
	ChannelLinks,         // of all these channels, links there now
	SystemRate,           //
	WhoseClock,           //
	DeviceRate,           //
	StreamVolumeUnknown,  //
	DeviceVolumeUnknown,  //
	WindowsEffects,       // [device]
	WindowsLimiter,       //
	AlsaSoftVolume,       //
	AlsaPlugin,           // [its name]
	SoundServer,          // ["PulseAudio"]
	AlsaMixer,            //
	AsioToWindows,        // [driver]
	AsioToEngine,         // [driver]
	AsioKernelStreaming,  // [driver]
	AsioToJack,           // [driver]
	AsioMixer,            // [driver]

	// How the output reaches the device.
	Direct,               //
	AsioAlone,            //
	AsioThrough,          // [driver]
	WindowsExclusive,     //
	WindowsShared,        //

	// The device's own volume control, behind all of it.
	OwnControlMuted,      //
	OwnControl,           // the lowest and the highest channel in dB, set there by Arietta

	Count                 // how many there are
};

struct Fact {
	Phrase phrase = Phrase::Words;
	std::string words;                 // in English
	std::vector<double> numbers;
	std::vector<std::string> names;    // of devices, programs, profiles, formats: the same in every language

	Fact() = default;
	Fact(std::string only) : words(std::move(only)) {}
	Fact(const char* only) : words(only) {}
	bool empty() const { return words.empty(); }
	bool operator==(const Fact&) const = default;

	// 0, "" and false where it holds none (what an endpoint says is anybody's).
	double number(size_t i) const { return i < numbers.size() ? numbers[i] : 0.0; }
	unsigned whole(size_t i) const;
	bool flag(size_t i) const { return number(i) != 0.0; }
	const std::string& name(size_t i) const;
};

// With its English words made.
Fact fact(Phrase phrase, std::vector<double> numbers = {}, std::vector<std::string> names = {});
std::string in_english(const Fact& said);
// The words alone, one after the other.
std::string joined(const std::vector<Fact>& all, const char* separator);

// The way from Arietta to the device, in its parts.
struct WayFacts {
	Fact head;                         // what reaches which device; empty: the output says its way in words only
	std::vector<Fact> changes;         // what changes the samples
	std::vector<Fact> unknown;         // what could not be looked at (yet)
	Fact how;                          // how the output reaches the device; may be empty
	Fact then;                         // the device's own volume control where it lowers the level; may be empty
	std::string endpoint;              // the name of Arietta's own endpoint whose device it is; "" for this computer's
	bool told() const { return !head.empty() || !endpoint.empty(); }
	bool operator==(const WayFacts&) const = default;
};
// The line of the engine, from the same parts.
std::string in_english(const WayFacts& way);

}  // namespace arietta
