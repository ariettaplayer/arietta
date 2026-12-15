// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How loud a piece of music is, measured the way broadcasters agreed on (ITU-R BS.1770, EBU R 128):
// the signal is filtered to weigh frequencies roughly as the ear does, its power is averaged over
// blocks of 0.4 s, and blocks that are silence or far quieter than the rest do not count (the
// "gate"), so that a quiet passage or a pause does not make a loud piece measure soft. The result
// is in LUFS: 0 is the loudest a digital signal can be, music lies between about -5 and -25.
//
// Players use it to play everything equally loud ("ReplayGain"): a piece that measures -9 LUFS is
// turned down by 9 dB to reach the customary -18. The highest sample is measured too, between the
// samples as well ("true peak", by making four samples of each), since that says how far a piece
// can be turned up before it clips.
//
// An album is measured as one piece: the blocks of all its tracks go through the gate together.
// That is why a measurement keeps its blocks (ten numbers per second of music).
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/source.h"

namespace arietta {

// What -18 LUFS is to ReplayGain: the loudness everything is brought to unless told otherwise.
constexpr double kReferenceLufs = -18.0;
// The meter's version, kept with each measurement in the library (tracks.measured_by): what an older
// one measured is measured again. 1: true peaks looked for wherever a crest may fall (2026-12-11).
// Raise it when the meter comes to other numbers for the same music.
constexpr int kLoudnessMeter = 1;
// "No loudness": nothing was above the gate (silence, or less than 0.4 s of audio).
constexpr double kSilentLufs = -200.0;

class LoudnessMeter {
public:
	// `speakers`: which loudspeaker each channel is for; the surround channels count 1.5 dB more
	// and the bass effects channel not at all, as the standard has it. Channels without a name
	// count like front channels. The one channel of a mono file counts twice: it is heard from
	// two loudspeakers, as loud as the same music in a stereo file.
	LoudnessMeter(uint32_t rate, const std::vector<Channel>& speakers);

	// Interleaved samples, 1.0 = full scale.
	void add(const float* samples, size_t frames);

	double integrated() const;                     // LUFS, or kSilentLufs
	double sample_peak() const { return sample_peak_; }
	double true_peak() const;                      // also between the last samples, as if silence followed
	// The weighted power of every block of 0.4 s (one begins every 0.1 s), for measuring several
	// pieces as one.
	const std::vector<float>& blocks() const { return blocks_; }

	// The loudness of pieces measured apart, taken together (an album from its tracks).
	static double integrated(const std::vector<const std::vector<float>*>& pieces);

private:
	struct Biquad {
		double b0, b1, b2, a1, a2;
	};
	unsigned channels_;
	std::vector<double> weight_;                   // per channel
	Biquad shelf_, highpass_;
	std::vector<double> state_;                    // per channel: two values for each of the two filters
	size_t step_frames_;                           // 0.1 s
	size_t in_step_ = 0;
	double step_power_ = 0;                        // weighted, summed over the channels, of the 0.1 s being filled
	double last_steps_[3] = {0, 0, 0};             // the three steps before it
	size_t steps_ = 0;
	std::vector<float> blocks_;
	double sample_peak_ = 0, true_peak_ = 0;
	std::vector<float> history_;                   // per channel: the last samples, for the values in between
	size_t history_at_ = 0;
	std::vector<float> last_place_;                // per channel: the value at the last place worked out, or NaN
};

// A whole track, measured.
struct LoudnessResult {
	bool ok = false;
	std::string problem;               // why not, if not
	double lufs = kSilentLufs;
	double sample_peak = 0, true_peak = 0;         // 1.0 = full scale
	double seconds = 0;                // how much audio was measured
	std::vector<float> blocks;         // see LoudnessMeter::blocks()
};

// Decodes a track from its first sample to its last and measures it. DSD is measured as the PCM
// Arietta converts it to. `cancelled` is asked now and then; if it says yes, the result is not ok.
LoudnessResult measure_loudness(const TrackRef& ref, const std::function<bool()>& cancelled = {});

// The filter coefficients for a sample rate, for tests against the numbers of the standard:
// {b0, b1, b2, a1, a2} of the shelving filter, then of the high-pass.
std::vector<double> k_weighting_coefficients(uint32_t rate);

}  // namespace arietta
