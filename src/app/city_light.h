// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// How bright what is on the boulevard and in the other places (city_scene.h) is, by what is heard.
#include <algorithm>
#include <array>
#include <vector>

#include "sound_pictures.h"

struct CityLight {
	static constexpr int kColumns = 60;
	std::array<float, kColumns> left{}, right{};      // 0..1, the deep notes first
	float loud = 0, bass = 0, sides[2] = {0, 0}, time = 0;
	float quick[3] = {0, 0, 0};                 // the bass, the middle and the treble at this moment
	// Soundstage: where each band is heard (-1 left, 1 right), how bright it is, and how wide.
	std::array<std::array<float, 2>, SoundPictures::kBands> stage{};
	std::array<float, SoundPictures::kBands> width{};
	double top = 20000;                         // the bands go from 20 Hz to this
	// Where the bands lie: from the left and from the top, how wide and how high, in parts of the picture.
	std::array<float, 4> plot = plot_of(1600, 900);
	static std::array<float, 4> plot_of(double wide, double high);

	// What follows is measured against the song's own last seconds, so that a loud master of today moves as much
	// as a quiet one: 0 far below them, a third as they were, 1 far above.
	static constexpr int kTrail = 60;                           // a fiftieth of a second each
	std::array<float, kTrail> trail[2] = {};    // the bass of each side, now and in the last second and a bit
	float rise[2] = {0, 0};                     // how loud each side is
	// The window that is the last to go out, for each three columns of a side (tools/scene_map.py): in each block of five of them the
	// strongest note, as long as it stands out of what is beside it.
	static constexpr int kThrees = 20, kBlock = 5;
	std::array<float, kThrees> last[2] = {};
	// The two towers are played: an office for each note of two octaves on each side, C3 at the left of the lowest floor, four to a
	// floor, so that a chord is a shape and the same one three floors up is an octave higher. What lies below or above has the
	// office of its name in the nearer octave.
	static constexpr int kKeys = 24, kFirstKey = 48;
	std::array<float, kKeys> keys[2] = {};
	float rain = 0, fallen = 0;                 // how much of it, and how far it has come

	// Moves on to what is heard now.
	void follow(const SoundPictures& sound, bool staged = true);        // (staged: Soundstage too)

private:
	struct Lately {
		float mean = 0, spread = 0;
		float operator()(float v) const { return std::clamp(0.33f + 0.65f * (v - mean) / (spread + 0.03f), 0.f, 1.f); }
	};
	Lately lows_, highs_, louds_;
	float strongest_ = 0;                       // of either side, in the last seconds
	void set_keys(const SoundPictures& sound, double dt, bool anew);
	float loudest_ = -90;                       // the strongest note of the last seconds (dB)
	void set_stage(const SoundPictures& sound, double dt, bool anew);
	std::array<std::array<float, 3>, 128> past_{};              // when, and the bass of each side
	int noted_ = 0;
	quint64 stretch_ = 0;
	double at_ = 0;
	std::array<std::array<float, SoundPictures::kBands>, 2> off_{};      // how far where it is shown, and how wide, is from what would be
	// How strong each band was lately (dB), and when: what rises is measured against 32 ms ago.
	struct Before { double at = -9; std::array<float, SoundPictures::kBands> db{}; };
	std::array<Before, 16> before_{};
	int kept_ = 0;
	// Where the lights would be and how bright, if they only followed the sound, and what the picture would be with that.
	void light_stage(const std::array<std::array<float, 2>, SoundPictures::kBands>& lights, const std::array<float, SoundPictures::kBands>& wide, float tall);
	static constexpr int kAcross = 64, kDown = 36;
	std::array<std::array<float, 2>, SoundPictures::kBands> free_{};
	std::array<float, SoundPictures::kBands> free_width_{};
	FlashLimit limit_{kAcross, kDown};
	FlashGate gate_{kAcross, kDown, FlashGate::Little};
	std::vector<float> light_ = std::vector<float>(kAcross * kDown);
};
