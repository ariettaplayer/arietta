// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Undoing pre-emphasis. Some CDs (mostly of the 1980s) and digital tapes were mastered with a
// treble boost that the player is to take out again: the disc says so in its table of contents,
// and a rip's cue sheet says "FLAGS PRE" for such a track. The curve is fixed by the CD standard
// (IEC 60908): a shelf with time constants of 50 and 15 microseconds, flat at the bottom and
// 10.5 dB down at the top (corners at 3.18 and 10.6 kHz). Played without it, such a disc has up to
// 10 dB too much treble.
//
// The analogue curve cannot be made exactly with a digital filter of a few terms (the bilinear
// transform is 0.9 dB off at 20 kHz at 44.1 kHz), so a high shelf (two poles, two zeros) is fitted
// to its level response when a stream needs it: within 0.06 dB from 10 Hz to 20 kHz (or 45 % of
// the rate below 44.1 kHz) at every rate from 32 kHz up. Its phase is that of a minimum-phase
// filter with that response, a few degrees from the analogue one in the middle of the band.
#include <cstdint>

namespace arietta {

struct Biquad {
	double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;   // y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2
};

// The level of the analogue de-emphasis curve at `hz`, in dB (0 at the bottom).
double deemphasis_curve_db(double hz);
// The filter for a sample rate (32 kHz and up; below that, none: `valid` false). Worked out once
// per rate and kept. `worst_db`: how far its level is from the curve at most, over the band fitted.
Biquad deemphasis_filter(uint32_t rate, bool* valid = nullptr, double* worst_db = nullptr);
// Its level at `hz`, in dB.
double biquad_db(const Biquad& f, double hz, uint32_t rate);

}  // namespace arietta
