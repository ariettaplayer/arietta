// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Changes the sample rate of PCM, for devices and sound systems that cannot run at a file's rate.
//
// The method is the textbook one, done without shortcuts: the input is (in thought) raised to a rate
// that is a common multiple of both rates, low-pass filtered there, and every M-th sample is kept.
// Only the samples that are kept are computed (a polyphase filter): for each output sample one set of
// coefficients out of L, applied to the last input samples. The filter is a linear-phase
// Kaiser-windowed sinc, computed when the resampler is created, in double precision.
//
// What decides the quality is the filter: by default it is flat up to 90.7 % of the lower of the two
// Nyquist frequencies (20 kHz for 44.1 kHz) and designed to be 220 dB down from that Nyquist frequency
// on (218 dB at the least at every place the tests look).
// So nothing folds back into the band when the rate goes down, and no images of the music appear
// above it when the rate goes up.
//
// Timing: the output is aligned with the input. The filter delay is removed at the start and the tail
// is delivered by finish(), so N seconds in give N seconds out, and consecutive tracks can be fed as
// one stream.
#include <cstddef>
#include <cstdint>
#include <string>
#include <memory>
#include <vector>

namespace arietta {

// The filter with the same response in level as a symmetric (linear-phase) one, and all of its
// ringing behind a sound instead of half before and half behind it ("minimum phase"). The
// price: the frequencies near the band's edge come a little later than the rest.
//
// How: the logarithm of the level response is taken back to time (its "cepstrum"), the half
// of it that lies before time zero is folded onto the half behind, and the way forward again
// gives a response that has that level and begins at time zero. The result has as many
// points as `symmetric`.
std::vector<double> minimum_phase(const std::vector<double>& symmetric);
// Halfway between the two ("intermediate phase"): the same level response, with a phase that is
// the mean of the symmetric filter's and the minimum-phase one's at every frequency. What rings
// before a sound is 1/130 to 1/400 of the symmetric filter's (in energy), what rings behind it a
// third of the minimum-phase one's (Resampler.TheFilterHalfwayBetween), and the frequencies near
// the band's edge are less late than with the minimum-phase one. Built with room in front, and
// cut where what is left before and after it is below 1e-19 of its energy, so it may have more
// points than `symmetric` (some 40 % more: its quiet ringing before reaches further).
std::vector<double> intermediate_phase(const std::vector<double>& symmetric);

// The filters a listener can choose between. They differ in two things. How steeply the filter
// ends: "sharp" keeps everything up to 20 kHz (for 44.1 kHz audio) and nothing above 22.05, and
// rings for a couple of milliseconds at that edge; "gentle" lets go from 16 kHz on and is only
// done at 28 kHz, so it is a sixth as long and rings as much less, at the price of the top of
// the band (0.6 dB down at 20 kHz) and, when the rate goes up, of a faint copy of the music's
// top between 22 and 28 kHz. And where the ringing is: half before a sound and half behind it
// (linear phase, which keeps all frequencies in step), all behind it (minimum phase), or most of
// it behind ("sharp-intermediate": see intermediate_phase()).
// "apodizing" ends earlier than the band does, with all of its ringing behind a sound: flat to
// 0.86 of the lower half rate and gone from 0.91 (19.0 and 20.1 kHz for 44.1 kHz audio), so that
// what a recording's own filter left ringing at the band's edge (most of them end at 0.907 to 1.0)
// is gone with it, and none rings before a sound. The price is the top of the band, 19 to 22 kHz.
// (The numbers are the app's: new kinds go at the end.)
enum class ResampleFilter { Sharp, SharpMinimum, Gentle, GentleMinimum, SharpIntermediate, Apodizing };
const char* resample_filter_name(ResampleFilter filter);          // "sharp", "sharp-minimum", "gentle", "gentle-minimum", "sharp-intermediate", "apodizing"
bool parse_resample_filter(const std::string& name, ResampleFilter& filter);

class Resampler {
public:
	struct Options {
		double pass = 0.907;     // flat up to this fraction of the lower Nyquist frequency
		double stop = 1.0;       // gone from this fraction on (above 1 only when the rate goes up: see ResampleFilter)
		double stop_db = 220;    // how far "gone" is (150 until 2026-12-12, 180 until 2026-12-15)
		bool minimum_phase = false;   // all ringing behind a sound (see minimum_phase())
		bool intermediate_phase = false;   // most of it behind (see intermediate_phase(); not with minimum_phase)
	};

	Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate, const Options& options);
	Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate) : Resampler(channels, in_rate, out_rate, Options{}) {}
	// What a filter of the listener's choice is in numbers. When the rate goes down nothing may
	// be left above the new half rate (it would fold back), so "gentle" ends there too.
	static Options options_for(ResampleFilter filter, bool rate_goes_up);
	bool minimum_phase() const { return minimum_; }
	bool intermediate_phase() const { return intermediate_; }
	// A ratio whose one table would be too large (a rate with a large prime factor: 22254 Hz to
	// 192 kHz is 32,000 rows), or whose filter with its ringing behind a sound would be designed
	// through a transform too large, is made in two steps: up by a whole number k with the filter
	// asked for, which alone decides what is kept, then from the rate times k to the rate asked for
	// with a filter that is flat wherever the first left anything (linear phase: for what is there
	// a pure delay, taken out) and takes out the copies of it, a dozen taps a row. As exact.
	unsigned steps() const { return first_ ? 2 : 1; }
	// How many filters this process has designed (for tests: one designed is used again).
	static uint64_t designs();

	// False if the rates cannot be handled (zero, or a ratio that would need an absurdly large table).
	bool valid() const { return valid_; }
	unsigned channels() const { return channels_; }
	uint32_t in_rate() const { return in_rate_; }
	uint32_t out_rate() const { return out_rate_; }
	double pass_hz() const { return pass_hz_; }
	double stop_hz() const { return stop_hz_; }

	// Interleaved frames in; interleaved float frames are appended to `out`.
	void process(const double* in, size_t frames, std::vector<float>& out);
	// The same with nothing rounded away, for what is not on its way to a device (a filter's own points).
	void process(const double* in, size_t frames, std::vector<double>& out);
	// End of the stream: appends what is still inside the filter (as if silence followed). The total
	// number of frames delivered is then the number taken in times the ratio, rounded up.
	void finish(std::vector<float>& out);
	void finish(std::vector<double>& out);
	// Forget all history, e.g. after a seek.
	void reset();

	// Output frames still to come for the input taken in so far (what finish() would deliver).
	size_t held() const {
		const uint64_t due = (taken_ * up_ + down_ - 1) / down_;
		return due > made_ ? (size_t)(due - made_) : 0;
	}

	// Output samples (all channels) beyond +-1.0 since the start or the last reset(). Music mastered
	// close to full scale has peaks between its samples that a new sample grid can land on.
	uint64_t over_full_scale() const { return second_ ? second_->over_full_scale() : over_full_scale_; }

	// For tests and for the curious.
	uint32_t up() const { return up_; }                    // L
	uint32_t down() const { return down_; }                // M
	size_t taps_per_phase() const { return per_phase_; }   // in two steps: how far it reaches, in input samples
	const std::vector<double>& prototype() const { return first_ ? first_->prototype_ : prototype_; }   // the filter at in_rate * L, gain L (of the first step)
	// Gain in dB for a tone at `hz` (as a frequency at the raised rate, before any folding).
	double response_db(double hz) const;

private:
	// `content_hz`: the input has nothing above this (an earlier step took it out), so the filter
	// may reach to its first copy; such a step, and the first of two, is never made in two itself.
	Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate, const Options& options, double content_hz, bool alone, double removed_hz = 0.0);
	void in_two_steps(const Options& options);
	template <typename Sample> void produce(std::vector<Sample>& out, uint64_t until_output);
	template <typename Sample> void take(const double* in, size_t frames, std::vector<Sample>& out);
	template <typename Sample> void end(std::vector<Sample>& out);

	bool valid_ = false, minimum_ = false, intermediate_ = false;
	unsigned channels_ = 0;
	uint32_t in_rate_ = 0, out_rate_ = 0, up_ = 1, down_ = 1;
	double pass_hz_ = 0, stop_hz_ = 0;
	std::vector<double> prototype_;
	size_t per_phase_ = 0;                 // K: input samples used per output sample
	uint64_t delay_ = 0;                   // filter delay in samples at the raised rate
	std::vector<double> phases_;           // L rows of K coefficients, oldest input sample first

	// Per channel: input samples not used up yet. held_[c][0] is input sample number first_held_.
	std::vector<std::vector<double>> held_;
	int64_t first_held_ = 0;
	uint64_t taken_ = 0;                   // input frames taken in so far
	uint64_t made_ = 0;                    // output frames delivered so far
	uint64_t over_full_scale_ = 0;

	std::unique_ptr<Resampler> first_, second_;   // in two steps (see steps())
	std::vector<double> between_;
};

}  // namespace arietta
