// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Converts PCM to DSD, for listeners who want their DAC to get DSD whatever the file is (many
// DACs treat DSD more simply than PCM, and some sound best that way), and so that what an
// equaliser or crossfeed did to DSD can leave as DSD again.
//
// The steps:
//   1. The PCM is brought up to the DSD rate (64, 128 or 256 times 44.1 kHz) in stages: first
//      with the resampler (resampler.h) to the lowest rate the DSD rate is a power of two times
//      of, which is where the sharp filter is needed (it decides what the result sounds like:
//      flat to 90.7 % of the PCM's half rate, nothing left from that half rate on); then
//      doubled again and again, each time with a short filter that only has to remove the
//      copy of the music the doubling leaves far above it.
//   2. The level: PCM full scale becomes half of what one bit can carry, which is the
//      reference level of DSD (a disc's "0 dB"). So PCM played as DSD is as loud as the same
//      music from a disc, and 6 dB below "every bit up".
//   3. A soft ceiling at 0.70 (2.9 dB above PCM full scale; the rule for discs allows 3.1):
//      peaks between the samples of a loud master pass untouched up to 1.9 dB above full
//      scale and are rounded off beyond. The modulator needs it: see dsd_modulator.h.
//   4. One modulator per channel makes the bits: at DSD64 and DSD128 the one that looks ahead
//      (dsd_modulator.h; order 8, its noise raised by up to 1.4 above a band of 20 kHz at DSD64
//      and 35 kHz at DSD128) where this computer keeps up with it, else the plain one of order 7
//      (1.3; 20, 30 and from DSD256 on 50 kHz).
//
// Timing: the output is aligned with the input, like the other converters: the filters'
// delays are taken out at the start and finish() delivers the rest.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/dsd_modulator.h"
#include "engine/resampler.h"

namespace arietta {

class PcmToDsd {
public:
	// Whether the modulator looks ahead: where this computer keeps up with it (it is measured once,
	// and wanted at no more than half a core for each thread the channels share; not from DSD256
	// on), always, or never.
	enum class LookAhead { WhereItKeepsUp, Always, Never };
	struct Options {
		LookAhead look_ahead = LookAhead::WhereItKeepsUp;
		unsigned order = 7;           // of the plain modulator (5: its noise rises more gently above the band)
		double peak_gain = 1.3;       // of the plain modulator; see dsd_modulator.h
		double band_hz = 0;           // the band kept free of noise; 0: 20 kHz for DSD64, 30 kHz for DSD128 (35 looking ahead), 50 kHz above
		double level = 0.5;           // what PCM full scale becomes
		ResampleFilter filter = ResampleFilter::Sharp;   // the first stage's filter (see resampler.h)
	};
	static constexpr double kKnee = 0.62, kCeiling = 0.70;
	static constexpr double kLookAheadGain = 1.4;         // the rule of the modulator that looks ahead (order 8)

	PcmToDsd(unsigned channels, uint32_t pcm_rate, uint32_t dsd_rate, const Options& options);
	PcmToDsd(unsigned channels, uint32_t pcm_rate, uint32_t dsd_rate) : PcmToDsd(channels, pcm_rate, dsd_rate, Options{}) {}

	// False if the rates do not go together (the DSD rate must be 64, 128, 256 or 512 times
	// 44.1 kHz, the PCM rate at most a quarter of it).
	bool valid() const { return valid_; }
	unsigned channels() const { return channels_; }
	uint32_t pcm_rate() const { return pcm_rate_; }
	uint32_t dsd_rate() const { return dsd_rate_; }
	const ModulatorDesign& design() const { return design_; }
	double pass_hz() const { return pass_hz_; }       // the PCM is kept flat up to here
	bool minimum_phase() const { return first_ && first_->minimum_phase(); }
	bool intermediate_phase() const { return first_ && first_->intermediate_phase(); }
	double band_hz() const { return design_.band_hz; }
	bool looks_ahead() const { return looks_ahead_; }
	// What the modulator that looks ahead takes for a sample on this computer, in nanoseconds
	// (measured the first time it is asked), and whether that keeps up at a rate for so many channels.
	static double look_ahead_ns();
	static bool look_ahead_keeps_up(uint32_t dsd_rate, unsigned channels);

	// Interleaved frames in (1.0 = full scale); DSD is appended to `out`: a byte per channel
	// for every eight samples, channels interleaved, the first bit of a byte in its highest place.
	void process(const double* in, size_t frames, std::vector<uint8_t>& out);
	// End of the stream: what is still inside (as if silence followed), so that N seconds in
	// are N seconds out, up to the last whole byte.
	void finish(std::vector<uint8_t>& out);
	void reset();
	// Bytes per channel still to come for what was put in.
	size_t held() const;

	// Samples that were above the knee of the ceiling and were rounded off, and samples at
	// which a modulator had to hold its error back, since the converter was made.
	uint64_t rounded_off() const;
	uint64_t overloads() const;

private:
	// Doubles the rate of one channel with a short low-pass.
	class Doubler {
	public:
		Doubler(double out_rate, double pass_hz, double stop_hz);
		void process(const std::vector<double>& in, std::vector<double>& out);     // appends twice as many
		void finish(std::vector<double>& out);                                     // what the filter still owes
		void reset();

	private:
		void feed(const double* in, size_t count, std::vector<double>& out);
		std::vector<double> even_, odd_;          // the filter's points for the two samples made from each one, last first
		std::vector<double> past_;                // the last samples taken in, the newest last
		size_t reach_ = 0;                        // how many of them a sample made needs
		size_t skip_ = 0, delay_ = 0;
		uint64_t taken_ = 0, given_ = 0;
	};
	// Everything one channel needs from the first doubling to its bits. The channels do not
	// touch each other's, so each can be worked on by a thread of its own.
	struct Lane {
		std::vector<Doubler> doublers;
		DsdModulator modulator;
		std::vector<double> ready;                // samples at the DSD rate not yet made into bits
		std::vector<double> a, b;
		std::vector<uint8_t> bytes;               // the bits made in this round
		uint64_t rounded = 0;
		uint64_t fed = 0;                         // samples handed to the modulator since the start
		Lane(const ModulatorDesign& design, bool look_ahead) : modulator(design, look_ahead) {}
	};
	class Workers;
	void work(const std::vector<double>& base, bool to_the_end, uint64_t whole, std::vector<uint8_t>& out);
	void lane_work(unsigned channel, const std::vector<double>& base, bool to_the_end, uint64_t whole);

	bool valid_ = false, looks_ahead_ = false;
	unsigned channels_ = 0;
	uint32_t pcm_rate_ = 0, dsd_rate_ = 0;
	double level_ = 0.5, pass_hz_ = 0;
	ModulatorDesign design_;
	std::unique_ptr<Resampler> first_;
	std::vector<Lane> lanes_;
	std::shared_ptr<Workers> workers_;                    // null for one channel
	std::vector<double> scaled_, based_;
	uint64_t taken_ = 0, given_bytes_ = 0;
};

}  // namespace arietta
