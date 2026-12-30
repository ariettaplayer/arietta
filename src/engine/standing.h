// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where playback stands, and where what the listener asks leads from there: the entry and the place in
// it, whether it goes on, whether it is paused, how loud it is, whether it stops after this track.
//
// This is the one account of it. What is asked is one list, in the order it was asked. The player's
// thread carries it out by these steps, and whoever has to know where playback will be once everything
// asked is carried out (a session that edits the queue, shows where "play" goes on, or hands what plays to
// another output) takes the same steps over what is still waiting (Player::standing). A second account
// beside it, however careful, came to another place than the player in one case after another: "previous"
// that was not counted, "next" behind the last entry of a repeated queue, "stop" with the player still
// letting go, a pause or a mute that another output knew nothing of and played at full volume.
//
// What turns on the moment is settled when it is asked, with what is known then (as_asked): "previous"
// at 2.9 s means the entry before, also where the player gets to it at 3.1; "next" is the entry behind the
// one that was heard then.
//
// Entries are known by their numbers, so a place holds through every change of the queue.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/level.h"
#include "engine/source.h"

namespace arietta {

// One place in the queue. The number tells entries apart, also two that are the same track, and
// follows an entry when the queue is edited; the caller chooses it (never 0).
struct QueueEntry {
	TrackRef ref;
	uint64_t id = 0;
	// What is known about its loudness from elsewhere (a library's own measurement). Where this
	// says nothing, the file's tags are asked.
	LoudnessValues loudness = {};
};

// What happens at the end of a track and of the queue. One: the track is played again. All: after
// the last track comes the first. Both without a gap.
enum class Repeat { Off, All, One };

struct Standing {
	// Something is heard, or is being opened to be heard. Otherwise the queue waits: `entry` and
	// `seconds` are where "play" goes on.
	bool going = false;
	uint64_t entry = 0;                // the entry heard, or being opened, or waited at; 0: none (waiting: the first)
	double seconds = 0;                // where in it: what is heard, or where it is to begin
	double length = 0;                 // how long it is, once it has been opened; 0: not known, or a station
	bool paused = false;               // (of what goes on: a queue that waits is not paused)
	double volume_db = 0;              // 0 full volume, -100 silence
	// To stop when the track heard has ended: for one stop. (Of a queue that waits: when the entry it
	// goes on with has ended, as another output is told that takes it over.)
	bool stop_after = false;
	// `entry` comes by itself and is not heard yet; the one before it has just ended, and is what the
	// listener still sees: "next", "previous" and a jump are about that one. 0: none.
	uint64_t ended = 0;
	double ended_at = 0, ended_length = 0;
	// Nothing of `entry` is heard yet, and it comes because it follows this one in the queue (that one
	// ended, or "next" was pressed in it): what is put between the two comes first. 0: asked for itself.
	uint64_t after = 0;
	// Waiting only because it was told to stop after the track that has just ended: taken back in time, it goes on.
	bool held_back = false;
	size_t hint = 0;                   // where `entry` was last seen in the queue (a queue may be a whole library)
};

// The place of an entry in a queue; its size: not in it.
size_t place_in(const std::vector<QueueEntry>& queue, uint64_t id, size_t hint = 0);

// From where it stands: the queue waits at this entry (0: at the first), not paused and with nothing to
// stop after; or it goes on with the one at this place (no place in the queue: it waits at the first).
Standing waits_at(const Standing& now, uint64_t entry, double seconds);
Standing goes_on_at(const Standing& now, const std::vector<QueueEntry>& queue, size_t place, double seconds);

// One thing asked of the player.
struct Asked {
	enum What {
		Next,          // the entry behind; behind the last one the first where the queue is repeated, else the end. Waiting, only the place moves
		Previous,      // the beginning of the entry, or within its first three seconds the one before it
		SeekBy, SeekTo,   // `value` seconds on from where it is, or to there. A station is heard as it comes: it stays
		Jump,          // the entry at `index`, from `value` seconds, not paused; no place in the queue: silence
		Go,            // "play" where it waits
		Pause,         // `on`: paused, or not
		TogglePause,
		Volume, VolumeStep,   // to `value` dB, or by so many
		StopAfter,     // `on`: to stop when the track heard has ended, or that taken back
		Edit,          // another `queue`: the entry stays what it was, wherever it stands now; taken out, the one at `index` comes in its place, from its beginning (no such place: the end)
		Play,          // another `queue`, and on with the entry at `index` of it, from `value` seconds, not paused
		Wait,          // another `queue` that waits there; `on`: and stops after that track, once it goes on
		Level, Settings, Repeats,   // another way of levelling, another setting of what is done to the sound or of repeating: they lead nowhere
	} what;
	double value = 0;
	size_t index = 0;
	bool on = false;
	std::shared_ptr<std::vector<QueueEntry>> queue = {};
	// The facts of the moment it was asked in (as_asked).
	Repeat repeat = Repeat::Off;       // how the queue was repeated
	uint64_t about = 0;                // the entry the listener saw,
	double at = 0;                     // and where it was in it
};

// The same, settled with the facts of the moment: `now` is where everything asked before it leads.
Asked as_asked(const Standing& now, Asked what, Repeat repeat);
// Where it leads from `now`, in the `queue` as it is until then.
Standing led(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue);
// Whether an output that is still being opened for `was` is opened for nothing once it stands at `now`.
bool leaves(const Standing& was, const Asked& what, const Standing& now);
// A station cannot be jumped in: a seek asked of it leads nowhere.
bool can_seek(const Standing& now, const std::vector<QueueEntry>& queue);

}  // namespace arietta
