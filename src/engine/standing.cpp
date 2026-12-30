// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/standing.h"

#include <algorithm>

#include "engine/radio.h"

namespace arietta {

size_t place_in(const std::vector<QueueEntry>& queue, uint64_t id, size_t hint) {
	if (id == 0) return queue.size();
	for (const size_t at : {hint, hint + 1})
		if (at < queue.size() && queue[at].id == id) return at;
	return (size_t)(std::find_if(queue.begin(), queue.end(), [&](const QueueEntry& e) { return e.id == id; }) - queue.begin());
}

Standing waits_at(const Standing& now, uint64_t entry, double seconds) {
	Standing s;
	s.volume_db = now.volume_db;
	s.entry = entry;
	s.seconds = entry != 0 ? std::max(0.0, seconds) : 0;
	return s;
}

Standing goes_on_at(const Standing& now, const std::vector<QueueEntry>& queue, size_t place, double seconds) {
	if (place >= queue.size()) return waits_at(now, 0, 0);
	Standing s = waits_at(now, queue[place].id, seconds);
	s.going = true;
	s.paused = now.paused;
	s.stop_after = now.stop_after;
	s.hint = place;
	return s;
}

namespace {

// The entry the listener sees, and where it is in it.
bool sees_the_one_before(const Standing& now) { return now.going && now.ended != 0; }
uint64_t seen(const Standing& now) { return sees_the_one_before(now) ? now.ended : now.entry; }
double seen_at(const Standing& now) { return sees_the_one_before(now) ? now.ended_at : now.seconds; }
double seen_length(const Standing& now) { return sees_the_one_before(now) ? now.ended_length : now.length; }

// Moved while it waits: what was asked for when it goes on (to stop after that track) stays asked.
Standing waits_in(const Standing& now, const std::vector<QueueEntry>& queue, size_t place, double seconds) {
	Standing s = waits_at(now, place < queue.size() ? queue[place].id : 0, seconds);
	s.stop_after = now.stop_after && s.entry != 0;
	s.hint = place;
	return s;
}

// The entry it was asked about; taken out since, the one that is seen now.
size_t asked_about(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue) {
	const size_t at = place_in(queue, what.about, now.hint);
	return at < queue.size() ? at : place_in(queue, seen(now), now.hint);
}

Standing after_next(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue) {
	const size_t at = asked_about(now, what, queue), n = queue.size();
	if (n == 0) return waits_at(now, 0, 0);
	if (!now.going) return waits_in(now, queue, at < n ? (at + 1) % n : std::min<size_t>(1, n - 1), 0);
	size_t to = std::min(at, n - 1) + 1;
	if (to >= n && what.repeat == Repeat::All) to = 0;
	// (Where the track has given way to that one by itself in the moment it was asked, it begins again:
	// it was the end of the track before that the listener heard, and not one to be passed over.)
	Standing s = goes_on_at(now, queue, to, 0);
	if (s.going) s.after = at < n ? queue[at].id : seen(now);
	return s;
}

Standing after_previous(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue) {
	const size_t at = asked_about(now, what, queue), n = queue.size();
	const size_t to = at >= n || at == 0 ? 0 : what.at > 3.0 && queue[at].id == what.about ? at : at - 1;
	return now.going ? goes_on_at(now, queue, to, 0) : waits_in(now, queue, to, 0);
}

Standing after_seek(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue) {
	if (!can_seek(now, queue)) return now;
	const size_t at = place_in(queue, seen(now), now.hint);
	double target = std::max(0.0, what.what == Asked::SeekBy ? seen_at(now) + what.value : what.value);
	if (!now.going) return waits_in(now, queue, at < queue.size() ? at : 0, target);
	const double length = seen_length(now);
	if (length > 1 && target > length - 1) target = length - 1;
	Standing s = goes_on_at(now, queue, at, target);
	s.length = length;
	return s;
}

Standing after_go(const Standing& now, const std::vector<QueueEntry>& queue) {
	if (now.going) return now;
	const size_t at = place_in(queue, now.entry, now.hint);
	Standing s = at < queue.size() ? goes_on_at(now, queue, at, now.seconds) : goes_on_at(now, queue, 0, 0);
	s.paused = false;                              // (one held back keeps its pause for being taken back; "play" plays)
	return s;
}

Standing after_stop_after(const Standing& now, bool on) {
	Standing s = now;
	if (on && now.going && now.ended != 0) {
		// The track it was about has ended, and the next was only being opened: that is where it stops.
		s.going = s.stop_after = false;
		s.held_back = true;
	} else if (on) {
		s.stop_after = now.stop_after || now.going;      // (with nothing playing there is nothing to stop after)
	} else {
		s.stop_after = false;
		if (now.held_back) s.going = true;
		s.held_back = false;
	}
	return s;
}

Standing after_edit(const Standing& now, const Asked& what) {
	const std::vector<QueueEntry>& queue = *what.queue;
	const size_t n = queue.size(), at = place_in(queue, now.entry, now.hint);
	Standing s = now;
	// What has ended keeps its place for a "next" and the like, or is done with if it was taken out.
	if (now.ended != 0 && place_in(queue, now.ended, now.hint) >= n) s.ended = 0;
	// Entries put between the one it follows and itself (or in its place) come first: they stand
	// behind what is heard, and would never be heard otherwise.
	if (now.going && now.after != 0) {
		const size_t follows = place_in(queue, now.after, now.hint) + 1;
		if (follows < n && at > follows) {
			s.entry = queue[follows].id;
			s.seconds = s.length = 0;
			s.hint = follows;
			return s;
		}
	}
	if (at < n) {
		s.hint = at;
		return s;
	}
	if (now.entry == 0 && !now.going) return s;
	return now.going ? goes_on_at(now, queue, what.index, 0) : waits_in(now, queue, what.index, 0);
}

}  // namespace

bool can_seek(const Standing& now, const std::vector<QueueEntry>& queue) {
	const size_t at = place_in(queue, seen(now), now.hint);
	if (!now.going || at >= queue.size()) return true;
	// (A file on a web server says how long it is, and can be jumped in.)
	return !is_stream_url(queue[at].ref.path) || seen_length(now) > 0;
}

Asked as_asked(const Standing& now, Asked what, Repeat repeat) {
	what.repeat = repeat;
	what.about = seen(now);
	what.at = seen_at(now);
	if (what.what == Asked::TogglePause) {
		what.what = Asked::Pause;
		what.on = !now.paused;
	}
	const bool step = what.what == Asked::VolumeStep;
	if (step) what.value += now.volume_db;
	if (step || what.what == Asked::Volume) {
		// Below -60 dB there is nothing worth having: the next step down is silence, the next up -60.
		if (what.value < -60.0) what.value = step && what.value > now.volume_db ? -60.0 : -100.0;
		what.value = std::min(what.value, 0.0);
		what.what = Asked::Volume;
	}
	return what;
}

Standing led(const Standing& now, const Asked& what, const std::vector<QueueEntry>& queue) {
	Standing s = now;
	switch (what.what) {
	case Asked::Next: return after_next(now, what, queue);
	case Asked::Previous: return after_previous(now, what, queue);
	case Asked::SeekBy:
	case Asked::SeekTo: return after_seek(now, what, queue);
	case Asked::Jump:
		if (what.index < queue.size() || now.going) s = goes_on_at(now, queue, what.index, what.value);
		else s.held_back = s.stop_after = false;           // told to stop while it waits, it waits where it does, and nothing sets it going but "play"
		s.paused = false;
		return s;
	case Asked::Go: return after_go(now, queue);
	case Asked::StopAfter: return after_stop_after(now, what.on);
	case Asked::Edit: return after_edit(now, what);
	case Asked::Play:
		s = goes_on_at(now, *what.queue, what.index, what.value);
		s.paused = false;
		return s;
	case Asked::Wait:
		s = waits_in(now, *what.queue, what.index, what.value);
		s.stop_after = what.on && s.entry != 0;
		return s;
	case Asked::Pause: s.paused = what.on && now.going; return s;
	case Asked::Volume: s.volume_db = what.value; return s;
	case Asked::TogglePause:           // (settled when they were asked)
	case Asked::VolumeStep:
	case Asked::Level:
	case Asked::Settings:
	case Asked::Repeats: break;
	}
	return now;
}

bool leaves(const Standing& was, const Asked& what, const Standing& now) {
	if (was.going != now.going || was.entry != now.entry) return true;
	return now.going && (what.what == Asked::Next || what.what == Asked::Previous || what.what == Asked::Jump || what.what == Asked::Play);
}

}  // namespace arietta
