// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The times of a computer as it happens to be, made up from a seed: from 9 to 144 frames a second, some of them late because it has
// much else to do, and an output that says in steps where the music is. (The pictures keep within the limit for flashing by the clock
// on the wall: tests/test_pictures.cpp, tools/flash_films.py --busy.)
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <random>
#include <string>

struct BusyTimes {
	std::mt19937 dice;
	double step, late, most, rate;  // of the places, in seconds; how many of the frames are late, and by how much at the most; frames a second
	explicit BusyTimes(unsigned seed) : dice(seed) {
		step = one_of({0, 0.005, 0.01, 0.02, 0.04, 0.07, 0.1});
		late = one_of({0, 0.03, 0.1, 0.3, 1});
		most = one_of({0.02, 0.05, 0.1, 0.25});
		rate = one_of({9, 15, 24, 30, 50, 60, 60, 60, 60, 75, 144});
		next_ = 1 / rate;
	}
	double one_of(std::initializer_list<double> of) { return of.begin()[dice() % of.size()]; }
	double part() { return dice() / 4294967296.0; }
	double place(double at) const { return step > 0 ? std::floor(at / step + 1e-9) * step : at; }
	// Whether there is a frame to draw by now, and since when (`at`): to be asked until there is none. If there was none, the last one
	// is still on the screen.
	bool draws(double now, double& at) {
		if (now < next_ - 1e-6) return false;
		at = next_;
		next_ += 1 / rate + (part() < late ? part() * most : 0);
		return true;
	}
	std::string words() const { return std::to_string((int)rate) + " frames a second, places by " + std::to_string(step) + ", " + std::to_string(late) + " of the frames up to " + std::to_string(most) + " late"; }

private:
	double next_ = 0;
};
