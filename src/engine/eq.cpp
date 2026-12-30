// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/eq.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "engine/numbers.h"
#include "engine/tiny_numbers.h"

namespace arietta {

namespace {

constexpr double kPi = 3.14159265358979323846;
// What a filter in a profile may be: far beyond any that is used, and near enough that the numbers
// worked out from it hold (a Q of 1000 raises a low-pass by 60 dB where it turns).
constexpr double kMostDb = 60, kLeastQ = 0.001, kMostQ = 1000;

std::string upper(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = (char)std::toupper((unsigned char)c);
	return out;
}

std::vector<std::string> words_of(std::string_view line) {
	std::vector<std::string> out;
	size_t at = 0;
	while (at < line.size()) {
		while (at < line.size() && (line[at] == ' ' || line[at] == '\t' || line[at] == '\r' || line[at] == '\n')) ++at;
		const size_t start = at;
		while (at < line.size() && line[at] != ' ' && line[at] != '\t' && line[at] != '\r' && line[at] != '\n') ++at;
		if (at > start) out.emplace_back(line.substr(start, at - start));
	}
	return out;
}

// How this text writes its numbers: with a comma for the decimals (made on a computer that writes numbers so), or
// with a point, a comma then standing between the thousands. Gains, widths and the preamp tell, which are never in
// the thousands.
enum class Comma { Decimal, Thousands, Unknown };

// Without the spaces that do not break, which some write between the thousands.
std::string closed_up(std::string text) {
	for (const char* space : {"\xC2\xA0", "\xE2\x80\xAF", "\xE2\x80\x89"})
		for (size_t at; (at = text.find(space)) != std::string::npos;) text.erase(at, std::strlen(space));
	return text;
}

bool number_of(std::string text, double& value, Comma comma = Comma::Decimal) {
	text = closed_up(std::move(text));
	const size_t point = text.find('.'), first = text.find(','), last = text.rfind(',');
	bool thousands = false;
	if (first != std::string::npos) {
		size_t digits = 0;
		while (last + 1 + digits < text.size() && std::isdigit((unsigned char)text[last + 1 + digits])) ++digits;
		const bool could_be = digits == 3 && (point == std::string::npos || point == last + 4);
		thousands = could_be && (point != std::string::npos || first != last || comma == Comma::Thousands);
		if (could_be && !thousands && comma == Comma::Unknown) {
			// Nothing tells: as thousands, unless that is no frequency anybody hears ("63,500").
			std::string whole = text;
			std::erase(whole, ',');
			thousands = parse_number(whole, 0) <= 22000;
		}
	}
	if (thousands) std::erase(text, ',');
	else std::replace(text.begin(), text.end(), ',', '.');
	size_t used = 0;
	value = parse_number(text, 0, &used);
	// ("1000Hz", "-3dB": a unit may stand right behind it. Anything else is a number read in part.)
	return used > 0 && std::all_of(text.begin() + (ptrdiff_t)used, text.end(), [](unsigned char c) { return std::isalpha(c); });
}

// Where a filter's line says that it is on ("Filter 3: ON PK ...", the number optional): the place of that word. 0: it is
// no filter's, or one that is switched off.
size_t switched_on(const std::vector<std::string>& words) {
	if (words.empty() || upper(words[0]).rfind("FILTER", 0) != 0) return 0;
	for (size_t w = 1; w + 1 < words.size(); ++w) {
		const std::string word = upper(words[w]);
		if (word == "ON") return w;
		if (word == "OFF") return 0;
	}
	return 0;
}

// Whether a line says something of the profile: its level or a filter that is on. A comment (what another program wrote
// there) or a filter that is off tells nothing, not even how the others write their numbers.
bool counts(const std::vector<std::string>& words) { return !words.empty() && (upper(words[0]) == "PREAMP:" || switched_on(words) > 0); }

Comma comma_in(std::string_view text) {
	size_t commas = 0, points = 0;
	for (size_t at = 0; at < text.size();) {
		const size_t end = std::min(text.find('\n', at), text.size());
		const std::vector<std::string> words = words_of(text.substr(at, end - at));
		at = end + 1;
		if (!counts(words)) continue;
		std::string before;
		for (const std::string& word : words) {
			if (before == "GAIN" || before == "Q" || before == "PREAMP:" || before == "OCT") {
				commas += word.find(',') != std::string::npos;
				points += word.find('.') != std::string::npos;
			}
			before = upper(word);
		}
	}
	return commas > points ? Comma::Decimal : points > 0 ? Comma::Thousands : Comma::Unknown;
}

// The magnitude of one filter at a frequency, in dB.
double section_db(const double c[5], double hz, uint32_t rate) {
	const double w = 2 * kPi * hz / rate;
	const double up_re = c[0] + c[1] * std::cos(w) + c[2] * std::cos(2 * w), up_im = -c[1] * std::sin(w) - c[2] * std::sin(2 * w);
	const double down_re = 1 + c[3] * std::cos(w) + c[4] * std::cos(2 * w), down_im = -c[3] * std::sin(w) - c[4] * std::sin(2 * w);
	const double power = (up_re * up_re + up_im * up_im) / (down_re * down_re + down_im * down_im);
	return power > 0 ? 10 * std::log10(power) : -300.0;
}

}  // namespace

bool eq_coefficients(const EqBand& band, uint32_t rate, double out[5]) {
	if (rate == 0 || band.hz <= 0 || band.hz >= rate / 2.0 || band.q <= 0) return false;
	const double a = std::pow(10.0, band.gain_db / 40.0);
	const double w0 = 2 * kPi * band.hz / rate, cosw = std::cos(w0), alpha = std::sin(w0) / (2 * band.q);
	double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
	switch (band.kind) {
	case EqBand::Kind::Peak:
		b0 = 1 + alpha * a;
		b1 = -2 * cosw;
		b2 = 1 - alpha * a;
		a0 = 1 + alpha / a;
		a1 = -2 * cosw;
		a2 = 1 - alpha / a;
		break;
	case EqBand::Kind::LowShelf: {
		const double root = 2 * std::sqrt(a) * alpha;
		b0 = a * ((a + 1) - (a - 1) * cosw + root);
		b1 = 2 * a * ((a - 1) - (a + 1) * cosw);
		b2 = a * ((a + 1) - (a - 1) * cosw - root);
		a0 = (a + 1) + (a - 1) * cosw + root;
		a1 = -2 * ((a - 1) + (a + 1) * cosw);
		a2 = (a + 1) + (a - 1) * cosw - root;
		break;
	}
	case EqBand::Kind::HighShelf: {
		const double root = 2 * std::sqrt(a) * alpha;
		b0 = a * ((a + 1) + (a - 1) * cosw + root);
		b1 = -2 * a * ((a - 1) + (a + 1) * cosw);
		b2 = a * ((a + 1) + (a - 1) * cosw - root);
		a0 = (a + 1) - (a - 1) * cosw + root;
		a1 = 2 * ((a - 1) - (a + 1) * cosw);
		a2 = (a + 1) - (a - 1) * cosw - root;
		break;
	}
	case EqBand::Kind::LowPass:
		b0 = (1 - cosw) / 2;
		b1 = 1 - cosw;
		b2 = (1 - cosw) / 2;
		a0 = 1 + alpha;
		a1 = -2 * cosw;
		a2 = 1 - alpha;
		break;
	case EqBand::Kind::HighPass:
		b0 = (1 + cosw) / 2;
		b1 = -(1 + cosw);
		b2 = (1 + cosw) / 2;
		a0 = 1 + alpha;
		a1 = -2 * cosw;
		a2 = 1 - alpha;
		break;
	case EqBand::Kind::Notch:
		b0 = 1;
		b1 = -2 * cosw;
		b2 = 1;
		a0 = 1 + alpha;
		a1 = -2 * cosw;
		a2 = 1 - alpha;
		break;
	case EqBand::Kind::BandPass:
		b0 = alpha;
		b1 = 0;
		b2 = -alpha;
		a0 = 1 + alpha;
		a1 = -2 * cosw;
		a2 = 1 - alpha;
		break;
	case EqBand::Kind::AllPass:
		b0 = 1 - alpha;
		b1 = -2 * cosw;
		b2 = 1 + alpha;
		a0 = 1 + alpha;
		a1 = -2 * cosw;
		a2 = 1 - alpha;
		break;
	}
	out[0] = b0 / a0;
	out[1] = b1 / a0;
	out[2] = b2 / a0;
	out[3] = a1 / a0;
	out[4] = a2 / a0;
	return true;
}

double EqProfile::response_db(double hz, uint32_t rate) const {
	double db = 0;
	for (const EqBand& band : bands) {
		double c[5];
		if (eq_coefficients(band, rate, c)) db += section_db(c, hz, rate);
	}
	return db;
}

double EqProfile::highest_db(uint32_t rate) const {
	// Looked for at 1/48 of an octave from 10 Hz to half the sample rate: a bell narrower than
	// that would have a Q in the hundreds.
	double highest = 0;
	const double top = rate / 2.0;
	for (double hz = 10.0; hz < top; hz *= std::pow(2.0, 1.0 / 48.0)) highest = std::max(highest, response_db(hz, rate));
	for (const EqBand& band : bands)
		if (band.hz < top) highest = std::max(highest, response_db(band.hz, rate));
	return highest;
}

double EqProfile::headroom_db(uint32_t rate) const { return std::min(preamp_db, -highest_db(rate)); }

namespace {
constexpr const char* kOneSide = "it has filters or a level for one side alone (\"Channel:\"), and a profile here is for both alike";
}

EqProfile parse_eq(std::string_view text, const std::string& name) {
	EqProfile profile;
	profile.name = name;
	if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
	const Comma comma = comma_in(text);
	bool one_side = false;                                  // what follows is for some channels only
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string_view::npos) end = text.size();
		const std::vector<std::string> words = words_of(text.substr(at, end - at));
		at = end + 1;
		if (words.empty() || words[0][0] == '#') continue;
		const std::string first = upper(words[0]);
		if (first == "PREAMP:" && words.size() >= 2) {
			double db;
			if (!number_of(words[1], db) || db < -kMostDb) continue;
			if (!one_side) profile.preamp_db = std::min(db, 0.0);      // lower, never higher: higher is what clips
			else if (db != 0) profile.refused = kOneSide;              // (a balance, which one level for both would lose)
			continue;
		}
		// "Channel: L": what follows is for that side alone, until another such line. Taken for both, each side would have
		// the other's correction on top of its own.
		if (first == "CHANNEL:") {
			bool left = false, right = false;
			for (size_t i = 1; i < words.size(); ++i) {
				const std::string side = upper(words[i]);
				left = left || side == "ALL" || side == "L" || side == "1";
				right = right || side == "ALL" || side == "R" || side == "2";
			}
			one_side = !(left && right);
			continue;
		}
		// "Filter 3: ON PK Fc 1000 Hz Gain -2.5 dB Q 1.41"
		const size_t w = switched_on(words);
		if (w == 0) continue;
		const std::string kind = upper(words[w + 1]);
		if (one_side) profile.refused = kOneSide;
		EqBand band;
		bool known = true, needs_gain = false;
		if (kind == "PK" || kind == "PEQ") {
			band.kind = EqBand::Kind::Peak;
			needs_gain = true;
		} else if (kind == "LSC" || kind == "LS") {
			band.kind = EqBand::Kind::LowShelf;
			needs_gain = true;
		} else if (kind == "HSC" || kind == "HS") {
			band.kind = EqBand::Kind::HighShelf;
			needs_gain = true;
		} else if (kind == "LP" || kind == "LPQ") {
			band.kind = EqBand::Kind::LowPass;
		} else if (kind == "HP" || kind == "HPQ") {
			band.kind = EqBand::Kind::HighPass;
		} else if (kind == "NO") {
			band.kind = EqBand::Kind::Notch;
			band.q = 30.0;                               // as narrow as those programs make it when no Q is given
		} else if (kind == "BP") {
			band.kind = EqBand::Kind::BandPass;
		} else if (kind == "AP") {
			band.kind = EqBand::Kind::AllPass;
		} else {
			known = false;
		}
		// A shelf given by a slope ("LS 6dB", "HS 12 dB", "LSC 10.8 dB"): Equalizer APO's reference
		// names these but gives no formula for them, so they are counted, not guessed at.
		bool sloped = false;
		if ((band.kind == EqBand::Kind::LowShelf || band.kind == EqBand::Kind::HighShelf) && known && w + 2 < words.size()) {
			std::string after = upper(words[w + 2]);
			if (after.size() > 2 && after.ends_with("DB")) after.resize(after.size() - 2);
			double slope;
			sloped = number_of(after, slope);
		}
		bool has_hz = false, has_gain = false, unreadable = false;
		for (size_t i = w + 2; i + 1 < words.size(); ++i) {
			const std::string key = upper(words[i]);
			double value;
			// "BW Oct 0.1667": the bell's width in octaves, the cookbook's bandwidth.
			if (key == "BW" && i + 2 < words.size() && upper(words[i + 1]) == "OCT") {
				if (!number_of(words[i + 2], value)) unreadable = true;
				else band.q = value > 0 && value < 64 ? std::sqrt(std::pow(2.0, value)) / (std::pow(2.0, value) - 1) : 0.0;
				continue;
			}
			if (!number_of(words[i + 1], value, key == "FC" ? comma : Comma::Decimal)) {
				// A value that is there and cannot be read: not what stands for one that is not there.
				if (key == "FC" || key == "GAIN" || key == "Q") unreadable = true;
				continue;
			}
			if (key == "FC") {
				band.hz = value;
				has_hz = true;
			} else if (key == "GAIN") {
				band.gain_db = value;
				has_gain = true;
			} else if (key == "Q") {
				band.q = value;
			}
		}
		// A shelf given as a slope, a kind this does not know, a value that is no number or beyond any
		// filter's: counted, not guessed at.
		if (!known || sloped || unreadable || !has_hz || band.hz <= 0 || !(band.q >= kLeastQ && band.q <= kMostQ) || std::fabs(band.gain_db) > kMostDb || (needs_gain && !has_gain)) {
			++profile.passed_over;
			continue;
		}
		// (One with no gain does nothing, and is kept all the same: it is a filter of the profile,
		// there to be given a gain by whoever changes the profile.)
		profile.bands.push_back(band);
	}
	if (!profile.refused.empty()) {
		profile.bands.clear();
		profile.preamp_db = 0;
	}
	return profile;
}

bool read_eq(const std::string& path, EqProfile& profile, std::string* error) {
	profile = EqProfile{};
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) {
		if (error) *error = "cannot read " + path;
		return false;
	}
	std::string all;
	char buffer[16384];
	size_t n;
	constexpr size_t kMostText = 1u << 20;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && all.size() <= kMostText) all.append(buffer, n);
	const bool whole = std::ferror(f) == 0 && all.size() <= kMostText;       // (some of its filters are another profile)
	std::fclose(f);
	if (!whole) {
		if (error) *error = path + (all.size() > kMostText ? " is longer than any equaliser profile" : " could not be read");
		return false;
	}
	// Named after its file; the files of that one project are all called alike and lie in a
	// folder named after the headphone.
	std::filesystem::path file(path);
	std::string name = file.stem().generic_string();
	const std::string ending = " ParametricEQ";
	if (name.size() > ending.size() && name.compare(name.size() - ending.size(), ending.size(), ending) == 0) name.resize(name.size() - ending.size());
	else if (name == "ParametricEQ" && file.has_parent_path()) name = file.parent_path().filename().generic_string();
	profile = parse_eq(all, name);
	if (!profile.refused.empty()) {
		if (error) *error = path + " cannot be used: " + profile.refused;
		return false;
	}
	if (profile.empty()) {
		if (error) *error = "no filters in " + path + " (the text files of Equalizer APO and AutoEq are what is read: lines like \"Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4\")";
		return false;
	}
	return true;
}

std::string format_eq(const EqProfile& profile) {
	std::string out;
	if (profile.preamp_db != 0) out += "Preamp: " + plain_number(profile.preamp_db, 2) + " dB\n";
	int number = 0;
	for (const EqBand& b : profile.bands) {
		const char* kind = b.kind == EqBand::Kind::Peak ? "PK" : b.kind == EqBand::Kind::LowShelf ? "LSC" : b.kind == EqBand::Kind::HighShelf ? "HSC"
		                   : b.kind == EqBand::Kind::LowPass ? "LPQ" : b.kind == EqBand::Kind::HighPass ? "HPQ" : b.kind == EqBand::Kind::Notch ? "NO"
		                   : b.kind == EqBand::Kind::BandPass ? "BP" : "AP";
		const bool gain = b.kind == EqBand::Kind::Peak || b.kind == EqBand::Kind::LowShelf || b.kind == EqBand::Kind::HighShelf;
		out += "Filter " + std::to_string(++number) + ": ON " + kind + " Fc " + plain_number(b.hz, 2) + " Hz" + (gain ? " Gain " + plain_number(b.gain_db, 2) + " dB" : "") + " Q " +
		       plain_number(b.q, 4) + "\n";
	}
	return out;
}

bool EqBand::idle() const {
	return (kind == Kind::Peak || kind == Kind::LowShelf || kind == Kind::HighShelf) && gain_db == 0;
}

bool EqProfile::idle() const {
	for (const EqBand& b : bands)
		if (!b.idle()) return false;
	return true;
}

Equaliser::Equaliser(const EqProfile& profile, uint32_t rate, uint32_t channels) : channels_(channels) {
	for (const EqBand& band : profile.bands) {
		if (band.idle()) continue;                           // nothing to work out for it
		double c[5];
		if (eq_coefficients(band, rate, c)) sections_.push_back({c[0], c[1], c[2], c[3], c[4]});
	}
	state_.assign(sections_.size() * channels_ * 2, 0.0);
	headroom_db_ = profile.headroom_db(rate);
	gain_ = std::pow(10.0, headroom_db_ / 20.0);
}

void Equaliser::reset() { std::fill(state_.begin(), state_.end(), 0.0); }

void Equaliser::process(double* samples, size_t frames) {
	const TinyAsZero tiny;
	// Lowered first, so that nothing in between goes over full scale either; then filter by filter
	// (transposed direct form II, in double precision: the sum of what the filters add in rounding
	// lies far below what any converter resolves).
	for (size_t f = 0; f < frames; ++f)
		for (uint32_t c = 0; c < channels_; ++c) {
			double x = samples[f * channels_ + c] * gain_;
			double* s = state_.data() + (size_t)c * sections_.size() * 2;
			for (const Section& k : sections_) {
				const double y = k.b0 * x + s[0];
				s[0] = k.b1 * x - k.a1 * y + s[1];
				s[1] = k.b2 * x - k.a2 * y;
				x = y;
				s += 2;
			}
			samples[f * channels_ + c] = x;
		}
}

}  // namespace arietta
