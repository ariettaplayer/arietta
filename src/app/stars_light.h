// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Constellation" on the graphics card (star.vert): the notes as stars, by what StereoArt has worked out of them.
#include "light_view.h"

class StarsLight : public LightMaker {
public:
	LightPlan plan() const override;
	void look(const StereoArt& art) override { glow_ = art.glows(), shape_ = art.shape(); }
	void fill(LightFrame& frame, QSizeF size) const override;

private:
	std::array<float, SoundPictures::kNotes> glow_{};
	StereoArt::Shape shape_;
};
