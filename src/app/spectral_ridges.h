// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The last seconds of the spectrum, a ridge for each moment: what "Spectral landscape" is made of, painted (sound_art.h) or
// on the graphics card (light_view.h). Counted in the time of the sound, so a pause holds it and a jump begins anew.
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>

#include "sound_pictures.h"

class SpectralRidges {
public:
	struct Ridge {
		double time;
		std::array<float, SoundPictures::kBands> heights;       // 0 at the ground, 1 as high as there is
	};
	// `rows` of them, so many seconds apart; and the newest, which is what is heard now.
	SpectralRidges(double spacing, int rows) : spacing_(spacing), rows_(rows) {}
	void clear() { ridges_.clear(); }
	// The oldest first. (Interpolated between what was really looked at, and never filled up before the first.)
	void add(const SoundPictures& sound) {
		const double now = sound.position();
		const auto curve = sound.curve();
		if (curve.size() != SoundPictures::kBands) return;
		Ridge next{now, {}};
		for (int i = 0; i < SoundPictures::kBands; ++i) {
			const float v = std::clamp(float((500 - curve[i].y()) / 440), 0.f, 1.f);
			next.heights[size_t(i)] = v * v;
		}
		if (!ridges_.empty()) {
			const Ridge last = ridges_.back();
			ridges_.pop_back();
			if (now - last.time > seconds()) ridges_.clear();
			else for (double t = std::ceil(last.time / spacing_ - 1e-8) * spacing_; t < now - 1e-9; t += spacing_) {
				Ridge row{t, {}};
				const double f = (t - last.time) / (now - last.time);
				for (size_t i = 0; i < row.heights.size(); ++i) row.heights[i] = float(last.heights[i] + f * (next.heights[i] - last.heights[i]));
				ridges_.push_back(row);
			}
		}
		ridges_.push_back(next);
		while (now - ridges_.front().time > seconds()) ridges_.pop_front();
	}
	double seconds() const { return rows_ * spacing_; }
	int rows() const { return rows_; }
	const std::deque<Ridge>& all() const { return ridges_; }

private:
	double spacing_;
	int rows_;
	std::deque<Ridge> ridges_;
};
