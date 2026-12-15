// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The sum of the products of two rows of numbers, the inner loop of every filter of many taps.
#pragma once

#include <cstddef>

namespace arietta {

// a[0] * b[0] + ... + a[n - 1] * b[n - 1], as four sums side by side (each addition need not wait
// for the one before it), the sums of what is left over the last whole four going into the first,
// added up as (first + second) + (third + fourth). The same to the last bit on every processor:
// where the processor has AVX2 (chosen when the program starts), the four products and sums go
// in one instruction each, in the same order; the sums are never fused into one rounding.
double dot(const double* a, const double* b, size_t n);

// The same in plain C++, whatever the processor (for the tests).
double dot_plain(const double* a, const double* b, size_t n);

// How dot() works on this computer: "AVX2" or "plain".
const char* dot_way();

}  // namespace arietta
