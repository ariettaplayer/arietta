// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dsd_to_pcm.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace arietta {

namespace {

constexpr uint8_t kDsdSilence = 0x69;

// Modified Bessel function of the first kind, order zero.
double bessel_i0(double x) {
	double sum = 1.0, term = 1.0;
	for (int k = 1; k < 500; ++k) {
		term *= (x / (2.0 * k)) * (x / (2.0 * k));
		sum += term;
		if (term < sum * 1e-18) break;
	}
	return sum;
}

double magnitude(const std::vector<double>& h, double hz, double sample_rate) {
	const double w = 2.0 * std::numbers::pi * hz / sample_rate;
	std::complex<double> acc = 0;
	for (size_t n = 0; n < h.size(); ++n) acc += h[n] * std::polar(1.0, -w * (double)n);
	return std::abs(acc);
}

}  // namespace

size_t lowpass_length(double sample_rate, double pass_hz, double stop_hz, double stop_db) {
	const double width = (stop_hz - pass_hz) / sample_rate;           // transition width, in cycles per sample
	// Kaiser's estimate for the filter length.
	size_t taps = (size_t)std::ceil((stop_db - 7.95) / (2.285 * 2.0 * std::numbers::pi * width)) + 1;
	taps += taps / 16 + 2;   // the estimate is a little short at very high attenuation
	return taps;
}

std::vector<double> design_lowpass_taps(double sample_rate, double pass_hz, double stop_hz, double stop_db, size_t taps) {
	const double cutoff = (pass_hz + stop_hz) / 2.0 / sample_rate;    // middle of the transition
	// Kaiser's estimate for the window shape.
	const double beta = stop_db > 50 ? 0.1102 * (stop_db - 8.7)
	                  : stop_db > 21 ? 0.5842 * std::pow(stop_db - 21, 0.4) + 0.07886 * (stop_db - 21)
	                  : 0.0;
	std::vector<double> h(taps);
	const double middle = (double)(taps - 1) / 2.0;
	const double i0_beta = bessel_i0(beta);
	double sum = 0;
	for (size_t n = 0; n < taps; ++n) {
		const double t = (double)n - middle;
		const double x = 2.0 * cutoff * t;
		const double sinc = x == 0.0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
		const double r = middle > 0 ? t / middle : 0.0;
		const double window = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0_beta;
		h[n] = 2.0 * cutoff * sinc * window;
		sum += h[n];
	}
	for (double& v : h) v /= sum;
	return h;
}

std::vector<double> design_lowpass(double sample_rate, double pass_hz, double stop_hz, double stop_db, unsigned length_multiple) {
	size_t taps = lowpass_length(sample_rate, pass_hz, stop_hz, stop_db);
	if (length_multiple > 1) taps += (length_multiple - taps % length_multiple) % length_multiple;
	return design_lowpass_taps(sample_rate, pass_hz, stop_hz, stop_db, taps);
}

const char* dsd_filter_name(DsdFilter filter) {
	switch (filter) {
	case DsdFilter::Steep: return "steep";
	case DsdFilter::Wide: return "wide";
	case DsdFilter::Standard: break;
	}
	return "standard";
}

bool dsd_filter_from(std::string_view name, DsdFilter& filter) {
	for (DsdFilter f : {DsdFilter::Standard, DsdFilter::Steep, DsdFilter::Wide})
		if (name == dsd_filter_name(f)) {
			filter = f;
			return true;
		}
	return false;
}

DsdToPcm::Options DsdToPcm::Options::of(const DsdConversion& choice, uint32_t out_rate) {
	Options o;
	o.out_rate = out_rate;
	o.gain_db = choice.gain_db;
	switch (choice.filter) {
	case DsdFilter::Steep:
		o.pass_hz = 20000;
		o.stop_hz = 24000;
		break;
	case DsdFilter::Wide:
		o.pass_hz = 40000;
		o.stop_hz = 80000;
		break;
	case DsdFilter::Standard: break;
	}
	return o;
}

DsdToPcm::DsdToPcm(unsigned channels, uint32_t dsd_rate, const Options& options) : channels_(channels), dsd_rate_(dsd_rate) {
	if (channels == 0 || channels > 8 || dsd_rate == 0 || dsd_rate % 16 != 0) return;
	const uint32_t byte_rate = dsd_rate / 8;   // the rate after stage 1
	uint32_t out_rate = options.out_rate;
	if (out_rate == 0) {
		out_rate = byte_rate / 2;
		while (out_rate > 192000 && out_rate % 2 == 0) out_rate /= 2;
	}
	// The output rate has to be the byte rate divided by 2, 4, 8, ...
	unsigned halvings = 0;
	for (uint32_t r = byte_rate; r > out_rate && r % 2 == 0; r /= 2) ++halvings;
	if (halvings == 0 || (byte_rate >> halvings) != out_rate || out_rate < 8000) return;
	out_rate_ = out_rate;

	// The band the last stage keeps has to fit below half the output rate.
	stop_hz_ = std::min(options.stop_hz, out_rate / 2.0);
	pass_hz_ = std::min(options.pass_hz, 0.907 * (out_rate / 2.0));
	if (!(pass_hz_ > 0) || !(stop_hz_ > pass_hz_) || !(options.stop_db >= 40)) return;
	gain_ = std::pow(10.0, options.gain_db / 20.0);

	// Stage 1 works at the DSD rate and leaves one sample per byte. Everything within stop_hz_ of a
	// multiple of the byte rate would fold onto the band the last stage keeps, so it must be gone.
	taps_.push_back(design_lowpass(dsd_rate, pass_hz_, byte_rate - stop_hz_, options.stop_db, 8));
	// Halving stages. All but the last only guard against folding; the last sets the response.
	for (unsigned i = 1; i <= halvings; ++i) {
		const double in_rate = byte_rate / std::pow(2.0, i - 1), stage_out = in_rate / 2.0;
		const double stop = i == halvings ? stop_hz_ : stage_out - stop_hz_;
		taps_.push_back(design_lowpass(in_rate, pass_hz_, stop, options.stop_db));
	}

	// Lookup tables for stage 1. With the newest bit as s[0], the output is sum(h[j] * s[j]). The byte
	// that lies b bytes in the past holds s[8b] .. s[8b+7], its lowest bit being the newest of them.
	const std::vector<double>& h = taps_[0];
	tables_.assign(h.size() / 8, std::vector<double>(256));
	for (size_t b = 0; b < tables_.size(); ++b)
		for (unsigned v = 0; v < 256; ++v) {
			double acc = 0;
			for (unsigned bit = 0; bit < 8; ++bit) acc += h[8 * b + bit] * ((v >> bit) & 1 ? 1.0 : -1.0);
			tables_[b][v] = acc * gain_;
		}

	// Delay of the whole chain, in seconds, then in output frames. A filter of n taps delays by
	// (n - 1) / 2 input samples, counted from the newest sample it used. Stage 1 produces its sample
	// for a byte when the byte's last bit is in (7 bits after the byte began), and a halving stage
	// produces a sample when the second of its two new inputs is in (1 input sample late).
	double delay = (((double)h.size() - 1) / 2.0 - 7.0) / dsd_rate;
	for (unsigned i = 1; i <= halvings; ++i)
		delay += (((double)taps_[i].size() - 1) / 2.0 - 1.0) / (byte_rate / std::pow(2.0, i - 1));
	delay_frames_ = (uint64_t)std::llround(std::max(0.0, delay) * out_rate);

	bytes_.assign(channels_, std::vector<uint8_t>(tables_.size()));
	halves_.resize(halvings);
	for (Half& half : halves_) half.pending.assign(channels_, {});
	work_.assign(channels_, {});
	valid_ = true;
	reset();
}

void DsdToPcm::reset() {
	if (!valid_) return;
	// DSD silence, not zero bytes: a run of zero bits is full negative level, not silence.
	for (auto& ring : bytes_) std::fill(ring.begin(), ring.end(), kDsdSilence);
	byte_pos_ = 0;
	for (size_t i = 0; i < halves_.size(); ++i)
		for (auto& p : halves_[i].pending) p.assign(taps_[i + 1].size() - 1, 0.0);
	to_skip_ = delay_frames_;
	over_full_scale_ = 0;
}

void DsdToPcm::run(const uint8_t* dsd, size_t frames, std::vector<float>& pcm) {
	const size_t ring = tables_.size();
	// The loops below go through pointers, not the vectors' [] (whose checks of every index, in a
	// build with _GLIBCXX_ASSERTIONS, made this converter 30 % slower: the build's hardening).
	rows_.resize(ring);
	for (size_t b = 0; b < ring; ++b) rows_[b] = tables_[b].data();
	const double* const* rows = rows_.data();
	// Stage 1: one sample per byte and channel.
	for (unsigned c = 0; c < channels_; ++c) {
		std::vector<double>& work = work_[c];
		work.resize(frames);
		double* out = work.data();
		uint8_t* history = bytes_[c].data();
		size_t pos = byte_pos_;
		for (size_t f = 0; f < frames; ++f) {
			history[pos] = dsd[f * channels_ + c];
			// Two sums side by side, for the same reason as below.
			double acc0 = 0, acc1 = 0;
			size_t at = pos, b = 0;
			for (; b + 2 <= ring; b += 2) {
				acc0 += rows[b][history[at]];
				at = at == 0 ? ring - 1 : at - 1;
				acc1 += rows[b + 1][history[at]];
				at = at == 0 ? ring - 1 : at - 1;
			}
			if (b < ring) acc0 += rows[b][history[at]];
			out[f] = acc0 + acc1;
			pos = pos + 1 == ring ? 0 : pos + 1;
		}
	}
	byte_pos_ = (byte_pos_ + frames) % ring;

	// Halving stages: put the new samples behind what is waiting, then produce an output for every
	// second input position that has a full filter length of history.
	for (size_t s = 0; s < halves_.size(); ++s) {
		const double* h = taps_[s + 1].data();
		const size_t n = taps_[s + 1].size();
		for (unsigned c = 0; c < channels_; ++c) {
			std::vector<double>& pending = halves_[s].pending[c];
			pending.insert(pending.end(), work_[c].begin(), work_[c].end());
			std::vector<double>& out = work_[c];
			out.clear();
			size_t at = 0;
			const size_t half = n / 2;
			for (; at + n + 1 <= pending.size(); at += 2) {
				// The filter is symmetric: no need to reverse it, and the two samples that meet the
				// same tap are added first. Four sums side by side, so that each addition need not
				// wait for the one before (that wait, not the arithmetic, is what took the time).
				const double* x = pending.data() + at + 1;
				const double* y = x + n - 1;
				double a0 = 0, a1 = 0, a2 = 0, a3 = 0;
				size_t k = 0;
				for (; k + 4 <= half; k += 4) {
					a0 += h[k] * (x[k] + y[-(ptrdiff_t)k]);
					a1 += h[k + 1] * (x[k + 1] + y[-(ptrdiff_t)k - 1]);
					a2 += h[k + 2] * (x[k + 2] + y[-(ptrdiff_t)k - 2]);
					a3 += h[k + 3] * (x[k + 3] + y[-(ptrdiff_t)k - 3]);
				}
				for (; k < half; ++k) a0 += h[k] * (x[k] + y[-(ptrdiff_t)k]);
				if (n % 2 == 1) a1 += h[half] * x[half];
				out.push_back((a0 + a1) + (a2 + a3));
			}
			pending.erase(pending.begin(), pending.begin() + (ptrdiff_t)at);
		}
	}

	// Interleave, dropping the frames that are only the filters warming up.
	const size_t got = work_[0].size();
	const size_t skip = (size_t)std::min<uint64_t>(to_skip_, got);
	to_skip_ -= skip;
	const size_t base = pcm.size();
	pcm.resize(base + (got - skip) * channels_);
	float* out = pcm.data() + base;
	for (size_t f = skip; f < got; ++f)
		for (unsigned c = 0; c < channels_; ++c) {
			const double v = work_[c][f];
			if (v > 1.0 || v < -1.0) ++over_full_scale_;
			*out++ = (float)v;
		}
}

void DsdToPcm::process(const uint8_t* dsd, size_t bytes, std::vector<float>& pcm) {
	if (!valid_) return;
	run(dsd, bytes / channels_, pcm);
}

void DsdToPcm::finish(std::vector<float>& pcm) {
	if (!valid_) return;
	// As many frames are still owed as were dropped at the start to make up for the filter delay.
	// Feed silence until they have come out (after the rest of the start-up skip, if the stream was
	// shorter than the delay).
	const uint64_t want = delay_frames_ - to_skip_;
	const size_t before = pcm.size();
	const size_t per_frame = (size_t)(dsd_rate_ / 8 / out_rate_);   // DSD bytes per output frame
	std::vector<uint8_t> silence((size_t)(to_skip_ + want + 4) * per_frame * channels_, kDsdSilence);
	run(silence.data(), silence.size() / channels_, pcm);
	pcm.resize(std::min(pcm.size(), before + (size_t)want * channels_));
	const uint64_t over = over_full_scale_;
	reset();
	over_full_scale_ = over;
}

double DsdToPcm::response_db(double hz) const {
	if (!valid_) return 0;
	double gain = magnitude(taps_[0], hz, dsd_rate_) * gain_;
	double rate = dsd_rate_ / 8.0;
	for (size_t i = 1; i < taps_.size(); ++i) {
		gain *= magnitude(taps_[i], hz, rate);
		rate /= 2.0;
	}
	return 20.0 * std::log10(std::max(gain, 1e-300));
}

}  // namespace arietta
