// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Spectral landscape" on the graphics card (land.vert): the last seconds of the spectrum as a land seen from its near end,
// where what is heard now is a line of light. Its rows of lights are moments that were heard, and go back as time passes.
#include "light_view.h"
#include "spectral_ridges.h"

class LandscapeLight : public LightMaker {
public:
	// (VisualsPage.qml puts the numbers by these.)
	static constexpr float kWide = 0.84f, kSkirt = 0.06f, kFoot = 0.90f;
	static constexpr int kRows = 168;
	static constexpr double kSeconds = 4.7;
	// (In an upright window it is no taller than it is wide, and in the middle.)
	static double tall(QSizeF size) { return std::min(1.0, size.width() / std::max(1.0, size.height())); }
	LightPlan plan() const override;
	void follow(const SoundPictures& sound) override;
	void fill(LightFrame& frame, QSizeF size) const override;

private:
	SpectralRidges ridges_{kSeconds / kRows, kRows};
	quint64 stretch_ = 0;
	double at_ = 0, top_ = 0;
	float loud_ = 0;
	bool calm_ = true;                 // (the lights go by, and on a large screen they are many: less of each)
};
