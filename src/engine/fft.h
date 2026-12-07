// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Fourier transform of real signals, in double precision, for lengths that are powers of two.
// It is what makes long filters affordable (see convolver.h): a filter of a hundred thousand
// points, applied sample by sample, would be a hundred thousand multiplications per sample.
//
// A spectrum is kept as pairs of numbers (real part, imaginary part) for the frequencies 0 to
// half the sample rate: size() / 2 + 1 pairs.
#include <cstddef>
#include <vector>

namespace arietta {

class RealFft {
public:
	// `size`: the number of samples, a power of two, at least 4.
	explicit RealFft(size_t size);
	size_t size() const { return n_; }
	size_t bins() const { return n_ / 2 + 1; }

	// `signal`: size() samples. `spectrum`: bins() pairs.
	void forward(const double* signal, double* spectrum);
	// The way back, to the same scale: inverse(forward(x)) is x.
	void inverse(const double* spectrum, double* signal);

	static bool is_power_of_two(size_t n) { return n != 0 && (n & (n - 1)) == 0; }
	static size_t power_of_two_from(size_t n);      // the smallest one that is not below n

private:
	void transform(double* pairs) const;            // the complex transform of half the size, in place

	size_t n_, half_;
	std::vector<size_t> swap_;                      // pairs of places that change seats before the transform
	std::vector<double> turn_;                      // cos and -sin of the angles of the half-size transform
	std::vector<double> twist_;                     // cos and -sin of the angles between the two halves
	std::vector<double> work_;
};

}  // namespace arietta
