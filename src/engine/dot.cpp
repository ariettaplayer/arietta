// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dot.h"

#include <cstring>

namespace arietta {

double dot_plain(const double* a, const double* b, size_t n) {
	double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
	size_t k = 0;
	for (; k + 4 <= n; k += 4) {
		s0 += a[k] * b[k];
		s1 += a[k + 1] * b[k + 1];
		s2 += a[k + 2] * b[k + 2];
		s3 += a[k + 3] * b[k + 3];
	}
	for (; k < n; ++k) s0 += a[k] * b[k];
	return (s0 + s1) + (s2 + s3);
}

namespace {

using Way = double (*)(const double*, const double*, size_t);

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#define ARIETTA_DOT_AVX2 1
// Four doubles in one register. Its alignment is a double's, so that the compiler never takes a
// place on the stack to be aligned to 32 bytes (on 64-bit Windows GCC does not align the stack
// so far, and an aligned move there faults).
typedef double Four __attribute__((vector_size(32), aligned(8)));

// The four sums as the four lanes of one register, in the order dot_plain() adds them. AVX2
// alone, not FMA: a fused multiply and add rounds once, and the result would not be the same.
__attribute__((target("avx2"))) double dot_avx2(const double* a, const double* b, size_t n) {
	Four s = {0, 0, 0, 0};
	size_t k = 0;
	for (; k + 4 <= n; k += 4) {
		Four x, y;
		std::memcpy(&x, a + k, sizeof x);
		std::memcpy(&y, b + k, sizeof y);
		s += x * y;
	}
	double s0 = s[0];
	for (; k < n; ++k) s0 += a[k] * b[k];
	return (s0 + s[1]) + (s[2] + s[3]);
}
#endif

Way choose() {
#ifdef ARIETTA_DOT_AVX2
	__builtin_cpu_init();   // (in case this runs before the constructor that would do it)
	if (__builtin_cpu_supports("avx2")) return dot_avx2;
#endif
	return dot_plain;
}

// Chosen at the first call (not as the program starts: another file's start-up could call first).
Way chosen() {
	static const Way way = choose();
	return way;
}

}  // namespace

double dot(const double* a, const double* b, size_t n) { return chosen()(a, b, n); }

const char* dot_way() { return chosen() == dot_plain ? "plain" : "AVX2"; }

}  // namespace arietta
