// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A stage between the decoder and the output that changes the samples. There is none on the
// bit-perfect path. A processor lives as long as its output stream, across track changes, so that
// gapless albums stay gapless through it.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/downmix.h"
#include "engine/dsd_to_pcm.h"
#include "engine/phrase.h"

namespace arietta {

class Processor {
public:
	virtual ~Processor() = default;
	virtual const AudioFormat& input_format() const = 0;
	virtual const AudioFormat& output_format() const = 0;
	// For the signal path display, e.g. "DSD64 converted to 176.4 kHz PCM by Arietta": as facts with their English words.
	virtual Fact said() const = 0;
	std::string description() const { return said().words; }
	// What kind of stage it is, for a window that leads from a step of the way to the setting
	// behind it (never from the words): "dsd-to-pcm", "dither", "resample", "arrange",
	// "downmix", "level", "eq", "correction", "crossfeed", "to-dsd", "deemphasis", "speed".
	virtual const char* kind() const { return ""; }
	// The same as a list: one entry for each stage at work (a chain has several), and its kind
	// at the same place in `kinds`.
	virtual void describe(std::vector<Fact>& stages, std::vector<std::string>& kinds) const {
		if (Fact what = said(); !what.empty()) {
			stages.push_back(std::move(what));
			kinds.push_back(kind());
		}
	}
	// Audio in the input format goes in, audio in the output format is appended to `out`.
	virtual void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) = 0;
	// End of the stream: append what is still inside. The processor is fresh again afterwards.
	virtual void finish(std::vector<uint8_t>& out) = 0;
	// Forget all history (after a seek or a skip).
	virtual void reset() = 0;
	// Something worth telling the listener when a track ends, or empty.
	virtual std::string report() { return {}; }
	// How many frames of its output are still to come for the audio put in so far (a filter can
	// give out a sample only when it has seen what follows it).
	virtual size_t held_frames() const { return 0; }
	// How much longer what comes out lasts than what went in, beyond any change of the rate: 1
	// for every stage but one that changes the speed (2 for half the speed).
	virtual double time_ratio() const { return 1.0; }
	// Whether a dither of this stage moves its hiss where the ear hears least (dither.h): the
	// listener's noise shaping at work.
	virtual bool shapes() const { return false; }
	// A chain can pass F64 between compatible stages. The player also asks the
	// last stage to keep doubles when the output can round to the device format.
	virtual bool can_hand_on_doubles() const { return false; }
	virtual void hand_on_doubles() {}
	virtual bool can_take_doubles() const { return false; }
	virtual void take_doubles() {}
	// The level for the audio that is put in from now on, as a factor (see make_leveller). `after`:
	// so many frames of what this stage takes in next still belong to the audio from before.
	// `glide`: go there over a few milliseconds instead of at once (music runs across the change).
	// A stage that does nothing with it passes it on.
	virtual void set_level(double /*factor*/, bool /*glide*/, size_t /*after*/ = 0) {}
};

// DSD to PCM with Arietta's own filter (see dsd_to_pcm.h), at `out_rate` (the DSD rate divided by 16,
// 32, 64, ...) or, for 0, at the converter's usual rate. Null if the format cannot be converted.
std::unique_ptr<Processor> make_dsd_to_pcm(const AudioFormat& dsd, uint32_t out_rate = 0, const DsdConversion& choice = {});

// PCM to another sample rate with Arietta's own filter (see resampler.h); the output is float.
// Null if the rates cannot be handled.
std::unique_ptr<Processor> make_resampler(const AudioFormat& pcm, uint32_t out_rate);
// The same with one of the filters a listener can choose between (see resampler.h).
enum class ResampleFilter;
std::unique_ptr<Processor> make_resampler(const AudioFormat& pcm, uint32_t out_rate, ResampleFilter filter);

// PCM reduced to `bits` bits with dither (see dither.h): 16-bit samples out for up to 16 bits, 32-bit
// samples (the bits at the top) above that. Null if there is nothing to reduce.
std::unique_ptr<Processor> make_bit_reducer(const AudioFormat& pcm, unsigned bits);
// The same where whole numbers are a must (the converter's lossless kinds): float becomes `bits`-bit
// samples with dither even where it carries no more than that. Null for whole numbers with no more bits.
std::unique_ptr<Processor> make_whole_numbers(const AudioFormat& pcm, unsigned bits);
// The bits a PCM format really carries: 16, the format's own count, or 24 for float.
unsigned significant_bits(const AudioFormat& pcm);

// Puts the channels where a device has them (see fit_layout in device_caps.h): its order, silent
// channels beside ours, one channel on both loudspeakers. Works on PCM and on DSD, and changes no
// sample. Null if the plan moves nothing.
struct LayoutPlan;
std::unique_ptr<Processor> make_arranger(const AudioFormat& in, const LayoutPlan& plan);

// Mixes the channels down to an arrangement with fewer loudspeakers (see downmix.h); the output is
// float. Null if the arrangements have unnamed channels.
struct DeviceLayout;
// Undoes pre-emphasis (deemphasis.h): float out, the same rate and channels. Null below 32 kHz.
std::unique_ptr<Processor> make_deemphasis(const AudioFormat& pcm);
std::unique_ptr<Processor> make_downmixer(const AudioFormat& pcm, const DeviceLayout& target, const MixLevels& levels = {});

// Plays PCM at a level set per track with set_level() (see level.h); the output is float. It
// describes nothing by itself: what it does differs from track to track, and the player says it.
// In the list of stages it leaves this word where it stands, for the player to put its own in.
std::unique_ptr<Processor> make_leveller(const AudioFormat& pcm);
// The listener's volume where the output cannot apply it (DSD made anew, Player::set_dsd_stays):
// float out, the samples times `gain` (changed while it plays; a glide of 5 ms to each new value)
// and times `fixed` (DSD made into PCM brought back to its own level before the modulator).
std::unique_ptr<Processor> make_live_gain(const AudioFormat& pcm, std::shared_ptr<std::atomic<double>> gain, double fixed = 1.0);
inline constexpr const char* kLevelStage = "(the level)";

// PCM through an equaliser (see eq.h); the output is float. Null for a profile without filters.
struct EqProfile;
std::unique_ptr<Processor> make_equaliser(const AudioFormat& pcm, std::shared_ptr<const EqProfile> profile);

// PCM through a correction filter (see correction.h); the output is float. Null if the
// correction has no filter for audio with this many channels.
class Correction;
std::unique_ptr<Processor> make_corrector(const AudioFormat& pcm, std::shared_ptr<const Correction> correction);

// Two-channel PCM with crossfeed for headphones (see crossfeed.h); the output is float. Null for
// a setting that is off and for audio that is not left and right.
struct CrossfeedSetting;
std::unique_ptr<Processor> make_crossfeed(const AudioFormat& pcm, const CrossfeedSetting& setting);
bool crossfeed_suits(const AudioFormat& audio);
std::unique_ptr<Processor> make_mono(const AudioFormat& pcm);

// PCM made into DSD at `dsd_rate` (2822400 for DSD64, twice, four and eight times that for
// DSD128, DSD256 and DSD512) with the modulator that looks ahead where this computer keeps up
// with it (`order` 0), or the plain one of order 5 or 7 (see pcm_to_dsd.h). Null if the rates do
// not go together.
std::unique_ptr<Processor> make_pcm_to_dsd(const AudioFormat& pcm, uint32_t dsd_rate, unsigned order = 0);
std::unique_ptr<Processor> make_pcm_to_dsd(const AudioFormat& pcm, uint32_t dsd_rate, unsigned order, ResampleFilter filter);

// PCM at another speed or pitch (see speed.h); the output is float, at the same rate. Null for a
// setting that is off, and in a build without Rubber Band.
struct SpeedSetting;
std::unique_ptr<Processor> make_speed(const AudioFormat& pcm, const SpeedSetting& setting);

// Interleaved PCM in any of our formats as doubles (full scale = 1.0). Returns the number of samples.
size_t pcm_to_doubles(const AudioFormat& f, const uint8_t* in, size_t bytes, std::vector<double>& out);

// `first`, then `second` on what it puts out. Either may be null; the other one is then returned.
// Where `first` can hand on doubles and `second` take them, it is so between them.
std::unique_ptr<Processor> make_chain(std::unique_ptr<Processor> first, std::unique_ptr<Processor> second);

}  // namespace arietta
