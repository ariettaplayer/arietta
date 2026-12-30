// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "stars_light.h"

namespace {
constexpr int kNotes = SoundPictures::kNotes, kAcross = kNotes + 7, kAlong = 720;
}

LightPlan StarsLight::plan() const {
	LightPlan plan{{{"light.vert", "starground.frag", LightLayer::Covers}}, QSize(kAcross, 3)};
	for (int i = 0; i < 5; ++i) plan.layers.push_back({"star.vert", "star.frag", LightLayer::Adds});
	return plan;
}

void StarsLight::fill(LightFrame& frame, QSizeF size) const {
	frame.numbers.assign(size_t(4 * kAcross * 3), 0.f);
	const auto at = [&](size_t row, size_t i) { return frame.numbers.data() + 4 * (row * kAcross + i); };
	for (size_t n = 0; n < kNotes; ++n) at(0, n)[0] = glow_[n];
	const size_t joins = std::min(shape_.joins.size(), StereoArt::kMostJoins), corners = std::min(shape_.outline.size(), size_t(kAcross));
	for (size_t i = 0; i < joins; ++i) at(1, i)[0] = float(shape_.joins[i].a), at(1, i)[1] = float(shape_.joins[i].b), at(1, i)[2] = shape_.joins[i].strength;
	QPointF middle;
	for (size_t i = 0; i < corners; ++i) at(2, i)[0] = float(shape_.outline[i].x()), at(2, i)[1] = float(shape_.outline[i].y()), middle += shape_.outline[i] / double(corners);
	const float more[] = {float(std::min(size.width(), size.height())), float(kNotes), float(SoundPictures::kLowNote), float(kAlong),
	                      float(middle.x()), float(middle.y()), float(corners), shape_.wash,
	                      shape_.tint[0], shape_.tint[1], shape_.tint[2], float(shape_.root)};
	std::copy(std::begin(more), std::end(more), frame.more.begin());
	// The spiral, the light inside a chord, the joins, the notes, and the ring round the root.
	frame.draws = {{3, 1}, {6 * kAlong, 1}, {3, corners >= 3 ? int(corners) : 0}, {6, int(joins)}, {6, kNotes}, {6, shape_.root >= 0}};
	frame.glow = 0.30f;
	frame.light = 1.7f;
}
