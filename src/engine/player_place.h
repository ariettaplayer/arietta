// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where a player on the network is in the stream it was told to play.
//
// Only the player knows, and it is asked once a second. What it answers cannot be taken as it
// comes (each of these was met on real players, or follows from how they are built):
//   - Told to play something new, a player may go on answering about what it played before
//     for a moment: a time of minutes, in a stream that began a second ago.
//   - It says "playing" while it is still filling up, seconds before the first sound.
//   - Most count in whole seconds, some say nothing at all, some say zero for ever.
//   - Some count how far they have read or decoded, which is far ahead of what has been heard
//     (an AV receiver said "0:00:32" seven seconds after it was told to play).
//   - Some answer nothing at all while they are busy fetching: neither what they are doing
//     nor where (the same receiver, for the first seconds of a stream, while it filled its
//     buffer as fast as it could; then "transitioning", then "playing" from zero, the first
//     time 3.9 seconds after it was told to play).
//   - Told to play something new it may name that at once, and give the place it had reached in what it
//     played before until the first sound of the new comes; or for ever, if it cannot play the new.
//   - Now and then an answer is nonsense.
// A listener's time bar that follows such answers jumps about, and since "next" and "previous"
// mean "from what is heard now", a wrong place makes them start a wrong song.
//
// So the place is a clock of our own, which runs while the player says it plays and begins
// when the player first says it has got somewhere; its answers pull the clock to within what
// they allow (a player that says "7" is somewhere in second 7), and an answer that cannot be
// true is left out: a time beyond what has passed since it was told to play, or beyond what it
// has fetched. An answer far from the clock becomes the place only when the next ones agree
// with it. A player whose times are beyond what can be, three times running, counts something
// else: its times are left out for the rest of the stream. An answer with nothing in it is no
// news. A player that has said nothing of what it does for five seconds after it was told to
// play is taken to play since then; one that gives no usable time at all is followed by our
// clock alone.
//
// Plain arithmetic on what it is given, with the time as a number of seconds, so that it can be
// tested with made-up players.
#include <string>

namespace arietta {

class PlayerPlace {
public:
	// A new stream: the player was told to play it at `now`.
	void begin(double now);
	// What the player answered at `now`. `state`: "PLAYING", "PAUSED_PLAYBACK", "TRANSITIONING",
	// "STOPPED" ...; `seconds`: the time it says, below zero if it says none; `of_this`: false if
	// it names something else than this stream as what it plays.
	void said(double now, const std::string& state, double seconds, bool of_this = true);
	// Our own order to pause, or to go on: the place stands at once, whatever the next answer says.
	void pause(double now, bool paused);
	// It stopped here, `seconds` into the stream, before it was asked again (its connection ended then).
	void stopped_at(double now, double seconds);
	// What it plays behind `seconds` it has begun to fetch only now: the clock has run on over a silence there.
	void not_beyond(double now, double seconds);
	// Seconds of the stream heard at `now`. Never more than `fetched`, the seconds of the stream
	// the player has come for.
	double at(double now, double fetched) const;
	// The least of the stream that has been heard at `now`, by the last time the player gave: the place
	// above lies in the middle of what an answer allows, and so may be a little ahead. By this one the end is
	// told, so that nothing of it is cut off. Our clock, for a player that gives no usable time.
	double at_least(double now, double fetched) const;
	// Whether the player says it is playing (as of its last answer).
	bool playing() const { return playing_; }
	// Whether the first sound has come, as far as can be told (until then the place is nothing).
	bool counting() const { return started_; }
	// How far into the stream the player has got by its own count: the last time it gave, once its
	// times have moved on by some seconds. 0 while it has given none that says anything (nothing at
	// all, zero for ever, a time that stands still, how far it has read). The place above may be our
	// clock alone, which runs for a player that says "playing" and plays nothing as well; this is
	// what the player itself shows for it.
	double counted() const { return counted_; }
	// The furthest place the player itself has given and that could be believed: what has been heard for
	// certain. It never goes back, whatever the player says next; 0 for one that gives no usable time.
	double confirmed() const { return own_ ? 0.0 : confirmed_; }

private:
	double clock(double now) const;
	double least(double now) const;
	void go_to(double now);        // everything that runs, brought to this moment
	bool running() const { return started_ && playing_ && !paused_; }

	double told_ = 0;              // when it was told to play
	bool playing_ = false, paused_ = false;
	bool started_ = false;         // the first sound has come, as far as can be told
	bool known_ = false;           // it has said what it is doing (some never do while they play)
	int beyond_ = 0;               // answers running with a time it cannot have played
	bool asked_ = false;           // it has given a time in this stream ...
	double left_over_ = -1;        // ... and this was the first, which cannot be of this stream; below 0: it could, or it has moved on from it
	bool own_ = false;             // its times are not of what is heard: our clock alone
	bool fine_ = false;            // it says fractions of seconds
	double base_ = 0, base_at_ = 0;        // the clock: so many seconds at that moment
	double least_ = -1;            // by the last time it gave, at that same moment; below 0: none yet
	double ran_ = 0;               // for how long it has said that it plays, without the pauses
	double counted_from_ = -1;     // the least time above zero it gave
	double counted_ = 0;           // the last one, once they have moved on
	double confirmed_ = 0;
	// Answers that are far from the clock, and whether they agree with each other.
	int doubts_ = 0;
	double doubt_ = 0, doubt_at_ = 0;      // the last of them
	double first_doubt_ = 0, first_doubt_at_ = 0;      // the first of those that go on from each other
};

}  // namespace arietta
