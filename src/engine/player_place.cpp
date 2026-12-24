// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/player_place.h"

#include <algorithm>
#include <cmath>

namespace arietta {

namespace {

// What a question and its answer may take, and a player's own count be off by.
constexpr double kAsking = 0.35;
// An answer further than this from the clock is not followed: it is doubted.
constexpr double kFar = 1.5;
// So many doubted answers running that agree with each other are believed against the clock.
constexpr int kAgree = 3;
// A player that says it plays and has said "zero" for this long is one that never counts.
constexpr double kSilent = 5.0;
// Its times have moved on when they are so many seconds from the first.
constexpr double kMovedOn = 2.0;

}  // namespace

void PlayerPlace::begin(double now) {
	*this = PlayerPlace();
	told_ = now;
	base_at_ = now;
}

double PlayerPlace::clock(double now) const { return base_ + (running() ? std::max(0.0, now - base_at_) : 0.0); }

double PlayerPlace::at(double now, double fetched) const { return std::max(0.0, std::min(clock(now), fetched)); }

void PlayerPlace::pause(double now, bool paused) {
	base_ = clock(now);
	base_at_ = now;
	paused_ = paused;
}

void PlayerPlace::stopped_at(double now, double seconds) {
	base_ = std::max(0.0, seconds);
	base_at_ = now;
}

void PlayerPlace::said(double now, const std::string& state, double seconds, bool of_this) {
	// The clock up to this moment, under what was known until now.
	base_ = clock(now);
	base_at_ = now;
	// About another stream (one it played before): no news of this one.
	if (!of_this) return;
	if (!state.empty()) {
		playing_ = state == "PLAYING";
		known_ = true;
	} else if (!known_ && now - told_ >= kSilent) {
		// It has said nothing of what it does since it was told to play, for seconds: it does
		// what it was told (a pause of ours stands the clock still by itself), since then.
		// (An answer with nothing in it is otherwise no news: an AV receiver gives such
		// answers while it fills its buffer, and begins to play seconds later.)
		playing_ = true;
		if (playing_since_ < 0) playing_since_ = told_;
	}
	if (playing_ && playing_since_ < 0) playing_since_ = now;

	// An answer about this stream that can be true: it plays or is paused in it, and it cannot
	// have heard more of it than there has been time for since it was told to play.
	const bool about_now = playing_ || state == "PAUSED_PLAYBACK";
	const bool too_far = seconds > now - told_ + kFar;
	if (about_now && seconds >= 0) {
		// Beyond what can be, three times running: it counts something else.
		beyond_ = too_far ? beyond_ + 1 : 0;
		if (beyond_ >= 3) own_ = true;
	}
	if (own_) counted_ = 0;
	const bool counts = !own_ && about_now && seconds >= 0 && !too_far;
	if (counts) {
		if (std::floor(seconds) != seconds) fine_ = true;
		// Where it can be, by what it says: a player that counts whole seconds is somewhere in
		// the second it names.
		const double low = fine_ ? seconds - 0.05 : seconds;
		const double high = (fine_ ? seconds : seconds + 1.0) + kAsking;
		const double middle = fine_ ? seconds : seconds + 0.5;
		const auto doubt = [&] {
			// Far from the clock. One such answer is a slip; several that go on from each other
			// are where the player is.
			const bool moves = playing_ && !paused_;
			const double then = doubt_ + (moves ? now - doubt_at_ : 0.0);
			if (doubts_ > 0 && std::abs(seconds - then) <= kFar) {
				++doubts_;
			} else {
				doubts_ = 1;
				first_doubt_ = seconds;
				first_doubt_at_ = now;
			}
			doubt_ = seconds;
			doubt_at_ = now;
			if (doubts_ < kAgree) return;
			// They must have gone on like a clock from the first to this one: a count that stands
			// still while the player says it plays is no place (some say zero for ever).
			if (std::abs((seconds - first_doubt_) - (moves ? now - first_doubt_at_ : 0.0)) <= 1.2) base_ = middle;
			doubts_ = 0;
		};
		if (seconds > 0 && !started_) {
			started_ = true;                       // the first sound has come
			base_ = middle;
			doubts_ = 0;
		} else if (seconds > 0) {
			if (base_ >= low - kFar && base_ <= high + kFar) {
				base_ = std::clamp(base_, low, high);
				doubts_ = 0;
			} else {
				doubt();
			}
		} else if (started_ && base_ > high + kFar) {
			doubt();                               // "zero", well into the stream
		}
		if (seconds > 0 && playing_) {
			if (counted_from_ < 0 || seconds < counted_from_) counted_from_ = seconds;
			if (seconds - counted_from_ >= kMovedOn) counted_ = seconds;
		}
	} else if (playing_ && !started_ && (seconds < 0 || own_)) {
		// It plays and gives no time that can be used: as long as it has been playing, by our clock.
		started_ = true;
		base_ = now - playing_since_;
	}
	// It plays and has said nothing but zero for seconds: one that never counts.
	if (!started_ && playing_ && now - playing_since_ >= kSilent) {
		started_ = true;
		base_ = now - playing_since_;
	}
}

}  // namespace arietta
