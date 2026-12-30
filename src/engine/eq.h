// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A parametric equaliser: a handful of filters, each of which raises or lowers a region of the
// frequencies (a bell around a frequency, a shelf below or above one) or cuts one off. It is what
// correction curves for headphones and loudspeakers are made of.
//
// A set of filters is a profile. Profiles are read from the text files other programs use and
// the AutoEq project publishes for some thousands of headphones ("ParametricEQ.txt"):
//
//   Preamp: -6.1 dB
//   Filter 1: ON PK Fc 105 Hz Gain -2.5 dB Q 0.70
//   Filter 2: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70
//   Filter 3: ON HSC Fc 10000 Hz Gain -4.0 dB Q 0.70
//
// Kinds: PK (bell), LSC and LS (low shelf), HSC and HS (high shelf), LP and LPQ (low-pass), HP and
// HPQ (high-pass), NO (notch), BP (band-pass), AP (all-pass). The filters are the well-known
// "cookbook" ones, as those programs use them, so that a profile does here what it does there.
//
// What a filter raises may clip: a profile is therefore played lower by as much as its curve
// rises above the line at its highest point ("preamp"), by the profile's own figure or by what
// its curve needs, whichever is more.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace arietta {

struct EqBand {
	enum class Kind { Peak, LowShelf, HighShelf, LowPass, HighPass, Notch, BandPass, AllPass } kind = Kind::Peak;
	double hz = 1000;
	double gain_db = 0;                // for Peak and the shelves
	double q = 0.7071067811865476;
	// A bell or a shelf with no gain: it changes nothing.
	bool idle() const;
};

struct EqProfile {
	std::string name;
	double preamp_db = 0;              // as the profile states it; 0: it states none
	std::vector<EqBand> bands;
	std::string refused;               // why the text is not taken as a profile, where it is not one for both sides alike
	int passed_over = 0;               // lines of the file that looked like filters and could not be taken for one: of no kind known here, or with a value that is no number or beyond any filter's

	bool empty() const { return bands.empty(); }
	// No filter in it changes anything (none at all, or none with a gain): audio need not go through it.
	bool idle() const;
	// How far the curve rises above the line at its highest point, in dB (0 if it never does), at a sample rate.
	double highest_db(uint32_t rate) const;
	// What it is played lower by, so that what it raises cannot clip: the profile's own figure, or
	// what the curve needs, whichever is more. In dB, 0 or below.
	double headroom_db(uint32_t rate) const;
	// The curve at a frequency, in dB, without the lowering.
	double response_db(double hz, uint32_t rate) const;
};

// Reads the text of a profile. Lines that are not filters are passed over; an empty profile is
// what comes of text that holds none.
EqProfile parse_eq(std::string_view text, const std::string& name = "");
bool read_eq(const std::string& path, EqProfile& profile, std::string* error = nullptr);
// The same text again, for keeping a profile.
std::string format_eq(const EqProfile& profile);

// One filter as five numbers for a sample rate: b0, b1, b2, a1, a2 (a0 is 1). False if the
// filter lies at or above half the sample rate: it would act only on what the audio does not hold.
bool eq_coefficients(const EqBand& band, uint32_t rate, double out[5]);

// The filters at work on audio. One per stream.
class Equaliser {
public:
	Equaliser(const EqProfile& profile, uint32_t rate, uint32_t channels);
	// Interleaved samples, in place.
	void process(double* samples, size_t frames);
	void reset();
	size_t bands() const { return sections_.size(); }
	double headroom_db() const { return headroom_db_; }

private:
	struct Section {
		double b0, b1, b2, a1, a2;
	};
	uint32_t channels_;
	std::vector<Section> sections_;
	std::vector<double> state_;        // two per section and channel
	double gain_ = 1.0, headroom_db_ = 0;
};

}  // namespace arietta
