// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Equaliser profiles as Equalizer APO and AutoEq write them, and the filters made of them.
#include "engine/eq.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const EqProfile profile = parse_eq(fuzz::text(data, size));
	for (const EqBand& band : profile.bands) {
		double c[5];
		eq_coefficients(band, 44100, c);
	}
	// The curve is looked at on a fine grid for every filter: a profile has tens of them, not thousands.
	if (profile.bands.size() <= 64) profile.headroom_db(44100);
	format_eq(profile);
	return 0;
}
