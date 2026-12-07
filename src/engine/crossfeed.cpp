// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/crossfeed.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "engine/numbers.h"

namespace arietta {

double CrossfeedSetting::share() const {
	// (1 - g) / g is the level difference between the ears.
	return on() ? 1.0 / (1.0 + std::pow(10.0, db / 20.0)) : 0.0;
}

double CrossfeedSetting::delay_seconds() const {
	return on() ? 1.0 / (2.0 * std::numbers::pi * hz * (1.0 - share())) : 0.0;
}

double CrossfeedSetting::across(double tone_hz) const {
	if (!on()) return 0;
	const double x = tone_hz / hz;
	return share() / std::sqrt(1.0 + x * x);
}

double CrossfeedSetting::direct(double tone_hz) const {
	if (!on()) return 1;
	const double x = tone_hz / hz, g = share();
	return std::sqrt(((1.0 - g) * (1.0 - g) + x * x) / (1.0 + x * x));
}

double CrossfeedSetting::highest_gain() const {
	if (!on()) return 1;
	// One ear gets (1 - C) of its own channel and C of the other; if a tone is in both, out of
	// step in the worst way, the two add up to |1 - C| + |C|. Looked for over the frequencies.
	double highest = 1;
	for (int i = -300; i <= 300; ++i) {
		const double tone = hz * std::pow(10.0, i / 100.0);
		highest = std::max(highest, direct(tone) + across(tone));
	}
	return highest;
}

CrossfeedSetting crossfeed_preset(const std::string& name) {
	if (name == "light") return {650, 9.5, name};
	if (name == "medium") return {700, 6.0, name};
	if (name == "strong") return {700, 4.5, name};
	return {};
}

bool parse_crossfeed(const std::string& text, CrossfeedSetting& setting) {
	if (text == "off" || text == "none") {
		setting = {};
		return true;
	}
	if (const CrossfeedSetting preset = crossfeed_preset(text); preset.on()) {
		setting = preset;
		return true;
	}
	const size_t comma = text.find(',');
	if (comma == std::string::npos) return false;
	size_t used_hz = 0, used_db = 0;
	const std::string first = text.substr(0, comma), second = text.substr(comma + 1);
	const double hz = parse_number(first, 0, &used_hz), db = parse_number(second, 0, &used_db);
	if (used_hz != first.size() || used_db != second.size() || first.empty() || second.empty()) return false;
	if (hz < 300 || hz > 2000 || db < 1 || db > 20) return false;
	setting = {hz, db, {}};
	return true;
}

Crossfeed::Crossfeed(const CrossfeedSetting& setting, uint32_t rate) {
	if (!setting.on() || rate == 0) return;
	// The low-pass of first order, brought to the sample rate so that its turning point is where
	// it is asked for at any rate: y[n] = b (x[n] + x[n-1]) - a y[n-1], gain g at the bottom.
	const double k = std::tan(std::numbers::pi * std::min(setting.hz, rate * 0.45) / rate);
	b_ = setting.share() * k / (1.0 + k);
	a_ = (k - 1.0) / (k + 1.0);
	const double highest = setting.highest_gain();
	gain_ = 1.0 / highest;
	lowered_db_ = -20.0 * std::log10(highest);
}

void Crossfeed::process(double* samples, size_t frames) {
	double x1 = x1_, y1 = y1_;
	for (size_t i = 0; i < frames; ++i) {
		const double left = samples[2 * i], right = samples[2 * i + 1];
		const double x = right - left;
		const double y = b_ * (x + x1) - a_ * y1;
		x1 = x;
		y1 = y;
		samples[2 * i] = (left + y) * gain_;
		samples[2 * i + 1] = (right - y) * gain_;
	}
	// A value too small to matter would otherwise be carried along for ever, at a cost on some processors.
	if (std::fabs(y1) < 1e-300) y1 = 0;
	x1_ = x1;
	y1_ = y1;
}

}  // namespace arietta
