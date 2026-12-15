// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#include <xmmintrin.h>
#define ARIETTA_TINY_X86 1
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
#define ARIETTA_TINY_ARM 1
#endif

namespace arietta {

// While one of these lives, the thread's arithmetic takes numbers below the smallest normal one
// (subnormal: below 2.2e-308 in double, 1.2e-38 in float) for zero, as operands and as results
// (x86: DAZ and FTZ in MXCSR; 64-bit ARM: FZ in FPCR). A filter that feeds back on itself decays
// through such numbers after the music stops, and many processors work them out tens to hundreds of
// times slower than others (an equaliser of ten filters took up to 2.3 times as long a second, and
// a fifth more for as long as the silence lasted, on the one measured here). They lie more than
// 1,800 dB below full scale: nothing that is heard or measured changes. Made at the top of each such
// filter's block, so that whoever calls it (the player, the converter, the loudness measurement, a
// test) gets the same samples. Its end puts the thread's settings back as they were and keeps what
// the flags say happened meanwhile. Elsewhere (other processors) it does nothing.
class TinyAsZero {
public:
	TinyAsZero() {
#if defined(ARIETTA_TINY_X86)
		was_ = _mm_getcsr();
		_mm_setcsr(was_ | kFlushToZero | kDenormalsAreZero);
#elif defined(ARIETTA_TINY_ARM)
		asm volatile("mrs %0, fpcr" : "=r"(was_));
		asm volatile("msr fpcr, %0" : : "r"(was_ | kFlushToZero));
#endif
	}
	~TinyAsZero() {
#if defined(ARIETTA_TINY_X86)
		_mm_setcsr((_mm_getcsr() & kFlags) | (was_ & ~kFlags));
#elif defined(ARIETTA_TINY_ARM)
		asm volatile("msr fpcr, %0" : : "r"(was_));
#endif
	}
	TinyAsZero(const TinyAsZero&) = delete;
	TinyAsZero& operator=(const TinyAsZero&) = delete;

private:
#if defined(ARIETTA_TINY_X86)
	static constexpr unsigned kFlushToZero = 0x8000, kDenormalsAreZero = 0x0040, kFlags = 0x003F;
	unsigned was_ = 0;
#elif defined(ARIETTA_TINY_ARM)
	static constexpr uint64_t kFlushToZero = uint64_t{1} << 24;
	uint64_t was_ = 0;
#endif
};

}  // namespace arietta
