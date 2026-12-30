// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "strings_light.h"

LightPlan StringsLight::plan() const {
	return {{{"light.vert", "stringground.frag", LightLayer::Covers},
	         {"string.vert", "string.frag", LightLayer::Adds},
	         {"string.vert", "string.frag", LightLayer::Adds},
	         {"string.vert", "string.frag", LightLayer::Adds},
	         {"string.vert", "string.frag", LightLayer::Adds}},
	        QSize(StereoArt::kStrings, 1)};
}

void StringsLight::fill(LightFrame& frame, QSizeF size) const {
	constexpr int strings = StereoArt::kStrings, along = 120;
	frame.numbers.assign(size_t(4 * strings), 0.f);
	for (size_t s = 0; s < strings; ++s) for (size_t i = 0; i < 3; ++i) frame.numbers[4 * s + i] = rings_[i][s];
	// (As wide as the picture is where it is painted: sixteen to nine at the most.)
	const double wide = std::min(size.width(), size.height() * 16 / 9), high = wide * 9 / 16;
	const float more[] = {float((size.width() - wide) / 2 / size.width()), float((size.height() - high) / 2 / size.height()), float(wide / size.width()), float(high / size.height()), float(strings), float(along)};
	std::copy(std::begin(more), std::end(more), frame.more.begin());
	// The strings, the rails, the pins, the marks below.
	frame.draws = {{3, 1}, {6, strings}, {6 * along, 2}, {6, 2 * strings}, {6, 2 * strings - 1}};
	frame.glow = 0.24f;
	frame.light = 1.7f;
}
