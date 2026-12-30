// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/resampler.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <tuple>

#include "engine/dot.h"
#include "engine/dsd_to_pcm.h"   // design_lowpass_taps()
#include "engine/fft.h"

namespace arietta {

namespace {
// More coefficients than this (32 MiB of doubles) and the ratio is made in two steps (steps()).
constexpr uint64_t kMaxCoefficients = 4u << 20;
// The most points of the transform a filter with its ringing behind a sound is designed through
// (two arrays of them: 256 MiB); beyond, two steps, the first of them up by a small whole number
// with the filter asked for. 44.1 to 192 kHz with the sharp filter needs 2^24; 2^26 (44.1 to 768
// kHz, or the apodizing filter to 384 kHz) took 2.5 GiB and twelve seconds on the player's thread.
constexpr size_t kMostMinimumPoints = size_t(1) << 24;

std::atomic<uint64_t> designed{0};

// Filters designed, used again: a stream opened anew (each change of format, each setting that
// rebuilds what plays, a volume that takes DSD to PCM and back, up to three in one opening) at the
// same rates with the same filter would wait for its design again, which for a minimum-phase
// filter is a transform of 64 times its length (0.6 s and 164 MiB from 44.1 to 48 kHz, 3 s and
// 645 MiB to 192 kHz). The newest first; eight at most, and 8 M coefficients (64 MiB) in all.
struct Design {
	uint32_t in_rate, out_rate;
	double pass, stop, stop_db;
	bool minimum, intermediate;
	std::shared_ptr<const std::vector<double>> prototype;
	uint64_t delay;
	auto key() const { return std::tie(in_rate, out_rate, pass, stop, stop_db, minimum, intermediate); }
};
std::mutex designs_lock;
std::vector<Design> kept_designs;
constexpr size_t kMostDesigns = 8;
constexpr uint64_t kMostDesignedCoefficients = 8u << 20;

const Design* find_design(const Design& wanted) {
	for (auto it = kept_designs.begin(); it != kept_designs.end(); ++it)
		if (it->key() == wanted.key()) {
			std::rotate(kept_designs.begin(), it, it + 1);
			return &kept_designs.front();
		}
	return nullptr;
}

void keep_design(Design d) {
	if (find_design(d)) return;   // designed meanwhile by another thread
	kept_designs.insert(kept_designs.begin(), std::move(d));
	uint64_t coefficients = 0;
	size_t n = 0;
	while (n < kept_designs.size() && n < kMostDesigns && coefficients + kept_designs[n].prototype->size() <= kMostDesignedCoefficients)
		coefficients += kept_designs[n++].prototype->size();
	kept_designs.resize(std::max<size_t>(n, 1));
}
}  // namespace

uint64_t Resampler::designs() { return designed.load(); }

namespace {

// The logarithm of the level of `symmetric` (as the real parts) and the phase of the minimum-phase
// filter of that level (as the imaginary parts), on 64 times as many frequencies as it has points.
void minimum_phase_spectrum(const std::vector<double>& symmetric, RealFft& fft, std::vector<double>& time, std::vector<double>& spectrum) {
	const size_t size = fft.size();
	time.assign(size, 0.0);
	spectrum.assign(2 * fft.bins(), 0.0);
	std::copy(symmetric.begin(), symmetric.end(), time.begin());
	fft.forward(time.data(), spectrum.data());
	// The logarithm of the level (not below 240 dB under the loudest: nothing is nothing's logarithm).
	double loudest = 0;
	for (size_t k = 0; k < fft.bins(); ++k) loudest = std::max(loudest, std::hypot(spectrum[2 * k], spectrum[2 * k + 1]));
	const double floor = loudest * 1e-12;
	for (size_t k = 0; k < fft.bins(); ++k) {
		spectrum[2 * k] = std::log(std::max(std::hypot(spectrum[2 * k], spectrum[2 * k + 1]), floor));
		spectrum[2 * k + 1] = 0.0;
	}
	fft.inverse(spectrum.data(), time.data());
	// What lies before time zero (the second half, by the transform's way of counting) is folded over.
	for (size_t n = 1; n < size / 2; ++n) time[n] *= 2.0;
	for (size_t n = size / 2 + 1; n < size; ++n) time[n] = 0.0;
	fft.forward(time.data(), spectrum.data());
}

}  // namespace

std::vector<double> minimum_phase(const std::vector<double>& symmetric) {
	const size_t points = symmetric.size();
	if (points < 3) return symmetric;
	// Many more frequencies than points: the logarithm of a response that goes down to nothing
	// is a rough curve, and what does not fit between the frequencies comes back as error.
	RealFft fft(RealFft::power_of_two_from(points * 64));
	std::vector<double> time, spectrum;
	minimum_phase_spectrum(symmetric, fft, time, spectrum);
	for (size_t k = 0; k < fft.bins(); ++k) {
		const double level = std::exp(spectrum[2 * k]), angle = spectrum[2 * k + 1];
		spectrum[2 * k] = level * std::cos(angle);
		spectrum[2 * k + 1] = level * std::sin(angle);
	}
	fft.inverse(spectrum.data(), time.data());
	return std::vector<double>(time.begin(), time.begin() + (ptrdiff_t)points);
}

std::vector<double> intermediate_phase(const std::vector<double>& symmetric) {
	const size_t points = symmetric.size();
	if (points < 3) return symmetric;
	RealFft fft(RealFft::power_of_two_from(points * 64));
	std::vector<double> time, spectrum;
	minimum_phase_spectrum(symmetric, fft, time, spectrum);
	// The mean of the two phases, the symmetric filter's being a delay of half its length; built
	// `room` later, so that the quiet ringing it has before a sound does not fall before zero.
	const double half = (double)(points - 1) / 2.0, room = (double)points;
	const double step = 2.0 * std::numbers::pi / (double)fft.size();
	for (size_t k = 0; k < fft.bins(); ++k) {
		const double w = step * (double)k;
		const double level = std::exp(spectrum[2 * k]), angle = 0.5 * spectrum[2 * k + 1] - 0.5 * w * half - w * room;
		spectrum[2 * k] = level * std::cos(angle);
		spectrum[2 * k + 1] = level * std::sin(angle);
	}
	fft.inverse(spectrum.data(), time.data());
	// Cut where what is left before and after is below 1e-24 of its energy (240 dB down: 1e-19 left
	// the stopband at -182 dB once the filters were designed for 220), at most
	// twice its length.
	const size_t end_look = (size_t)room + 2 * points;
	double total = 0;
	for (size_t n = 0; n < end_look; ++n) total += time[n] * time[n];
	double left = 0;
	size_t from = 0, to = end_look;
	while (from < to && left + time[from] * time[from] < total * 1e-24) left += time[from] * time[from], ++from;
	left = 0;
	while (to > from && left + time[to - 1] * time[to - 1] < total * 1e-24) left += time[to - 1] * time[to - 1], --to;
	to = std::min(to, from + 2 * points);
	return std::vector<double>(time.begin() + (ptrdiff_t)from, time.begin() + (ptrdiff_t)to);
}

Resampler::Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate, const Options& options)
	: Resampler(channels, in_rate, out_rate, options, 0.0, false) {}

Resampler::Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate, const Options& options, double content_hz, bool alone, double removed_hz)
	: channels_(channels), in_rate_(in_rate), out_rate_(out_rate) {
	if (channels == 0 || channels > 64 || in_rate == 0 || out_rate == 0) return;
	// (Above the lower half rate the filter may only reach when the rate goes up, and then not
	// into the copy of what it keeps; where an earlier step left nothing above `content_hz`, up to
	// the first copy of that.)
	// And going down where a later step removes all above `removed_hz`: as far as what comes back lies above that.
	const double highest = removed_hz > 0 && out_rate < in_rate ? (out_rate - removed_hz) / (out_rate / 2.0)
	                     : content_hz > 0 ? (in_rate - content_hz) / (std::min(in_rate, out_rate) / 2.0)
	                                      : out_rate > in_rate ? 2.0 - options.pass : 1.0;
	if (!(options.pass > 0 && options.pass < options.stop && options.stop <= highest + 1e-12)) return;
	const uint32_t common = std::gcd(in_rate, out_rate);
	up_ = out_rate / common;
	down_ = in_rate / common;

	// The filter works at in_rate * L. It has to keep the band of the lower rate and remove the rest.
	const double raised = (double)in_rate * up_;
	const double nyquist = std::min(in_rate, out_rate) / 2.0;
	pass_hz_ = options.pass * nyquist;
	stop_hz_ = options.stop * nyquist;
	const bool intermediate = options.intermediate_phase && !options.minimum_phase;
	Design wanted{in_rate, out_rate, options.pass, options.stop, options.stop_db, options.minimum_phase, intermediate, nullptr, 0};
	{
		std::lock_guard<std::mutex> lock(designs_lock);
		if (const Design* d = find_design(wanted)) wanted = *d;
	}
	if (wanted.prototype) {
		prototype_ = *wanted.prototype;
		delay_ = wanted.delay;
		minimum_ = options.minimum_phase && prototype_.size() > 1;
		intermediate_ = intermediate && prototype_.size() > 1;
		per_phase_ = (prototype_.size() + up_ - 1) / up_;
	} else {
		if (in_rate == out_rate) {
			prototype_ = {1.0};   // nothing to do: every sample passes as it is
		} else {
			size_t taps = lowpass_length(raised, pass_hz_, stop_hz_, options.stop_db);
			taps |= 1;   // an odd length, so that the delay is a whole number of samples at the raised rate
			// (One that is halfway may have up to twice as many: intermediate_phase().)
			if ((uint64_t)((intermediate ? 2 : 1) * taps + up_ - 1) / up_ * up_ > kMaxCoefficients ||
			    ((options.minimum_phase || intermediate) && RealFft::power_of_two_from(taps * 64) > kMostMinimumPoints)) {
				if (!alone) in_two_steps(options);
				return;
			}
			prototype_ = design_lowpass_taps(raised, pass_hz_, stop_hz_, options.stop_db, taps);
			for (double& h : prototype_) h *= up_;   // L - 1 of every L samples at the raised rate are zero
		}
		++designed;
		per_phase_ = (prototype_.size() + up_ - 1) / up_;
		delay_ = (prototype_.size() - 1) / 2;
		if (options.minimum_phase && prototype_.size() > 1) {
			prototype_ = arietta::minimum_phase(prototype_);
			minimum_ = true;
			// Such a filter delays low notes by a few samples and the band's edge by more. What is
			// taken out again is the delay of the low notes: the music stays where it was.
			double sum = 0, moment = 0;
			for (size_t n = 0; n < prototype_.size(); ++n) {
				sum += prototype_[n];
				moment += prototype_[n] * (double)n;
			}
			delay_ = (uint64_t)std::llround(std::max(0.0, moment / sum));
		} else if (intermediate && prototype_.size() > 1) {
			// The same for the one halfway, which is longer.
			prototype_ = arietta::intermediate_phase(prototype_);
			intermediate_ = true;
			per_phase_ = (prototype_.size() + up_ - 1) / up_;
			double sum = 0, moment = 0;
			for (size_t n = 0; n < prototype_.size(); ++n) {
				sum += prototype_[n];
				moment += prototype_[n] * (double)n;
			}
			delay_ = (uint64_t)std::llround(std::max(0.0, moment / sum));
		}
		wanted.prototype = std::make_shared<const std::vector<double>>(prototype_);
		wanted.delay = delay_;
		std::lock_guard<std::mutex> lock(designs_lock);
		keep_design(std::move(wanted));
	}

	// Output sample m sits at position v = m * M + delay at the raised rate. It is the sum over k of
	// h[p + k * L] * x[n - k], with n = v / L (the newest input sample it needs) and p = v % L.
	// Row p holds those coefficients with the oldest input sample first.
	phases_.assign((size_t)up_ * per_phase_, 0.0);
	for (uint32_t p = 0; p < up_; ++p)
		for (size_t k = 0; k < per_phase_; ++k) {
			const size_t j = p + k * (size_t)up_;
			if (j < prototype_.size()) phases_[(size_t)p * per_phase_ + (per_phase_ - 1 - k)] = prototype_[j];
		}
	held_.assign(channels, {});
	valid_ = true;
	reset();
}

void Resampler::in_two_steps(const Options& options) {
	// Far down (384 or 768 kHz to 44.1): first to twice the rate asked for, through a short filter that is flat to where
	// the one asked for stops, and then with that one. The long filter run at the high rate, and higher still for the
	// step up below, took longer than the music lasts.
	if ((uint64_t)out_rate_ * 2 < in_rate_ && out_rate_ <= UINT32_MAX / 2) {
		const uint32_t middle = out_rate_ * 2;
		Options down;
		down.pass = stop_hz_ / (middle / 2.0);
		down.stop = (middle - stop_hz_) / (middle / 2.0);
		down.stop_db = options.stop_db;
		down.minimum_phase = down.intermediate_phase = false;
		first_.reset(new Resampler(channels_, in_rate_, middle, down, 0.0, true, stop_hz_));
		second_.reset(new Resampler(channels_, middle, out_rate_, options, 0.0, true));
		if (first_->valid() && second_->valid()) {
			minimum_ = second_->minimum_;
			intermediate_ = second_->intermediate_;
			per_phase_ = first_->per_phase_ + second_->per_phase_;
			valid_ = true;
			reset();
			return;
		}
		first_.reset();
		second_.reset();
	}
	// The whole number k that costs least to run (multiplications for each frame that comes in)
	// with both tables within bounds. The first step is filtered at the band asked for, in Hz; the
	// second flat to where the first stops and gone from the first copy of that at the rate k times.
	uint32_t best = 0;
	double least = 0;
	for (uint32_t k = 2; k <= 32; ++k) {
		const uint64_t middle = (uint64_t)in_rate_ * k;
		if (middle > UINT32_MAX) break;
		size_t taps1 = lowpass_length((double)middle, pass_hz_, stop_hz_, options.stop_db) | 1;
		const uint64_t rows1 = (taps1 + k - 1) / k;
		if (rows1 * k > kMaxCoefficients) continue;
		if ((options.minimum_phase || options.intermediate_phase) && RealFft::power_of_two_from(taps1 * 64) > kMostMinimumPoints) continue;
		if (options.intermediate_phase && rows1 * 2 * k > kMaxCoefficients) continue;
		const uint64_t up2 = out_rate_ / std::gcd((uint64_t)out_rate_, middle);
		const size_t taps2 = lowpass_length((double)middle * (double)up2, stop_hz_, (double)middle - stop_hz_, options.stop_db) | 1;
		const uint64_t rows2 = (taps2 + up2 - 1) / up2;
		if (rows2 * up2 > kMaxCoefficients) continue;
		const double cost = (double)k * (double)rows1 + (double)out_rate_ / in_rate_ * (double)rows2;
		if (best == 0 || cost < least) {
			best = k;
			least = cost;
		}
	}
	if (best == 0) return;
	const uint32_t middle = in_rate_ * best;
	Options first = options;
	first.pass = pass_hz_ / (in_rate_ / 2.0);
	first.stop = stop_hz_ / (in_rate_ / 2.0);
	Options second;
	const double nyquist = std::min(middle, out_rate_) / 2.0;
	second.pass = stop_hz_ / nyquist;
	second.stop = (middle - stop_hz_) / nyquist;
	second.stop_db = options.stop_db;
	second.minimum_phase = false;
	second.intermediate_phase = false;
	first_.reset(new Resampler(channels_, in_rate_, middle, first, 0.0, true));
	second_.reset(new Resampler(channels_, middle, out_rate_, second, stop_hz_, true));
	if (!first_->valid() || !second_->valid()) {
		first_.reset();
		second_.reset();
		return;
	}
	minimum_ = first_->minimum_;
	intermediate_ = first_->intermediate_;
	per_phase_ = first_->per_phase_ + (second_->per_phase_ + best - 1) / best;
	valid_ = true;
	reset();
}

Resampler::Options Resampler::options_for(ResampleFilter filter, bool rate_goes_up) {
	Options o;
	if (filter == ResampleFilter::Gentle || filter == ResampleFilter::GentleMinimum) {
		o.pass = 0.73;
		o.stop = rate_goes_up ? 1.27 : 1.0;
	}
	if (filter == ResampleFilter::Apodizing) {
		o.pass = 0.86;
		o.stop = 0.91;
	}
	o.minimum_phase = filter == ResampleFilter::SharpMinimum || filter == ResampleFilter::GentleMinimum || filter == ResampleFilter::Apodizing;
	o.intermediate_phase = filter == ResampleFilter::SharpIntermediate;
	return o;
}

const char* resample_filter_name(ResampleFilter filter) {
	switch (filter) {
	case ResampleFilter::SharpMinimum: return "sharp-minimum";
	case ResampleFilter::Gentle: return "gentle";
	case ResampleFilter::GentleMinimum: return "gentle-minimum";
	case ResampleFilter::SharpIntermediate: return "sharp-intermediate";
	case ResampleFilter::Apodizing: return "apodizing";
	default: return "sharp";
	}
}

bool parse_resample_filter(const std::string& name, ResampleFilter& filter) {
	for (const ResampleFilter f : {ResampleFilter::Sharp, ResampleFilter::SharpMinimum, ResampleFilter::Gentle, ResampleFilter::GentleMinimum, ResampleFilter::SharpIntermediate, ResampleFilter::Apodizing})
		if (name == resample_filter_name(f)) {
			filter = f;
			return true;
		}
	return false;
}

void Resampler::reset() {
	if (first_) {
		first_->reset();
		second_->reset();
		taken_ = made_ = 0;
		return;
	}
	// Before the first sample there is silence.
	for (auto& h : held_) h.assign(per_phase_ - 1, 0.0);
	first_held_ = -(int64_t)(per_phase_ - 1);
	taken_ = made_ = 0;
	over_full_scale_ = 0;
}

double Resampler::response_db(double hz) const {
	if (!valid_) return 0;
	if (first_) return first_->response_db(hz) + second_->response_db(hz);
	const double w = 2.0 * std::numbers::pi * hz / ((double)in_rate_ * up_);
	std::complex<double> sum = 0;
	for (size_t n = 0; n < prototype_.size(); ++n) sum += prototype_[n] * std::polar(1.0, -w * (double)n);
	return 20.0 * std::log10(std::max(std::abs(sum) / up_, 1e-300));
}

// Delivers output frames up to (not including) number `until_output`, as far as the input held allows.
template <typename Sample>
void Resampler::produce(std::vector<Sample>& out, uint64_t until_output) {
	const int64_t have_until = first_held_ + (int64_t)held_[0].size();   // one past the newest input sample held
	// Output frame m needs input sample (m * M + delay) / L: the frames the held input is enough for.
	const uint64_t reach = (uint64_t)std::max<int64_t>(have_until, 0) * up_;
	const uint64_t possible = reach > delay_ ? (reach - delay_ + down_ - 1) / down_ : 0;
	until_output = std::min(until_output, possible);
	size_t at = out.size();
	out.resize(at + (size_t)(until_output > made_ ? until_output - made_ : 0) * channels_);
	while (made_ < until_output) {
		const uint64_t v = made_ * down_ + delay_;
		const int64_t newest = (int64_t)(v / up_);
		if (newest >= have_until) break;
		const double* row = &phases_[(size_t)(v % up_) * per_phase_];
		const size_t from = (size_t)(newest - (int64_t)(per_phase_ - 1) - first_held_);
		for (unsigned c = 0; c < channels_; ++c) {
			// Four sums side by side, so that each addition need not wait for the one before
			// (that wait, not the arithmetic, is what took the time), as in DsdToPcm; with AVX2
			// where the processor has it, the same to the last bit.
			const double acc = dot(row, held_[c].data() + from, per_phase_);
			if (acc > 1.0 || acc < -1.0) ++over_full_scale_;
			out[at++] = (Sample)acc;
		}
		++made_;
	}
	out.resize(at);
	// Input samples older than what the next output sample needs can go.
	const int64_t oldest_needed = (int64_t)((made_ * down_ + delay_) / up_) - (int64_t)(per_phase_ - 1);
	if (oldest_needed > first_held_) {
		const size_t drop = (size_t)std::min<int64_t>(oldest_needed - first_held_, (int64_t)held_[0].size());
		for (auto& h : held_) h.erase(h.begin(), h.begin() + (ptrdiff_t)drop);
		first_held_ += (int64_t)drop;
	}
}

template <typename Sample>
void Resampler::take(const double* in, size_t frames, std::vector<Sample>& out) {
	if (!valid_ || frames == 0) return;
	if (first_) {
		between_.clear();
		first_->process(in, frames, between_);
		const size_t before = out.size();
		second_->process(between_.data(), between_.size() / channels_, out);
		taken_ += frames;
		made_ += (out.size() - before) / channels_;
		return;
	}
	for (unsigned c = 0; c < channels_; ++c) {
		auto& h = held_[c];
		const size_t old = h.size();
		h.resize(old + frames);
		for (size_t i = 0; i < frames; ++i) h[old + i] = in[i * channels_ + c];
	}
	taken_ += frames;
	produce(out, UINT64_MAX);
}

template <typename Sample>
void Resampler::end(std::vector<Sample>& out) {
	if (!valid_) return;
	if (first_) {
		between_.clear();
		first_->finish(between_);
		const size_t before = out.size();
		second_->process(between_.data(), between_.size() / channels_, out);
		second_->finish(out);
		made_ += (out.size() - before) / channels_;
		return;
	}
	// Everything up to the end of the input: the output frames whose time lies before it.
	const uint64_t total = (taken_ * up_ + down_ - 1) / down_;
	if (made_ >= total) return;
	// Silence follows, as far as the last of those frames looks ahead.
	const int64_t newest = (int64_t)(((total - 1) * down_ + delay_) / up_);
	const int64_t have_until = first_held_ + (int64_t)held_[0].size();
	if (newest >= have_until)
		for (auto& h : held_) h.resize(h.size() + (size_t)(newest - have_until + 1), 0.0);
	produce(out, total);
}

void Resampler::process(const double* in, size_t frames, std::vector<float>& out) { take(in, frames, out); }
void Resampler::process(const double* in, size_t frames, std::vector<double>& out) { take(in, frames, out); }
void Resampler::finish(std::vector<float>& out) { end(out); }
void Resampler::finish(std::vector<double>& out) { end(out); }

}  // namespace arietta
