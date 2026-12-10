// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/voice.h"

#include <algorithm>
#include <cmath>

namespace arietta {

namespace {

constexpr double kPi = 3.14159265358979323846;

// About 90 ms, as a power of two: 4096 frames at 44.1 and 48 kHz, more at higher rates, so that
// the frequencies are told apart as finely at every rate.
size_t window_for(uint32_t rate) { return RealFft::power_of_two_from(std::max<size_t>(256, (size_t)(rate * 0.085))); }

double smooth(double x) {
	x = std::clamp(x, 0.0, 1.0);
	return x * x * (3 - 2 * x);
}

// 1 in the voice's band, 0 an octave and more outside it; between, smooth on a scale of octaves
// (half on each side of the band's edge).
double in_band(double hz) {
	if (hz <= 0) return 0;
	const double low = std::log2(hz / VoiceQuieter::kLowHz), high = std::log2(VoiceQuieter::kHighHz / hz);
	return smooth(low + 0.5) * smooth(high + 0.5);
}

}  // namespace

VoiceQuieter::VoiceQuieter(uint32_t rate) : rate_(rate), n_(window_for(rate)), hop_(n_ / 4), fft_(n_) {
	window_.resize(n_);
	for (size_t i = 0; i < n_; ++i) window_[i] = std::sqrt(0.5 - 0.5 * std::cos(2 * kPi * (double)i / (double)n_));
	band_.resize(fft_.bins());
	for (size_t k = 0; k < band_.size(); ++k) band_[k] = in_band((double)k * rate_ / (double)n_);
	frame_.resize(n_);
	for (auto& s : spectrum_) s.resize(2 * fft_.bins());
	reset();
}

void VoiceQuieter::reset() {
	taken_.assign(fft_.bins(), 0);
	for (int ch = 0; ch < 2; ++ch) {
		in_[ch].assign(n_, 0);
		sum_[ch].assign(n_, 0);
	}
	filled_ = 0;
	drop_ = n_ - hop_;
	in_count_ = out_count_ = 0;
}

void VoiceQuieter::step() {
	for (int ch = 0; ch < 2; ++ch) {
		for (size_t i = 0; i < n_; ++i) frame_[i] = in_[ch][i] * window_[i];
		fft_.forward(frame_.data(), spectrum_[ch].data());
	}
	double* l = spectrum_[0].data();
	double* r = spectrum_[1].data();
	for (size_t k = 0; k < fft_.bins(); ++k) {
		double want = 0;
		if (band_[k] > 0) {
			const double lr = l[2 * k], li = l[2 * k + 1], rr = r[2 * k], ri = r[2 * k + 1];
			const double power = lr * lr + li * li + rr * rr + ri * ri;
			if (power > 1e-24) want = band_[k] * smooth((2 * (lr * rr + li * ri) / power - kFrom) / (kWholly - kFrom));
		}
		// Halfway to what this window asks for: no flutter from one window to the next, and a
		// voice that sets in is followed within a few windows.
		const double t = taken_[k] = 0.5 * (taken_[k] + want);
		const double mr = 0.5 * (l[2 * k] + r[2 * k]) * t, mi = 0.5 * (l[2 * k + 1] + r[2 * k + 1]) * t;
		l[2 * k] -= mr;
		l[2 * k + 1] -= mi;
		r[2 * k] -= mr;
		r[2 * k + 1] -= mi;
	}
	// Back, windowed again and added up: the windows' squares, a quarter window apart, add up to 2.
	for (int ch = 0; ch < 2; ++ch) {
		fft_.inverse(spectrum_[ch].data(), frame_.data());
		for (size_t i = 0; i < n_; ++i) sum_[ch][i] += frame_[i] * window_[i] * 0.5;
	}
}

void VoiceQuieter::process(const double* in, size_t frames, std::vector<double>& out) {
	in_count_ += frames;
	for (size_t f = 0; f < frames; ++f) {
		in_[0][n_ - hop_ + filled_] = in[2 * f];
		in_[1][n_ - hop_ + filled_] = in[2 * f + 1];
		if (++filled_ < hop_) continue;
		step();
		// The oldest step is complete: out with it (but for what is silence from before the
		// music), and everything moves on by a step.
		for (size_t i = 0; i < hop_; ++i) {
			if (drop_ > 0) {
				--drop_;
				continue;
			}
			out.push_back(sum_[0][i]);
			out.push_back(sum_[1][i]);
			++out_count_;
		}
		for (int ch = 0; ch < 2; ++ch) {
			std::move(in_[ch].begin() + hop_, in_[ch].end(), in_[ch].begin());
			std::move(sum_[ch].begin() + hop_, sum_[ch].end(), sum_[ch].begin());
			std::fill(sum_[ch].end() - hop_, sum_[ch].end(), 0.0);
		}
		filled_ = 0;
	}
}

void VoiceQuieter::finish(std::vector<double>& out) {
	// What is still owed comes out behind silence fed in after the music; of what that silence
	// makes beyond, nothing is given.
	const size_t owed = held(), base = out.size();
	const uint64_t before = out_count_;
	const std::vector<double> quiet(2 * hop_, 0.0);
	while (out_count_ - before < owed) process(quiet.data(), hop_, out);
	out.resize(base + 2 * owed);
	reset();
}

}  // namespace arietta
