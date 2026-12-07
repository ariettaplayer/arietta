// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dsd_modulator.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace arietta {

namespace {

using Complex = std::complex<double>;

// The numbers of a polynomial in 1/z with these roots (which come in pairs that mirror each
// other, so the numbers are real).
std::vector<double> from_roots(const std::vector<Complex>& roots) {
	std::vector<Complex> poly = {1.0};
	for (const Complex& r : roots) {
		poly.push_back(0.0);
		for (size_t i = poly.size() - 1; i > 0; --i) poly[i] -= r * poly[i - 1];
	}
	std::vector<double> real(poly.size());
	for (size_t i = 0; i < poly.size(); ++i) real[i] = poly[i].real();
	return real;
}

// The roots of the Legendre polynomial of degree n, by Newton's method.
std::vector<double> legendre_roots(unsigned n) {
	std::vector<double> roots(n);
	for (unsigned i = 0; i < n; ++i) {
		double x = std::cos(std::numbers::pi * (i + 0.75) / (n + 0.5));
		for (int round = 0; round < 100; ++round) {
			double p0 = 1, p1 = x;
			for (unsigned k = 2; k <= n; ++k) {
				const double p2 = ((2.0 * k - 1) * x * p1 - (k - 1.0) * p0) / k;
				p0 = p1;
				p1 = p2;
			}
			if (n == 1) p0 = 1;
			const double slope = n * (x * p1 - p0) / (x * x - 1);
			const double step = p1 / slope;
			x -= step;
			if (std::fabs(step) < 1e-15) break;
		}
		roots[i] = x;
	}
	return roots;
}

// Where a Butterworth high-pass of this order, turning at angle `turn` (radians per sample),
// has its poles.
std::vector<Complex> butterworth_poles(unsigned order, double turn) {
	std::vector<Complex> poles(order);
	const double w = std::tan(turn / 2);
	for (unsigned k = 0; k < order; ++k) {
		const Complex s = std::polar(1.0, std::numbers::pi * (2.0 * k + order + 1) / (2.0 * order));
		const Complex high = w / s;                       // low-pass turned into high-pass
		poles[k] = (1.0 + high) / (1.0 - high);           // and brought to the sample rate
	}
	return poles;
}

double value_at(const std::vector<double>& b, const std::vector<double>& a, double angle) {
	Complex num = 0, den = 0;
	for (size_t k = 0; k < b.size(); ++k) {
		const Complex turn = std::polar(1.0, -angle * (double)k);
		num += b[k] * turn;
		den += a[k] * turn;
	}
	return std::abs(num / den);
}

double highest(const std::vector<double>& b, const std::vector<double>& a) {
	double most = 0;
	for (int i = 0; i <= 4096; ++i) most = std::max(most, value_at(b, a, std::numbers::pi * i / 4096.0));
	return most;
}

}  // namespace

ModulatorDesign ModulatorDesign::make(unsigned order, double dsd_rate, double band_hz, double peak_gain) {
	ModulatorDesign d;
	if (order < 1 || order > 8 || dsd_rate <= 0 || band_hz <= 0 || band_hz >= dsd_rate / 4 || peak_gain <= 1.0) return d;
	const double edge = 2 * std::numbers::pi * band_hz / dsd_rate;
	std::vector<Complex> zeros;
	for (const double x : legendre_roots(order)) zeros.push_back(std::polar(1.0, x * edge));
	const std::vector<double> b = from_roots(zeros);
	// The higher the high-pass turns, the more the noise is raised above the band: look for the
	// turning point at which the most it is raised by is what was asked for.
	double low = 1e-4, high = std::numbers::pi * 0.95;
	for (int round = 0; round < 100; ++round) {
		const double mid = 0.5 * (low + high);
		if (highest(b, from_roots(butterworth_poles(order, mid))) > peak_gain) high = mid;
		else low = mid;
	}
	d.order = order;
	d.rate = dsd_rate;
	d.band_hz = band_hz;
	d.peak_gain = peak_gain;
	d.b = b;
	d.a = from_roots(butterworth_poles(order, low));
	return d;
}

double ModulatorDesign::noise_db(double hz) const {
	if (!valid()) return 0;
	return 20 * std::log10(std::max(value_at(b, a, 2 * std::numbers::pi * hz / rate), 1e-300));
}

DsdModulator::DsdModulator(const ModulatorDesign& design) : order_(design.order) {
	// With E the error of each bit, what goes into the decision is the sample plus W = (B/A - 1) E:
	//   w[n] = sum over k from 1 of (b[k] - a[k]) e[n-k] - a[k] w[n-k],   y[n] = x[n] + w[n].
	// It is kept in the form in which each sum is built up over the samples before it is due
	// (state k holds what is already known of w, k + 1 samples ahead): then only one addition
	// lies between one bit and the next, and the rest can be worked out side by side.
	for (unsigned k = 0; k < order_; ++k) {
		e_gain_[k] = design.b[k + 1] - design.a[k + 1];
		w_gain_[k] = -design.a[k + 1];
	}
}

void DsdModulator::reset() { std::fill(std::begin(ahead_), std::end(ahead_), 0.0); }

void DsdModulator::process(const double* in, size_t count, uint8_t* out, size_t out_step) {
	double ahead[kMaxOrder + 1];
	std::copy(std::begin(ahead_), std::end(ahead_), ahead);
	const double hold = kHold;
	uint64_t overloads = 0;
	for (size_t i = 0; i + 8 <= count; i += 8) {
		unsigned byte = 0;
		for (unsigned bit = 0; bit < 8; ++bit) {
			const double w = ahead[0];
			const double y = in[i + bit] + w;
			const double v = y >= 0 ? 1.0 : -1.0;
			double e = v - y;
			// Driven too hard: the error stays within what a modulator at work ever has, so that
			// it cannot feed on itself.
			if (e > hold || e < -hold) {
				e = e > 0 ? hold : -hold;
				++overloads;
			}
			// (Always eight states: those beyond the order have no gain and stay nothing.)
			for (unsigned k = 0; k < kMaxOrder; ++k) ahead[k] = ahead[k + 1] + e_gain_[k] * e + w_gain_[k] * w;
			byte = (byte << 1) | (y >= 0 ? 1u : 0u);
		}
		out[(i / 8) * out_step] = (uint8_t)byte;
	}
	std::copy(ahead, ahead + kMaxOrder + 1, std::begin(ahead_));
	overloads_ += overloads;
}

}  // namespace arietta
