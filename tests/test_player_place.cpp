// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where a player on the network is in its stream, worked out from answers of made-up players
// that answer the way real ones do.
#include <gtest/gtest.h>

#include <cmath>
#include <functional>

#include "engine/player_place.h"

using arietta::PlayerPlace;

namespace {

// A made-up player: told to play at second 100; its first sound comes `fills` seconds later.
struct Made {
	double fills = 0;                  // seconds between "play" and the first sound
	bool whole = false;                // counts in whole seconds
	bool says = true;                  // says where it is at all
	bool zero = false;                 // ... or says zero for ever
	bool playing_while_filling = true; // says "PLAYING" from the start (else "TRANSITIONING" until there is sound)
	double stale = 0;                  // for so many seconds it goes on answering about what it played before ...
	double stale_time = 187;           // ... which was this far in
	double reads_ahead = 0;            // it says how far it has read, so many seconds beyond what it has played
	bool blank = false;                // it answers nothing at all: no state, no time
	// What it has really played at `t`.
	double truth(double t) const { return std::max(0.0, t - 100 - fills); }
	void answer(PlayerPlace& place, double t) const {
		const bool sound = t - 100 >= fills;
		const std::string state = sound || playing_while_filling ? "PLAYING" : "TRANSITIONING";
		if (t - 100 < stale) return place.said(t, "PLAYING", stale_time, false);
		if (blank) return place.said(t, "", -1.0);
		double at = says ? (zero ? 0.0 : truth(t) + reads_ahead) : -1.0;
		if (whole && at > 0) at = std::floor(at);
		place.said(t, state, at);
	}
};

// Asks every second (the first time after `first`), looks sixty times a second, and reports the
// most the place was ahead of and behind the truth, and the furthest it ever went back.
struct Followed {
	double ahead = 0, behind = 0, back = 0;
};
Followed follow(const Made& player, double seconds, double first = 0.3, double from = 0) {
	PlayerPlace place;
	place.begin(100);
	Followed f;
	double asked = 100 + first - 1, last = 0;
	for (int n = 0; n <= (int)(seconds * 60); ++n) {
		const double t = 100 + n / 60.0;
		if (t >= asked + 1) {
			asked += 1;
			player.answer(place, t);
		}
		const double at = place.at(t, 1e9);
		f.back = std::max(f.back, last - at);
		last = at;
		if (t - 100 < from) continue;
		f.ahead = std::max(f.ahead, at - player.truth(t));
		f.behind = std::max(f.behind, player.truth(t) - at);
	}
	return f;
}

}  // namespace

TEST(PlayerPlace, APlayerThatSaysWhereItIsToTheThousandth) {
	const Followed f = follow({}, 30);
	EXPECT_LT(f.ahead, 0.4);
	EXPECT_LT(f.behind, 0.35);         // until the first answer nothing is known: a third of a second here
	EXPECT_LT(f.back, 0.06);
}

TEST(PlayerPlace, WholeSecondsDoNotMakeTheTimeJump) {
	// The time bar runs evenly between answers that only name the second.
	for (double first : {0.1, 0.5, 0.95}) {
		const Followed f = follow({.fills = 0.4, .whole = true}, 60, first, 3);
		EXPECT_LT(f.ahead, 0.9) << first;
		EXPECT_LT(f.behind, 0.9) << first;
		EXPECT_LT(f.back, 0.4) << first;
	}
}

TEST(PlayerPlace, NothingIsCountedWhileAPlayerFillsUp) {
	// "Playing", it says, three seconds before the first sound.
	for (bool whole : {false, true}) {
		const Followed f = follow({.fills = 3.2, .whole = whole}, 30);
		EXPECT_LT(f.ahead, whole ? 0.9 : 0.4) << whole;
		EXPECT_LT(f.back, 0.4) << whole;
	}
	// One that says "transitioning" meanwhile is no different.
	const Followed f = follow({.fills = 3.2, .playing_while_filling = false}, 30);
	EXPECT_LT(f.ahead, 0.4);
}

TEST(PlayerPlace, AnAnswerAboutWhatWasPlayedBeforeIsNotBelieved) {
	// For two seconds after it was told to play something new, it still says "3:07".
	const Followed f = follow({.fills = 2.5, .stale = 2.0}, 30);
	EXPECT_LT(f.ahead, 0.4);
	EXPECT_LT(f.back, 0.06);
	// It says which stream it means: that is what tells such an answer from a time of this one.
	PlayerPlace place;
	place.begin(100);
	place.said(100.5, "PLAYING", 0.4, false);
	EXPECT_EQ(place.at(100.6, 1e9), 0);
	place.said(101.5, "PLAYING", 1.2, true);
	EXPECT_NEAR(place.at(101.5, 1e9), 1.2, 1e-9);
}

// A television: told to play a new stream it names that one at once, and gives the place it had reached in the one
// before (14 seconds) until the first sound comes; or for ever, where it cannot play it.
TEST(PlayerPlace, ThePlaceItHadInTheStreamBeforeIsNoPlaceInThisOne) {
	const auto place_after = [](double seconds, const std::function<double(double)>& says) {
		PlayerPlace place;
		place.begin(100);
		for (double t = 100.3; t <= 100 + seconds; t += t < 106 ? 0.3 : 1.0) place.said(t, "PLAYING", says(t - 100));
		return place;
	};
	// It never plays: no place, also once so much time has passed that it could be there.
	const PlayerPlace never = place_after(14.5, [](double) { return 14.0; });
	EXPECT_EQ(never.at(114.5, 1000), 0.0);
	EXPECT_EQ(never.confirmed(), 0.0);
	EXPECT_EQ(never.counted(), 0.0);
	EXPECT_FALSE(never.counting());
	// It plays from the first second on: followed from there.
	const PlayerPlace plays = place_after(10, [](double t) { return t < 1.0 ? 14.0 : std::floor(t - 1.0); });
	EXPECT_NEAR(plays.at(110, 1000), 9.0, 1.0);
	EXPECT_NEAR(plays.confirmed(), 8.0, 1.01);
	// ... and up to the very second it had been at, and past it.
	EXPECT_NEAR(place_after(25, [](double t) { return t < 1.0 ? 14.0 : std::floor(t - 1.0); }).at(125, 1000), 24.0, 1.0);
	// One that gives that place for ever, though it plays: by our clock then, as one that gives none.
	EXPECT_NEAR(place_after(30, [](double) { return 14.0; }).at(130, 1000), 30.0, 0.5);
}

TEST(PlayerPlace, PlayersThatDoNotSay) {
	// No time at all: the time it has been playing, by our clock.
	Followed f = follow({.fills = 0, .says = false}, 20);
	EXPECT_LT(f.ahead, 0.01);
	EXPECT_LT(f.behind, 0.35);
	EXPECT_LT(f.back, 0.01);
	// Zero for ever: the same, once it is clear that nothing else will come.
	f = follow({.fills = 0, .zero = true}, 20, 0.3, 6);
	EXPECT_LT(f.ahead, 0.01);
	EXPECT_LT(f.behind, 0.35);
}

TEST(PlayerPlace, ASlipIsLeftOutAndWhatGoesOnIsFollowed) {
	PlayerPlace place;
	place.begin(100);
	for (int s = 1; s <= 20; ++s) place.said(100 + s, "PLAYING", s - 0.5);
	EXPECT_NEAR(place.at(120, 1e9), 19.5, 0.1);
	// One answer from nowhere.
	place.said(121, "PLAYING", 3.0);
	EXPECT_NEAR(place.at(121, 1e9), 20.5, 0.1);
	place.said(122, "PLAYING", 21.5);
	EXPECT_NEAR(place.at(122.5, 1e9), 22.0, 0.1);
	// A time that cannot be: more than has passed since it was told to play.
	place.said(123, "PLAYING", 500.0);
	EXPECT_NEAR(place.at(123, 1e9), 22.5, 0.1);
	// But a player that really is elsewhere and goes on from there is followed.
	place.said(124, "PLAYING", 10.0);
	place.said(125, "PLAYING", 11.0);
	EXPECT_NEAR(place.at(125, 1e9), 24.5, 0.1);
	place.said(126, "PLAYING", 12.0);
	EXPECT_NEAR(place.at(126.5, 1e9), 12.5, 0.1);
	// A count that stands still: the player has run dry and waits for more. The place waits with it.
	for (int s = 127; s < 140; ++s) place.said(s, "PLAYING", 12.0);
	EXPECT_NEAR(place.at(140, 1e9), 12.7, 0.7);
}

TEST(PlayerPlace, PausesStopsAndWhatWasFetched) {
	PlayerPlace place;
	place.begin(100);
	place.said(100.5, "PLAYING", 0.5);
	place.said(101.5, "PLAYING", 1.5);
	// Paused by us: it stands at once, before the player says so.
	place.pause(102.0, true);
	EXPECT_NEAR(place.at(102.0, 1e9), 2.0, 0.01);
	EXPECT_NEAR(place.at(104.0, 1e9), 2.0, 0.01);
	place.said(102.5, "PAUSED_PLAYBACK", 2.05);
	EXPECT_NEAR(place.at(105.0, 1e9), 2.05, 0.06);
	place.pause(105.0, false);
	place.said(105.5, "PLAYING", 2.5);
	EXPECT_NEAR(place.at(106.0, 1e9), 3.0, 0.1);
	EXPECT_TRUE(place.playing());
	// It stops (it ran out, or was told to): the place stands.
	place.said(106.5, "STOPPED", 0);
	EXPECT_FALSE(place.playing());
	EXPECT_NEAR(place.at(110.0, 1e9), 3.5, 0.1);
	// Never beyond what it came for.
	EXPECT_EQ(place.at(110.0, 1.25), 1.25);
	// A new stream begins at nothing.
	place.begin(200);
	EXPECT_EQ(place.at(200.5, 1e9), 0);
}

// A player whose answers have nothing in them: no news, for a while (an AV receiver gives
// such answers while it fills its buffer, and plays seconds later); after five seconds it is
// taken to play since it was told to, and our clock is the place.
TEST(PlayerPlace, APlayerThatAnswersNothingAtAll) {
	const Followed f = follow({.fills = 0.5, .blank = true}, 30, 0.3, 5.5);
	EXPECT_LT(f.ahead, 0.55);                                  // ahead by as long as it took to begin, at most
	EXPECT_LT(f.behind, 0.35);
	EXPECT_LT(f.back, 0.01);
	// Answers with nothing in them, then "transitioning" and "playing" from zero, as the
	// receiver did: the place is nothing until it plays.
	PlayerPlace place;
	place.begin(100);
	place.said(101, "", -1);
	place.said(102.5, "", -1);
	EXPECT_EQ(place.at(103.5, 1e9), 0);
	place.said(103.5, "TRANSITIONING", 32);
	place.said(103.9, "PLAYING", 0);
	EXPECT_EQ(place.at(104.5, 1e9), 0);
	place.said(104.8, "PLAYING", 1);
	EXPECT_NEAR(place.at(104.8, 1e9), 1.5, 1e-9);
	// A pause of ours stands the clock still, whatever it says.
	PlayerPlace quiet;
	quiet.begin(100);
	quiet.said(106, "", -1);
	EXPECT_NEAR(quiet.at(106, 1e9), 6.0, 1e-9);
	quiet.pause(108, true);
	quiet.said(109, "", -1);
	EXPECT_NEAR(quiet.at(115, 1e9), 8.0, 1e-9);
	quiet.pause(115, false);
	EXPECT_NEAR(quiet.at(116, 1e9), 9.0, 1e-9);
}

// The same receiver said "0:00:32" seven seconds after it was told to play: it counts how far
// it has read. Such times are left out, and our clock is the place.
TEST(PlayerPlace, APlayerThatSaysHowFarItHasRead) {
	for (bool whole : {false, true}) {
		const Followed f = follow({.fills = 0.3, .whole = whole, .reads_ahead = 25}, 40, 0.3, 4);
		EXPECT_LT(f.ahead, 0.4) << whole;
		EXPECT_LT(f.behind, 0.4) << whole;
		EXPECT_LT(f.back, 0.01) << whole;
	}
}

// What the player itself shows for its playing: a time of its own that moves on. Our clock runs for one
// that says "playing" and plays nothing, too.
TEST(PlayerPlace, WhatAPlayerCountsItself) {
	const auto counted = [](const Made& player, double seconds, double* place_then = nullptr) {
		PlayerPlace place;
		place.begin(100);
		for (double t = 100.3; t <= 100 + seconds; t += 1) player.answer(place, t);
		if (place_then) *place_then = place.at(100 + seconds, 1e9);
		return place.counted();
	};
	double ours = 0;
	EXPECT_NEAR(counted({}, 20), 19.3, 0.01);
	EXPECT_NEAR(counted({.fills = 3, .whole = true}, 20), 16, 0.01);
	EXPECT_NEAR(counted({.stale = 4}, 20), 19.3, 0.01);              // (what it said of another stream is no count)
	EXPECT_EQ(counted({.zero = true}, 20, &ours), 0);
	EXPECT_GT(ours, 18);
	EXPECT_EQ(counted({.says = false}, 20, &ours), 0);
	EXPECT_GT(ours, 18);
	EXPECT_EQ(counted({.reads_ahead = 32}, 20), 0);                  // how far it has read
	// A time that stands still is none, though it is above zero.
	PlayerPlace place;
	place.begin(100);
	for (double t = 100.3; t < 120; t += 1) place.said(t, "PLAYING", 0.2);
	EXPECT_EQ(place.counted(), 0);
}

// The end of a stream is told by the least that has been heard, never by a clock that may be ahead.
TEST(PlayerPlace, TheLeastThatHasBeenHeard) {
	{
		// Paused at the player's own remote at 0.35 s, which is noticed a second later: our clock ran on.
		PlayerPlace place;
		place.begin(100);
		place.said(100.3, "PLAYING", 0.3);
		place.said(101.3, "PAUSED_PLAYBACK", 0.35);
		place.said(107.3, "PLAYING", 0.35);
		EXPECT_NEAR(place.at_least(108.3, 60), 1.35, 1e-9);
		EXPECT_NEAR(place.at(108.3, 60), 1.35, 1e-9);
	}
	{
		// "1" is somewhere in that second.
		PlayerPlace place;
		place.begin(100);
		place.said(100.2, "PLAYING", 0);
		place.said(101.2, "PLAYING", 1);
		EXPECT_NEAR(place.at(101.2, 60), 1.5, 1e-9);
		EXPECT_NEAR(place.at_least(101.2, 60), 1.0, 1e-9);
		place.pause(101.4, true);
		EXPECT_NEAR(place.at_least(150, 60), 1.2, 1e-9);
	}
	{
		// One that gives no time: our clock is all there is.
		PlayerPlace place;
		place.begin(100);
		place.said(100.5, "PLAYING", -1);
		EXPECT_NEAR(place.at_least(103.5, 60), 3.0, 1e-9);
		EXPECT_NEAR(place.at_least(103.5, 2), 2.0, 1e-9);
	}
}

// Paused in its first second and played on after a while, a player still says "zero": it is no player that never counts.
TEST(PlayerPlace, APauseInTheFirstSecondIsNoTimePlayed) {
	for (const bool here : {true, false}) {
		PlayerPlace place;
		place.begin(100);
		place.said(100.4, "PLAYING", 0);
		if (here) place.pause(100.5, true);
		else place.said(100.5, "PAUSED_PLAYBACK", 0);
		if (here) place.pause(110.5, false);
		else place.said(110.5, "PLAYING", 0);
		place.said(110.9, "PLAYING", 0);
		EXPECT_LT(place.at(110.9, 100), 1.0) << (here ? "paused here" : "paused at the player");
	}
}

// What has been heard for certain: the furthest place the player gave that could be believed. It never goes back.
TEST(PlayerPlace, WhatIsConfirmedNeverGoesBack) {
	PlayerPlace p;
	p.begin(100);
	EXPECT_EQ(p.confirmed(), 0);
	p.said(102, "PLAYING", 1);
	EXPECT_EQ(p.confirmed(), 1) << "one answer is enough";
	p.said(103, "TRANSITIONING", 9);
	EXPECT_EQ(p.confirmed(), 1) << "it does not play";
	p.said(104, "PLAYING", 3);
	p.said(105, "PLAYING", 2);
	p.said(106, "PLAYING", 3);
	EXPECT_EQ(p.confirmed(), 3);
	p.said(120, "PLAYING", -1);
	EXPECT_EQ(p.confirmed(), 3) << "our own clock proves nothing";
	p.said(121, "PLAYING", 21, false);
	EXPECT_EQ(p.confirmed(), 3) << "another's stream";
	p.begin(130);
	EXPECT_EQ(p.confirmed(), 0);
	// One that counts something else gives no place.
	for (int i = 0; i < 4; ++i) p.said(131 + i, "PLAYING", 60 + i);
	EXPECT_EQ(p.confirmed(), 0);
}

// Between two tracks a player may take a moment to come for the next one: the clock does not run over that.
TEST(PlayerPlace, NothingBeyondWhatItHasBegunToFetch) {
	PlayerPlace p;
	p.begin(100);
	p.said(101.2, "PLAYING", 1.2);
	p.said(104.2, "PLAYING", 4.2);
	EXPECT_NEAR(p.at(105.7, 100), 5.7, 0.05);
	p.not_beyond(105.7, 5.0);                      // it came for what begins at 5 s only now
	EXPECT_NEAR(p.at(105.7, 100), 5.0, 1e-9);
	EXPECT_NEAR(p.at(106.7, 100), 6.0, 0.05);
	EXPECT_LE(p.at_least(106.7, 100), 6.0 + 1e-9);
	// Not there yet: nothing changes.
	p.not_beyond(107.0, 9.0);
	EXPECT_NEAR(p.at(107.0, 100), 6.3, 0.05);
}

// Three doubted answers that do not go on like a clock are no place, and nothing is known by them either: a counter that stands at what
// was fetched ended a song in its middle.
TEST(PlayerPlace, WhatIsDoubtedAndNotBelievedConfirmsNothing) {
	PlayerPlace place;
	place.begin(0);
	place.said(9, "TRANSITIONING", 0, true);
	place.said(10, "PLAYING", 0, true);
	place.said(11, "PLAYING", 1, true);
	for (const double t : {12., 13., 14.}) place.said(t, "PLAYING", 12, true);
	EXPECT_NEAR(place.at(14, 12), 4.5, 0.6);
	EXPECT_LT(place.at_least(14, 12), 5);
	EXPECT_LT(place.confirmed(), 2);
}
