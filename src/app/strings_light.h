// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Resonance" on the graphics card (string.vert): the strings as light, by what StereoArt has worked out for them.
#include "light_view.h"

class StringsLight : public LightMaker {
public:
	LightPlan plan() const override;
	void look(const StereoArt& art) override { rings_ = art.shown(); }
	void fill(LightFrame& frame, QSizeF size) const override;

private:
	std::array<std::array<float, StereoArt::kStrings>, 3> rings_{};
};
