// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "landscape_light.h"

LightPlan LandscapeLight::plan() const {
	return {{{"light.vert", "landground.frag", LightLayer::Covers},
	         {"land.vert", "land.frag", LightLayer::Stands},
	         {"land.vert", "land.frag", LightLayer::AddsInFront},
	         {"land.vert", "land.frag", LightLayer::Adds},
	         {"land.vert", "land.frag", LightLayer::Adds}},
	        QSize(SoundPictures::kBands, kRows + 2)};
}

void LandscapeLight::follow(const SoundPictures& sound) {
	const double now = sound.position();
	const bool anew = sound.stretch() != stretch_ || now < at_ || sound.top() != top_;
	if (!anew && now == at_) return;
	if (anew) ridges_.clear(), loud_ = 0;
	stretch_ = sound.stretch();
	at_ = now;
	top_ = sound.top();
	loud_ = float(sound.loud());
	calm_ = sound.calm();
	if (stretch_) ridges_.add(sound);
}

void LandscapeLight::fill(LightFrame& frame, QSizeF size) const {
	constexpr int bands = SoundPictures::kBands;
	frame.numbers.assign(size_t(bands * (kRows + 2) * 4), 0.f);
	const auto& ridges = ridges_.all();
	int rows = 0;
	for (auto it = ridges.rbegin(); it != ridges.rend() && rows < kRows + 2; ++it, ++rows) {
		const float age = float(std::clamp((at_ - it->time) / ridges_.seconds(), 0.0, 1.0));
		float* to = frame.numbers.data() + size_t(rows * bands * 4);
		for (float h : it->heights) to[0] = h, to[1] = age, to += 4;
	}
	// (Never so close together that the lights of a row run into one another where the picture is small.)
	const int lights = std::clamp(int(size.width() * kWide * (1 + 2 * kSkirt) / 5.6), 60, 480), line = std::clamp(int(size.width() / 4), 320, 640);
	const float high = float(tall(size)), foot = 0.5f + (kFoot - 0.5f) * high;
	const float more[] = {kWide, kSkirt, float(lights), float(line), foot, std::clamp(loud_ * 1.6f, 0.f, 1.f), foot - 0.495f * high, 0.60f * high, calm_ ? 0.55f : 1.f};
	std::copy(std::begin(more), std::end(more), frame.more.begin());
	frame.draws = {{3, 1}, {6 * lights, std::max(0, rows - 1)}, {6 * lights, std::max(0, rows - 1)}, {6 * line, rows > 0}, {6 * line, rows > 0}};
	frame.glow = calm_ ? 0.10f : 0.15f;
	frame.light = 1.7f;
}
