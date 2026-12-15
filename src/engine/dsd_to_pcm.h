// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Converts DSD to PCM, for outputs that cannot take DSD.
//
// DSD is a one-bit stream at a very high rate; its quantisation noise sits above the audio band and
// grows towards high frequencies. Converting means low-pass filtering and reducing the rate, and the
// filter decides the quality: what it lets through above the audio band ends up as ultrasonic noise in
// the PCM, and what it lets through around multiples of the new rate folds back into the audio band.
//
// The conversion runs in stages:
//   1. A FIR filter straight on the bits, producing one sample per DSD byte (rate / 8). It is evaluated
//      with lookup tables, one per byte of history.
//   2. Zero or more FIR stages that halve the rate, each only as sharp as it needs to be to keep
//      folded-back noise out of the band the last stage keeps.
//   3. A last halving stage that sets the response you hear: flat to `pass_hz`, nothing left from
//      `stop_hz` on.
// All filters are linear-phase Kaiser-windowed sincs, computed when the converter is created.
//
// Timing: the output is aligned with the input. The filter delay is removed at the start and the tail
// is delivered by finish(), so N seconds of DSD give N seconds of PCM.
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace arietta {

// Linear-phase low-pass with unity gain at 0 Hz: flat up to pass_hz, at least stop_db down from stop_hz.
// If length_multiple > 1 the number of taps is rounded up to a multiple of it.
std::vector<double> design_lowpass(double sample_rate, double pass_hz, double stop_hz, double stop_db,
                                   unsigned length_multiple = 1);
// The two halves of design_lowpass(), for callers that need a say in the length: the number of taps
// such a filter needs, and the filter with a given number of taps.
size_t lowpass_length(double sample_rate, double pass_hz, double stop_hz, double stop_db);
std::vector<double> design_lowpass_taps(double sample_rate, double pass_hz, double stop_hz, double stop_db, size_t taps);

// The listener's choice for converting DSD to PCM where it has to be (the output takes no DSD,
// or something works on PCM): the filter and the level.
enum class DsdFilter {
	Standard,   // flat to 22 kHz, nothing above 60 kHz: little ringing, some of DSD's noise above 22 kHz
	Steep,      // flat to 20 kHz, nothing above 24 kHz: next to none of DSD's own noise, rings longer
	Wide,       // flat to 40 kHz, nothing above 80 kHz: more of what is above 22 kHz, DSD's noise with it
};
struct DsdConversion {
	DsdFilter filter = DsdFilter::Standard;
	// 0 dB, or +6.02 dB: the SACD reference level at PCM full scale, as loud as PCM masters
	// usually are; discs go above that level, and such samples are cut off at the device.
	double gain_db = 0;
	bool usual() const { return filter == DsdFilter::Standard && gain_db == 0; }
	bool operator==(const DsdConversion&) const = default;
};
constexpr double kDsdReferenceGainDb = 6.0206;   // 20 log10(2)
// "standard", "steep", "wide"; and back (false for anything else).
const char* dsd_filter_name(DsdFilter filter);
bool dsd_filter_from(std::string_view name, DsdFilter& filter);

class DsdToPcm {
public:
	struct Options {
		// PCM rate. Must be the DSD rate divided by 16, 32, 64, ... 0 picks the highest such rate that
		// is not above 192 kHz (176.4 kHz for DSD64, DSD128, ...).
		uint32_t out_rate = 0;
		// At 0 dB a DSD signal at the SACD reference level (half of what one bit can carry) comes out
		// 6.02 dB below PCM full scale, and nothing in a DSD stream can clip. Discs do go above the
		// reference level (a real track measured here peaks 2.6 dB above it), so the +6.02 dB that
		// would make the reference level full scale clips on real music. Samples beyond full scale are
		// counted, see over_full_scale().
		double gain_db = 0.0;
		double pass_hz = 22000;   // flat up to here
		double stop_hz = 60000;   // gone from here on (lowered if the output rate requires it)
		double stop_db = 150;     // how far "gone" is

		// The options for a listener's choice, at an output rate (0: the converter's own choice).
		static Options of(const DsdConversion& choice, uint32_t out_rate = 0);
	};

	DsdToPcm(unsigned channels, uint32_t dsd_rate, const Options& options);

	bool valid() const { return valid_; }
	unsigned channels() const { return channels_; }
	uint32_t dsd_rate() const { return dsd_rate_; }
	uint32_t out_rate() const { return out_rate_; }
	double pass_hz() const { return pass_hz_; }
	double stop_hz() const { return stop_hz_; }

	// DSD in: one byte per channel in turn, most significant bit first; `bytes` a multiple of channels().
	// PCM out: interleaved float samples appended to `pcm`.
	void process(const uint8_t* dsd, size_t bytes, std::vector<float>& pcm);
	// End of the stream: appends what is still inside the filters (as if DSD silence followed).
	void finish(std::vector<float>& pcm);
	// Forget all history, e.g. after a seek.
	void reset();

	// Output samples (all channels) beyond +-1.0 since the start or the last reset().
	uint64_t over_full_scale() const { return over_full_scale_; }

	// For tests and for the curious: the filters, and the gain in dB of the whole chain for a tone at
	// `hz` in the DSD input (before any folding).
	size_t stages() const { return taps_.size(); }
	const std::vector<double>& stage_taps(size_t stage) const { return taps_[stage]; }
	double response_db(double hz) const;
	// Filter delay that was compensated, in output frames.
	uint64_t delay_frames() const { return delay_frames_; }

private:
	void run(const uint8_t* dsd, size_t frames, std::vector<float>& pcm);

	bool valid_ = false;
	unsigned channels_ = 0;
	uint32_t dsd_rate_ = 0, out_rate_ = 0;
	double pass_hz_ = 0, stop_hz_ = 0, gain_ = 1;
	std::vector<std::vector<double>> taps_;      // [0]: bit filter (gain 1); [1..]: halving stages

	// Stage 1: tables_[b][v] is the contribution of byte value v at b bytes into the past.
	std::vector<std::vector<double>> tables_;
	std::vector<const double*> rows_;   // the tables' first entries, for run()
	std::vector<std::vector<uint8_t>> bytes_;    // per channel: ring of the last bytes
	size_t byte_pos_ = 0;

	// Halving stages: per stage, per channel, samples waiting for the next output.
	struct Half {
		std::vector<std::vector<double>> pending;
	};
	std::vector<Half> halves_;
	std::vector<std::vector<double>> work_;      // per channel scratch for the stage in progress

	uint64_t delay_frames_ = 0;                  // output frames to drop at the start
	uint64_t to_skip_ = 0;
	uint64_t over_full_scale_ = 0;
};

}  // namespace arietta
