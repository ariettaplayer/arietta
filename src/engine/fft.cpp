// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/fft.h"

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace arietta {

// How it is done: the samples are read as half as many complex numbers (even ones the real
// parts, odd ones the imaginary parts), those are transformed, and the spectrum of the real
// signal is put together from the result. That is half the work of transforming the samples as
// complex numbers with nothing in their imaginary parts.
//
// With E and O the transforms of the even and of the odd samples, Z = E + iO is what the
// half-size transform gives, and because E and O belong to real signals,
//   E[k] = (Z[k] + conj(Z[-k])) / 2,   O[k] = (Z[k] - conj(Z[-k])) / 2i,
// and the spectrum wanted is X[k] = E[k] + exp(-2 pi i k / n) O[k].

size_t RealFft::power_of_two_from(size_t n) {
	size_t p = 1;
	while (p < n) p <<= 1;
	return p;
}

RealFft::RealFft(size_t size) : n_(size), half_(size / 2) {
	if (!is_power_of_two(size) || size < 4) throw std::invalid_argument("a transform's length must be a power of two, 4 or more");
	const size_t m = half_;
	// Where each number goes before the butterflies: the place whose index is its own, read backwards in bits.
	size_t bits = 0;
	while ((size_t{1} << bits) < m) ++bits;
	for (size_t i = 0; i < m; ++i) {
		size_t r = 0;
		for (size_t b = 0; b < bits; ++b)
			if (i & (size_t{1} << b)) r |= size_t{1} << (bits - 1 - b);
		if (r > i) {
			swap_.push_back(i);
			swap_.push_back(r);
		}
	}
	turn_.resize(m);                    // m / 2 angles
	for (size_t k = 0; k < m / 2; ++k) {
		const double a = 2.0 * std::numbers::pi * (double)k / (double)m;
		turn_[2 * k] = std::cos(a);
		turn_[2 * k + 1] = -std::sin(a);
	}
	twist_.resize(2 * (m + 1));
	for (size_t k = 0; k <= m; ++k) {
		const double a = 2.0 * std::numbers::pi * (double)k / (double)n_;
		twist_[2 * k] = std::cos(a);
		twist_[2 * k + 1] = -std::sin(a);
	}
	work_.resize(n_);
}

void RealFft::transform(double* a) const {
	const size_t m = half_;
	for (size_t i = 0; i + 1 < swap_.size(); i += 2) {
		double* p = a + 2 * swap_[i];
		double* q = a + 2 * swap_[i + 1];
		std::swap(p[0], q[0]);
		std::swap(p[1], q[1]);
	}
	// The first round needs no multiplication.
	for (size_t i = 0; i < m; i += 2) {
		double* p = a + 2 * i;
		const double ur = p[0], ui = p[1], vr = p[2], vi = p[3];
		p[0] = ur + vr;
		p[1] = ui + vi;
		p[2] = ur - vr;
		p[3] = ui - vi;
	}
	for (size_t len = 4; len <= m; len <<= 1) {
		const size_t half = len / 2, step = m / len;
		for (size_t i = 0; i < m; i += len) {
			double* lo = a + 2 * i;
			double* hi = lo + 2 * half;
			const double* w = turn_.data();
			for (size_t j = 0; j < half; ++j, w += 2 * step) {
				const double xr = hi[2 * j], xi = hi[2 * j + 1];
				const double vr = xr * w[0] - xi * w[1], vi = xr * w[1] + xi * w[0];
				const double ur = lo[2 * j], ui = lo[2 * j + 1];
				lo[2 * j] = ur + vr;
				lo[2 * j + 1] = ui + vi;
				hi[2 * j] = ur - vr;
				hi[2 * j + 1] = ui - vi;
			}
		}
	}
}

void RealFft::forward(const double* signal, double* spectrum) {
	const size_t m = half_;
	double* z = work_.data();
	for (size_t i = 0; i < n_; ++i) z[i] = signal[i];
	transform(z);
	for (size_t k = 0; k <= m; ++k) {
		const size_t a = k == m ? 0 : k, b = k == 0 ? 0 : m - k;
		const double zr = z[2 * a], zi = z[2 * a + 1];          // Z[k]
		const double cr = z[2 * b], ci = -z[2 * b + 1];         // conj(Z[-k])
		const double er = 0.5 * (zr + cr), ei = 0.5 * (zi + ci);
		const double orr = 0.5 * (zi - ci), oi = -0.5 * (zr - cr);
		const double wr = twist_[2 * k], wi = twist_[2 * k + 1];
		spectrum[2 * k] = er + wr * orr - wi * oi;
		spectrum[2 * k + 1] = ei + wr * oi + wi * orr;
	}
}

void RealFft::inverse(const double* spectrum, double* signal) {
	const size_t m = half_;
	double* z = work_.data();
	// Z from X, with its imaginary parts turned round: the transform of that, turned round again,
	// is the way back.
	for (size_t k = 0; k < m; ++k) {
		const double xr = spectrum[2 * k], xi = spectrum[2 * k + 1];
		const double cr = spectrum[2 * (m - k)], ci = -spectrum[2 * (m - k) + 1];
		const double er = 0.5 * (xr + cr), ei = 0.5 * (xi + ci);
		const double dr = 0.5 * (xr - cr), di = 0.5 * (xi - ci);
		const double wr = twist_[2 * k], wi = -twist_[2 * k + 1];
		const double orr = dr * wr - di * wi, oi = dr * wi + di * wr;
		z[2 * k] = er - oi;
		z[2 * k + 1] = -(ei + orr);
	}
	transform(z);
	const double scale = 1.0 / (double)m;
	for (size_t i = 0; i < m; ++i) {
		signal[2 * i] = z[2 * i] * scale;
		signal[2 * i + 1] = -z[2 * i + 1] * scale;
	}
}

}  // namespace arietta
