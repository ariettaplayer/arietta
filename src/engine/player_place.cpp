// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/player_place.h"

#include <algorithm>
#include <cmath>
#include <utility>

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
// The same for one that gives the place it had in what it played before: that is no count that never moves, but
// one that has not begun, and most often because nothing plays yet.
constexpr double kSilentLeftOver = 15.0;
// Its times have moved on when they are so many seconds from the first.
constexpr double kMovedOn = 2.0;

}  // namespace

void PlayerPlace::begin(double now) {
	*this = PlayerPlace();
	told_ = now;
	base_at_ = now;
}

double PlayerPlace::clock(double now) const { return base_ + (running() ? std::max(0.0, now - base_at_) : 0.0); }

double PlayerPlace::least(double now) const { return least_ + (running() ? std::max(0.0, now - base_at_) : 0.0); }

double PlayerPlace::at(double now, double fetched) const { return std::max(0.0, std::min(clock(now), fetched)); }

double PlayerPlace::at_least(double now, double fetched) const {
	return own_ || least_ < 0 ? at(now, fetched) : std::max(0.0, std::min(least(now), fetched));
}

void PlayerPlace::go_to(double now) {
	if (playing_ && !paused_) ran_ += std::max(0.0, now - base_at_);
	if (least_ >= 0) least_ = least(now);
	base_ = clock(now);
	base_at_ = now;
}

void PlayerPlace::pause(double now, bool paused) {
	go_to(now);
	paused_ = paused;
}

void PlayerPlace::not_beyond(double now, double seconds) {
	go_to(now);
	base_ = std::min(base_, seconds);
	if (least_ >= 0) least_ = std::min(least_, seconds);
}

void PlayerPlace::stopped_at(double now, double seconds) {
	go_to(now);
	base_ = std::max(0.0, seconds);
	if (least_ >= 0) least_ = base_;
}

void PlayerPlace::said(double now, const std::string& state, double seconds, bool of_this) {
	// The clock up to this moment, under what was known until now.
	go_to(now);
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
		if (ran_ <= 0) ran_ = now - told_;
	}

	// An answer about this stream that can be true: it plays or is paused in it, and it cannot
	// have heard more of it than there has been time for since it was told to play.
	const bool about_now = playing_ || state == "PAUSED_PLAYBACK";
	const bool too_far = seconds > now - told_ + kFar;
	if (seconds >= 0 && !std::exchange(asked_, true) && too_far) left_over_ = seconds;
	// (For as long as it gives that very place: once the time that has passed would allow it, too.)
	if (seconds >= 0 && seconds != left_over_) left_over_ = -1;
	const bool left_over = left_over_ >= 0;
	if (about_now && seconds >= 0) {
		// Beyond what can be, three times running: it counts something else.
		beyond_ = too_far ? beyond_ + 1 : 0;
		if (beyond_ >= 3 && !left_over) own_ = true;
	}
	if (own_) counted_ = 0;
	const bool counts = !own_ && !left_over && about_now && seconds >= 0 && !too_far;
	if (counts) {
		if (std::floor(seconds) != seconds) fine_ = true;
		// Where it can be, by what it says: a player that counts whole seconds is somewhere in
		// the second it names.
		const double low = fine_ ? seconds - 0.05 : seconds;
		// (One that stands still has got no further while it was asked.)
		const double high = (fine_ ? seconds : seconds + 1.0) + (playing_ ? kAsking : 0.0);
		const double middle = fine_ ? seconds : seconds + 0.5;
		bool doubted = false;                      // (and no more: it is no place of its own, whatever comes of the count of doubts)
		const auto doubt = [&] {
			doubted = true;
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
			if (std::abs((seconds - first_doubt_) - (moves ? now - first_doubt_at_ : 0.0)) <= 1.2) base_ = middle, doubted = false;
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
		if (!doubted) {
			confirmed_ = std::max(confirmed_, seconds);
			if (seconds > 0) least_ = seconds;
		}
		if (seconds > 0 && playing_) {
			if (counted_from_ < 0 || seconds < counted_from_) counted_from_ = seconds;
			if (seconds - counted_from_ >= kMovedOn) counted_ = seconds;
		}
	} else if (playing_ && !started_ && (seconds < 0 || own_)) {
		// It plays and gives no time that can be used: as long as it has been playing, by our clock.
		started_ = true;
		base_ = ran_;
	}
	// It plays and has said nothing but zero for seconds: one that never counts. (The time of a pause is no
	// such time: paused in its first second and played on, a player says zero a moment longer.)
	if (!started_ && playing_ && ran_ >= (left_over ? kSilentLeftOver : kSilent)) {
		started_ = true;
		base_ = ran_;
	}
}

}  // namespace arietta
