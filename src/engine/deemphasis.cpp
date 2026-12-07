// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/deemphasis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <map>
#include <mutex>
#include <vector>

namespace arietta {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kT1 = 50e-6, kT2 = 15e-6;   // the standard's time constants

// A high shelf after the well-known cookbook formulas (unity at the bottom, `gain_db` at the top,
// `q` for the slope), for the fit.
Biquad shelf(double rate, double f0, double gain_db, double q) {
	const double A = std::pow(10.0, gain_db / 40.0), w0 = 2 * kPi * f0 / rate, alpha = std::sin(w0) / (2 * q), c = std::cos(w0);
	const double sa = 2 * std::sqrt(A) * alpha;
	const double a0 = (A + 1) - (A - 1) * c + sa;
	Biquad f;
	f.b0 = A * ((A + 1) + (A - 1) * c + sa) / a0;
	f.b1 = -2 * A * ((A - 1) + (A + 1) * c) / a0;
	f.b2 = A * ((A + 1) + (A - 1) * c - sa) / a0;
	f.a1 = 2 * ((A - 1) - (A + 1) * c) / a0;
	f.a2 = ((A + 1) - (A - 1) * c - sa) / a0;
	return f;
}

bool stable(const Biquad& f) { return std::fabs(f.a2) < 1.0 && std::fabs(f.a1) < 1.0 + f.a2; }

struct Fit {
	uint32_t rate;
	std::vector<double> hz, want;
	double worst(const std::array<double, 3>& p) const {
		if (!(p[0] > 100 && p[0] < 0.49 * rate && p[2] > 0.05 && p[2] < 5 && p[1] < 0 && p[1] > -20)) return 1e9;
		const Biquad f = shelf(rate, p[0], p[1], p[2]);
		if (!stable(f)) return 1e9;
		double most = 0;
		for (size_t i = 0; i < hz.size(); ++i) most = std::max(most, std::fabs(biquad_db(f, hz[i], rate) - want[i]));
		return most;
	}
};

// Nelder and Mead's simplex search for the least worst error.
std::array<double, 3> search(const Fit& fit, std::array<double, 3> start, double& best) {
	std::array<std::array<double, 3>, 4> p;
	std::array<double, 4> v;
	const std::array<double, 3> step = {start[0] * 0.2, 1.0, start[2] * 0.2};
	for (int i = 0; i < 4; ++i) {
		p[i] = start;
		if (i > 0) p[i][i - 1] += step[i - 1];
		v[i] = fit.worst(p[i]);
	}
	for (int iteration = 0; iteration < 3000; ++iteration) {
		std::array<int, 4> order = {0, 1, 2, 3};
		std::sort(order.begin(), order.end(), [&](int a, int b) { return v[a] < v[b]; });
		const int lo = order[0], hi = order[3], second = order[2];
		if (v[hi] - v[lo] < 1e-9 && iteration > 50) break;
		std::array<double, 3> centre{};
		for (int i = 0; i < 4; ++i)
			if (i != hi)
				for (int k = 0; k < 3; ++k) centre[k] += p[i][k] / 3;
		const auto along = [&](double t) {
			std::array<double, 3> q;
			for (int k = 0; k < 3; ++k) q[k] = centre[k] + t * (p[hi][k] - centre[k]);
			return q;
		};
		const std::array<double, 3> r = along(-1);
		const double vr = fit.worst(r);
		if (vr < v[lo]) {
			const std::array<double, 3> e = along(-2);
			const double ve = fit.worst(e);
			if (ve < vr) p[hi] = e, v[hi] = ve;
			else p[hi] = r, v[hi] = vr;
		} else if (vr < v[second]) {
			p[hi] = r, v[hi] = vr;
		} else {
			const std::array<double, 3> c = along(vr < v[hi] ? -0.5 : 0.5);
			const double vc = fit.worst(c);
			if (vc < std::min(vr, v[hi])) p[hi] = c, v[hi] = vc;
			else
				for (int i = 0; i < 4; ++i)
					if (i != lo) {
						for (int k = 0; k < 3; ++k) p[i][k] = p[lo][k] + 0.5 * (p[i][k] - p[lo][k]);
						v[i] = fit.worst(p[i]);
					}
		}
	}
	int lo = 0;
	for (int i = 1; i < 4; ++i)
		if (v[i] < v[lo]) lo = i;
	best = v[lo];
	return p[lo];
}

struct Kept {
	Biquad filter;
	bool valid = false;
	double worst = 0;
};

}  // namespace

double deemphasis_curve_db(double hz) {
	const double w = 2 * kPi * hz;
	return 10.0 * std::log10((1 + w * w * kT2 * kT2) / (1 + w * w * kT1 * kT1));
}

double biquad_db(const Biquad& f, double hz, uint32_t rate) {
	const std::complex<double> z1 = std::polar(1.0, -2 * kPi * hz / rate);
	const std::complex<double> h = (f.b0 + f.b1 * z1 + f.b2 * z1 * z1) / (1.0 + f.a1 * z1 + f.a2 * z1 * z1);
	return 20.0 * std::log10(std::max(std::abs(h), 1e-300));
}

Biquad deemphasis_filter(uint32_t rate, bool* valid, double* worst_db) {
	static std::mutex mutex;
	static std::map<uint32_t, Kept> kept;
	std::lock_guard lock(mutex);
	auto it = kept.find(rate);
	if (it == kept.end()) {
		Kept k;
		if (rate >= 32000) {
			Fit fit{rate, {}, {}};
			const double top = std::min(20000.0, 0.45 * rate);
			for (int i = 0; i < 300; ++i) {
				fit.hz.push_back(10.0 * std::pow(top / 10.0, i / 299.0));
				fit.want.push_back(deemphasis_curve_db(fit.hz.back()));
			}
			// Started from where the fit lies at 44.1 kHz and from two places around it.
			double best = 1e9;
			std::array<double, 3> found{};
			for (const std::array<double, 3>& start : {std::array<double, 3>{5300, -9.5, 0.47}, std::array<double, 3>{4000, -8, 0.6}, std::array<double, 3>{6500, -11, 0.4}}) {
				double worst = 0;
				const std::array<double, 3> p = search(fit, start, worst);
				if (worst < best) best = worst, found = p;
			}
			if (best < 0.5) {
				k.filter = shelf(rate, found[0], found[1], found[2]);
				k.valid = true;
				k.worst = best;
			}
		}
		it = kept.emplace(rate, k).first;
	}
	if (valid) *valid = it->second.valid;
	if (worst_db) *worst_db = it->second.worst;
	return it->second.filter;
}

}  // namespace arietta
