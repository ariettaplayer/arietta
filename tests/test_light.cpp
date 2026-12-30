// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The pictures made of light on the graphics card (light_view.h): what they are given to draw is what is heard, where it
// belongs. (How they look is seen in the films of arietta-picture-film.)
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "app/landscape_light.h"
#include "app/light_scene.h"
#include "app/light_view.h"
#include "app/stars_light.h"
#include "app/strings_light.h"
#include "heard.h"

namespace {
constexpr int kBands = SoundPictures::kBands;
Sound both(const std::function<double(double)>& of) {
	return [=](double t) -> std::array<double, 2> { const double v = of(t); return {v, v}; };
}
double band_of(const SoundPictures& sound, double hz) { return kBands * std::log(hz / 20) / std::log(sound.top() / 20); }
}  // namespace

// Whatever cannot be made for it: no picture, no crash, and that is said (as for the others in test_pictures.cpp).
TEST(Light, APictureWhoseCardHasNoRoomIsNoPictureAndNoCrash) {
	const LandscapeLight land;
	const StringsLight strings;
	const StarsLight stars;
	for (const LightMaker* maker : std::initializer_list<const LightMaker*>{&land, &strings, &stars}) {
		LightFrame frame;
		maker->fill(frame, QSizeF(640, 360));
		EXPECT_EQ(frame.numbers.size(), size_t(4 * maker->plan().numbers.width() * maker->plan().numbers.height()));
		EXPECT_EQ(frame.draws.size(), maker->plan().layers.size());
		fails_and_comes_back<LightScene>([&](LightScene& l, Card& card) { l.init(card.rhi.get(), card.pass.get(), maker->plan()); },
		                                 [&](LightScene& l, Card& card, QRhiCommandBuffer* cb) { l.draw(cb, card.target.get(), frame); });
	}
}

// The landscape: a tone stands at its place across, and what was heard goes back as time passes, nowhere else and unchanged.
TEST(Light, TheLandscapeIsWhatWasHeardAndWhen) {
	// 1 kHz, for half a second 4 kHz as well, and nothing from 3 s on.
	Heard it(both([](double t) { return t > 3 ? 0 : 0.3 * std::sin(2 * M_PI * 1000 * t) + (t > 1 && t < 1.5 ? 0.3 * std::sin(2 * M_PI * 4000 * t) : 0); }), 6);
	LandscapeLight land;
	LightFrame frame;
	const double whole = LandscapeLight::kSeconds;
	const auto look = [&] { land.fill(frame, QSizeF(1920, 1080)); };
	// How high a band was so many seconds ago.
	const auto height = [&](double hz, double ago) {
		const int b = int(band_of(it.sound, hz));
		float best = 9, h = -1;
		for (int row = 0; row < frame.draws[1].instances + 1; ++row) {
			const float* const at = frame.numbers.data() + size_t(4 * (row * kBands + b));
			// (A tone lies between the middles of two bands.)
			if (std::abs(at[1] - float(ago / whole)) < best) best = std::abs(at[1] - float(ago / whole)), h = std::max({at[-4], at[0], at[4]});
		}
		return best < 0.01f ? h : -1.f;
	};
	it.to(2.5, [&] { land.follow(it.sound); });
	look();
	EXPECT_GT(height(1000, 0), 0.1);
	EXPECT_LT(height(4000, 0), 0.01);
	EXPECT_LT(height(300, 0), 0.01);
	EXPECT_GT(height(4000, 1.1), 0.1) << "it was heard then";
	EXPECT_LT(height(4000, 1.8), 0.01) << "and not before";
	const float then = height(1000, 0.2);
	// The highest place of the line is the tone's on the scale, to half a band. (land.vert puts band b at (b + 0.5) / 120.)
	const auto top = std::max_element(frame.numbers.begin(), frame.numbers.begin() + 4 * kBands) - frame.numbers.begin();
	EXPECT_EQ(top % 4, 0);
	EXPECT_NEAR(double(top / 4) + 0.5, band_of(it.sound, 1000), 1.0);
	it.to(4.5, [&] { land.follow(it.sound); });
	look();
	EXPECT_LT(height(1000, 0), 0.01) << "silence";
	EXPECT_NEAR(height(1000, 2.2), then, 0.02) << "what was heard is not changed any more";
	EXPECT_GT(height(4000, 3.1), 0.1);
	// The newest is the first, and each after it is older.
	for (int row = 1; row <= frame.draws[1].instances; ++row) EXPECT_GT(frame.numbers[size_t(4 * row * kBands + 1)], frame.numbers[size_t(4 * (row - 1) * kBands + 1)]);
	// A pause holds it, a jump begins anew.
	it.tap->pause(&it.sound, true);
	const auto before = frame.numbers;
	it.sound.step(0.3);
	land.follow(it.sound);
	look();
	EXPECT_EQ(frame.numbers, before);
	it.tap->pause(&it.sound, false);
	it.tap->cut(&it.sound);
	it.tap->put(&it.sound, reinterpret_cast<const uint8_t*>(it.pcm.data()), it.pcm.size() * sizeof(float), 0);
	it.to(4.6, [&] { land.follow(it.sound); });
	look();
	EXPECT_LE(frame.draws[1].instances, 7);
}

// Resonance: the string of a tone's pitch swings, and is drawn as far as it is painted where there is no graphics card.
TEST(Light, TheStringOfATonesPitchSwings) {
	Heard it(both([](double t) { return std::fmod(t, 2) < 1 ? 0.4 * std::sin(2 * M_PI * 440 * t) : 0; }), 5);
	StereoArt art;
	art.setPicture(StereoArt::Resonance);
	art.setSize(QSizeF(1600, 900));
	art.setSound(&it.sound);
	StringsLight strings;
	LightFrame frame;
	it.to(2.4);
	strings.look(art);
	strings.fill(frame, QSizeF(1600, 900));
	int most = 0;
	for (int s = 0; s < StereoArt::kStrings; ++s) {
		EXPECT_EQ(frame.numbers[size_t(4 * s)], art.shown()[0][size_t(s)]);
		if (frame.numbers[size_t(4 * s)] > frame.numbers[size_t(4 * most)]) most = s;
	}
	EXPECT_NEAR(most + 0.5, StereoArt::kStrings * std::log(440. / 20) / std::log(1000.), 1);
	EXPECT_GT(frame.numbers[size_t(4 * most)], 0.4);
	// It fills a wide window, and is no taller than it is in one of sixteen to nine.
	EXPECT_FLOAT_EQ(frame.more[2], 1);
	strings.fill(frame, QSizeF(900, 1600));
	EXPECT_FLOAT_EQ(frame.more[2], 1);
	EXPECT_NEAR(frame.more[3], 900. * 9 / 16 / 1600, 1e-4);
}

// Constellation: a chord's notes shine in their places, are joined, and lie round the light of the chord with its root.
TEST(Light, AChordIsAShapeOfItsNotes) {
	Heard it(both([](double t) { double v = 0; for (const int n : {60, 64, 67}) v += 0.2 * std::sin(2 * M_PI * 440 * std::pow(2, (n - 69) / 12.) * t); return v; }), 5);
	StereoArt art;
	art.setPicture(StereoArt::Constellation);
	art.setSize(QSizeF(900, 900));
	art.setSound(&it.sound);
	StarsLight stars;
	LightFrame frame;
	it.to(3.5);
	stars.look(art);
	stars.fill(frame, QSizeF(1600, 900));
	const int low = SoundPictures::kLowNote, across = stars.plan().numbers.width();
	for (int n = 0; n < SoundPictures::kNotes; ++n)
		if (const int note = n + low; note == 60 || note == 64 || note == 67) EXPECT_GT(frame.numbers[size_t(4 * n)], 0.4) << note;
		else EXPECT_LT(frame.numbers[size_t(4 * n)], 0.1) << note;
	EXPECT_EQ(frame.draws[3].instances, 3) << "each two of them are joined";
	for (int i = 0; i < 3; ++i) {
		const float* const join = frame.numbers.data() + size_t(4 * (across + i));
		EXPECT_LT(join[0], join[1]);
		for (const int k : {0, 1}) EXPECT_TRUE(int(join[k]) + low == 60 || int(join[k]) + low == 64 || int(join[k]) + low == 67);
	}
	EXPECT_EQ(frame.draws[2].instances, 3) << "a triangle";
	EXPECT_EQ(int(frame.more[11]) + low, 60);
	// C is at the top, and what is higher lies further out.
	EXPECT_NEAR(StereoArt::place_of(60 - low).x(), 0, 1e-9);
	EXPECT_LT(StereoArt::place_of(60 - low).y(), 0);
	EXPECT_LT(StereoArt::place_of(72 - low).y(), StereoArt::place_of(60 - low).y());
}
