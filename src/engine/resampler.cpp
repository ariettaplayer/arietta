// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/resampler.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>

#include "engine/dsd_to_pcm.h"   // design_lowpass_taps()
#include "engine/fft.h"

namespace arietta {

namespace {
// More coefficients than this (32 MiB of doubles) and the ratio is not one we should be doing this way.
constexpr uint64_t kMaxCoefficients = 4u << 20;
}  // namespace

std::vector<double> minimum_phase(const std::vector<double>& symmetric) {
	const size_t points = symmetric.size();
	if (points < 3) return symmetric;
	// Many more frequencies than points: the logarithm of a response that goes down to nothing
	// is a rough curve, and what does not fit between the frequencies comes back as error.
	const size_t size = RealFft::power_of_two_from(points * 64);
	RealFft fft(size);
	std::vector<double> time(size, 0.0), spectrum(2 * fft.bins());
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
	for (size_t k = 0; k < fft.bins(); ++k) {
		const double level = std::exp(spectrum[2 * k]), angle = spectrum[2 * k + 1];
		spectrum[2 * k] = level * std::cos(angle);
		spectrum[2 * k + 1] = level * std::sin(angle);
	}
	fft.inverse(spectrum.data(), time.data());
	return std::vector<double>(time.begin(), time.begin() + (ptrdiff_t)points);
}

Resampler::Resampler(unsigned channels, uint32_t in_rate, uint32_t out_rate, const Options& options)
	: channels_(channels), in_rate_(in_rate), out_rate_(out_rate) {
	if (channels == 0 || channels > 64 || in_rate == 0 || out_rate == 0) return;
	// (Above the lower half rate the filter may only reach when the rate goes up, and then not
	// into the copy of what it keeps.)
	if (!(options.pass > 0 && options.pass < options.stop && options.stop <= (out_rate > in_rate ? 2.0 - options.pass : 1.0))) return;
	const uint32_t common = std::gcd(in_rate, out_rate);
	up_ = out_rate / common;
	down_ = in_rate / common;

	// The filter works at in_rate * L. It has to keep the band of the lower rate and remove the rest.
	const double raised = (double)in_rate * up_;
	const double nyquist = std::min(in_rate, out_rate) / 2.0;
	pass_hz_ = options.pass * nyquist;
	stop_hz_ = options.stop * nyquist;
	if (in_rate == out_rate) {
		prototype_ = {1.0};   // nothing to do: every sample passes as it is
	} else {
		size_t taps = lowpass_length(raised, pass_hz_, stop_hz_, options.stop_db);
		taps |= 1;   // an odd length, so that the delay is a whole number of samples at the raised rate
		if ((uint64_t)(taps + up_ - 1) / up_ * up_ > kMaxCoefficients) return;
		prototype_ = design_lowpass_taps(raised, pass_hz_, stop_hz_, options.stop_db, taps);
		for (double& h : prototype_) h *= up_;   // L - 1 of every L samples at the raised rate are zero
	}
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

Resampler::Options Resampler::options_for(ResampleFilter filter, bool rate_goes_up) {
	Options o;
	if (filter == ResampleFilter::Gentle || filter == ResampleFilter::GentleMinimum) {
		o.pass = 0.73;
		o.stop = rate_goes_up ? 1.27 : 1.0;
	}
	o.minimum_phase = filter == ResampleFilter::SharpMinimum || filter == ResampleFilter::GentleMinimum;
	return o;
}

const char* resample_filter_name(ResampleFilter filter) {
	switch (filter) {
	case ResampleFilter::SharpMinimum: return "sharp-minimum";
	case ResampleFilter::Gentle: return "gentle";
	case ResampleFilter::GentleMinimum: return "gentle-minimum";
	default: return "sharp";
	}
}

bool parse_resample_filter(const std::string& name, ResampleFilter& filter) {
	for (const ResampleFilter f : {ResampleFilter::Sharp, ResampleFilter::SharpMinimum, ResampleFilter::Gentle, ResampleFilter::GentleMinimum})
		if (name == resample_filter_name(f)) {
			filter = f;
			return true;
		}
	return false;
}

void Resampler::reset() {
	// Before the first sample there is silence.
	for (auto& h : held_) h.assign(per_phase_ - 1, 0.0);
	first_held_ = -(int64_t)(per_phase_ - 1);
	taken_ = made_ = 0;
	over_full_scale_ = 0;
}

double Resampler::response_db(double hz) const {
	if (!valid_) return 0;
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
			const double* x = held_[c].data() + from;
			double acc = 0;
			for (size_t k = 0; k < per_phase_; ++k) acc += row[k] * x[k];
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
