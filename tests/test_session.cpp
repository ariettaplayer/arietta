// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The session (a player that stays, with the queue as a listener sees it) on the fake output, and
// the output that plays into nothing.
#include <gtest/gtest.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "engine/net.h"
#include "engine/null_output.h"
#include "engine/pcm_to_dsd.h"
#include "engine/player.h"
#include "engine/session.h"
#include "fake_output.h"
#include "test_files.h"

using namespace arietta;
namespace fs = std::filesystem;
using test_files::Bytes;

namespace {

constexpr size_t kSecond = 8000 * 2;       // mono, 16 bits, 8 kHz

struct Tune {
	QueueItem item;
	Bytes audio;
};

Tune tune(const std::string& name, double seconds, unsigned seed, int64_t library_track = 0) {
	std::mt19937 rng(seed);
	Bytes audio((size_t)(seconds * 8000) * 2);
	for (auto& b : audio) b = (uint8_t)rng();
	Tune t;
	t.item.ref = {test_files::write_file("session-" + name + ".wav", test_files::wav(1, 8000, 16, audio))};
	t.item.title = name;
	t.item.library_track = library_track;
	t.item.seconds = seconds;
	t.audio = audio;
	return t;
}

Bytes operator+(Bytes a, const Bytes& b) {
	a.insert(a.end(), b.begin(), b.end());
	return a;
}

bool wait_for(const std::function<bool()>& what, int ms = 5000) {
	for (int i = 0; i < ms; ++i) {
		if (what()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return what();
}

struct Rig {
	std::shared_ptr<fake::State> out = std::make_shared<fake::State>();
	std::mutex mutex;
	std::vector<std::pair<int64_t, bool>> heard_tracks;       // on_heard
	std::vector<std::string> errors;
	std::atomic<int> track_events{0}, queue_events{0};
	std::unique_ptr<Session> session;

	explicit Rig(bool manual = false, size_t capacity = SIZE_MAX) {
		out->manual = manual;
		out->capacity = capacity;
		SessionEvents on;
		on.on_track = [this] { ++track_events; };
		on.on_queue = [this] { ++queue_events; };
		on.on_error = [this](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		on.on_heard = [this](int64_t track, bool heard) {
			std::lock_guard lock(mutex);
			heard_tracks.emplace_back(track, heard);
		};
		session = std::make_unique<Session>(std::make_unique<fake::Output>(out), std::move(on));
		session->seed_shuffle(7);
	}
	std::vector<std::string> titles() {
		std::vector<std::string> names;
		for (const QueueItem& i : session->state().queue) names.push_back(i.title);
		return names;
	}
	std::string current() {
		const SessionState s = session->state();
		return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
	}
	uint64_t id_of(const std::string& title) {
		for (const QueueItem& i : session->state().queue)
			if (i.title == title) return i.id;
		return 0;
	}
	Bytes all_heard() {
		Bytes all;
		for (const auto& s : out->snapshot()) all.insert(all.end(), s.heard.begin(), s.heard.end());
		return all;
	}
	bool idle() { return wait_for([&] { return !session->state().playing && !out->snapshot_open(); }); }
	// Manual output: play until nothing more comes.
	void play_out() {
		ASSERT_TRUE(wait_for([&] {
			out->play(SIZE_MAX);
			return !session->state().playing && !out->snapshot_open();
		}));
	}
	std::vector<std::pair<int64_t, bool>> counted() {
		std::lock_guard lock(mutex);
		return heard_tracks;
	}
};

using Names = std::vector<std::string>;

}  // namespace

TEST(Session, PlaysAQueueAndStaysForTheNext) {
	const Tune a = tune("a", 0.4, 1), b = tune("b", 0.3, 2), c = tune("c", 0.2, 3);
	Rig rig;
	EXPECT_FALSE(rig.session->state().playing);
	rig.session->play({a.item, b.item, c.item}, 1);              // from the second entry
	ASSERT_TRUE(wait_for([&] { return rig.all_heard().size() == b.audio.size() + c.audio.size(); }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.all_heard(), b.audio + c.audio);
	SessionState s = rig.session->state();
	EXPECT_EQ(s.current, -1);
	EXPECT_EQ(s.queue.size(), 3u);                               // the queue is still there
	EXPECT_NE(s.queue[0].id, 0u);
	// Any entry of it can be played again, and a new queue takes the place of the old.
	rig.session->play_entry(rig.id_of("a"));
	ASSERT_TRUE(wait_for([&] { return rig.all_heard().size() == 2 * (b.audio.size() + c.audio.size()) + a.audio.size(); }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.all_heard(), b.audio + c.audio + a.audio + b.audio + c.audio);
	rig.session->play({c.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->snapshot().size() == 3; }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.out->snapshot()[2].heard, c.audio);
	EXPECT_EQ(rig.titles(), (Names{"c"}));
	EXPECT_TRUE(rig.errors.empty());
	EXPECT_GE(rig.queue_events.load(), 2);
}

// After a start the queue waits as it was left, as in a pause, with nothing open in the player: "next", "previous" and
// a jump go by the entry that waits, nothing begins by itself, and "play" begins there. ("Previous" played the
// queue's last entry and "next" did nothing, 2026-12-26.)
TEST(Session, NextAndPreviousBeforeAnythingPlays) {
	const Tune a = tune("wait-a", 0.3, 51), b = tune("wait-b", 0.3, 52), c = tune("wait-c", 0.3, 53), d = tune("wait-d", 0.3, 54);
	Rig rig;
	rig.session->next();                                         // (an empty queue)
	rig.session->previous();
	rig.session->restore({a.item, b.item, c.item, d.item}, 1, 10);
	const auto waits = [&](int at, double seconds) {
		std::this_thread::sleep_for(std::chrono::milliseconds(60));
		const SessionState s = rig.session->state();
		EXPECT_FALSE(s.playing);
		EXPECT_EQ(s.resume, at);
		EXPECT_DOUBLE_EQ(s.resume_seconds, seconds);
		EXPECT_TRUE(rig.all_heard().empty()) << "nothing plays by itself";
	};
	waits(1, 10);
	rig.session->previous();
	waits(1, 0);                                                 // more than three seconds in: to its beginning
	rig.session->previous();
	waits(0, 0);
	rig.session->previous();
	waits(0, 0);
	for (int at : {1, 2, 3, 0, 1}) {                             // behind the last the first
		rig.session->next();
		waits(at, 0);
	}
	rig.session->next();
	rig.session->seek_to(0.1);
	waits(2, 0.1);
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.all_heard().size() >= c.audio.size() * 2 / 3 + d.audio.size(); }));
	ASSERT_TRUE(rig.idle());
	EXPECT_LT(rig.all_heard().size(), c.audio.size() + d.audio.size()) << "only those two, the first from its place";
	const size_t heard = rig.all_heard().size();
	const auto all = rig.all_heard();
	ASSERT_GE(all.size(), d.audio.size());
	EXPECT_TRUE(std::equal(d.audio.begin(), d.audio.end(), all.end() - (std::ptrdiff_t)d.audio.size()));
	// The queue has ended: the same again.
	rig.session->next();
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	EXPECT_EQ(rig.session->state().resume, 1);
	rig.session->previous();
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	EXPECT_EQ(rig.session->state().resume, 0);
	EXPECT_FALSE(rig.session->state().playing);
	EXPECT_EQ(rig.all_heard().size(), heard);
}

// The same in the moments after "stop", while the player is still letting go of its output (a player on the network
// takes seconds): "previous" and "next" go by what is shown then, and nothing plays again.
TEST(Session, NextAndPreviousRightAfterStop) {
	const Tune a = tune("stop-a", 0.3, 61), b = tune("stop-b", 0.3, 62), c = tune("stop-c", 0.3, 63);
	for (const bool back : {true, false}) {
		SCOPED_TRACE(back ? "previous" : "next");
		Rig rig(true);
		rig.session->play({a.item, b.item, c.item}, 1);
		ASSERT_TRUE(wait_for([&] { return rig.session->state().playing; }));
		rig.session->halt();
		if (back) rig.session->previous();
		else rig.session->next();
		ASSERT_TRUE(rig.idle());
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		const SessionState s = rig.session->state();
		EXPECT_FALSE(s.playing);
		EXPECT_EQ(s.resume, back ? 0 : 1);               // (after "stop" the queue waits at its first entry)
		EXPECT_EQ(rig.out->snapshot().size(), 1u) << "nothing was opened again";
		// And a click plays as ever.
		rig.session->play_entry(rig.id_of("stop-c"));
		ASSERT_TRUE(wait_for([&] { return rig.session->state().playing; }));
		EXPECT_EQ(rig.session->state().current, 2);
		rig.session->previous();
		ASSERT_TRUE(wait_for([&] { return rig.session->state().current == 1; }));
	}
}

// A library folder found again elsewhere: the entries queued from it are moved there, others not,
// and they play from there (every sample heard, in order).
TEST(Session, EntriesFollowAFolderFoundElsewhere) {
	const fs::path old_place = test_files::temp_dir() / "session-relocate", new_place = test_files::temp_dir() / "session-relocated";
	fs::remove_all(old_place);
	fs::remove_all(new_place);
	fs::create_directories(old_place);
	const Tune a = tune("relocate/a", 0.3, 41), b = tune("relocate/b", 0.2, 42), elsewhere = tune("relocate-not", 0.2, 43);
	Rig rig;
	rig.session->restore({a.item, b.item, elsewhere.item}, 0, 0);
	fs::rename(old_place, new_place);
	const int events = rig.queue_events.load();
	rig.session->relocate(old_place.generic_string() + "/", new_place.generic_string());   // a trailing "/" is no folder of its own
	EXPECT_EQ(rig.queue_events.load(), events);
	rig.session->relocate(old_place.generic_string(), new_place.generic_string());
	EXPECT_EQ(rig.queue_events.load(), events + 1);
	const SessionState s = rig.session->state();
	ASSERT_EQ(s.queue.size(), 3u);
	EXPECT_EQ(s.queue[0].ref.path, (new_place / "a.wav").generic_string());
	EXPECT_EQ(s.queue[1].ref.path, (new_place / "b.wav").generic_string());
	EXPECT_EQ(s.queue[2].ref.path, elsewhere.item.ref.path);
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.all_heard().size() == a.audio.size() + b.audio.size() + elsewhere.audio.size(); }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.all_heard(), a.audio + b.audio + elsewhere.audio);
	EXPECT_TRUE(rig.errors.empty());
}

// Everything as DSD with the modulator chosen: the one that looks ahead where this computer keeps
// up with it (0), or the plain one of order 7 or 5; kept in the state and in what another player
// is set up with (the self-test's).
TEST(Session, EverythingAsDsdWithTheModulatorChosen) {
	const Tune a = tune("dsd-a", 0.3, 41);
	for (const unsigned order : {7u, 5u, 0u, 3u}) {
		// Played a little at a time: heard at once, the track could end between two looks, and
		// what plays (with its stages) is forgotten when playing ends. Under Wine a look comes
		// every 16 ms, and one run in five missed it.
		Rig rig(true);
		rig.session->set_dsd_output(2822400, order);
		const unsigned kept = order == 3 ? 0 : order;               // no such modulator: the usual one
		EXPECT_EQ(rig.session->state().to_dsd, 2822400u);
		EXPECT_EQ(rig.session->state().to_dsd_order, kept);
		rig.session->play({a.item});
		std::vector<std::string> stages;
		ASSERT_TRUE(wait_for([&] {
			stages = rig.session->state().now.stages;
			if (!stages.empty()) return true;
			rig.out->play(1024);
			return false;
		})) << order;
		rig.play_out();
		ASSERT_EQ(rig.out->snapshot().size(), 1u);
		EXPECT_EQ(rig.out->snapshot()[0].format.kind, SampleKind::DSD);
		const bool ahead = kept == 0 && PcmToDsd::look_ahead_keeps_up(2822400, 1);
		const std::string said = ahead ? "a modulator of order 8 that looks 64 samples ahead" : "a modulator of order " + std::to_string(kept == 0 ? 7 : kept) + " that keeps";
		EXPECT_NE(stages.back().find(said), std::string::npos) << order << ": " << stages.back();
		// Another player set up as this session is gets the same.
		Player other(std::make_unique<fake::Output>(std::make_shared<fake::State>()));
		rig.session->configuration()(other);
		EXPECT_EQ(other.dsd_output(), 2822400u);
	}
}

TEST(Session, TheQueueIsEditedWhileItPlays) {
	const Tune a = tune("A", 1.0, 11), b = tune("B", 0.5, 12), c = tune("C", 0.5, 13), d = tune("D", 0.5, 14), e = tune("E", 0.5, 15);
	Rig rig(true, kSecond / 4);
	rig.session->play({a.item, b.item, c.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= kSecond / 4; }));
	ASSERT_EQ(rig.out->play(2000), 2000u);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "A"; }));
	rig.session->append({d.item});
	rig.session->play_next({e.item});
	EXPECT_EQ(rig.titles(), (Names{"A", "E", "B", "C", "D"}));
	rig.session->remove(rig.id_of("B"));
	rig.session->move(rig.id_of("D"), 1);
	EXPECT_EQ(rig.titles(), (Names{"A", "D", "E", "C"}));
	EXPECT_EQ(rig.session->state().current, 0);
	rig.session->move(rig.id_of("A"), 2);                        // what is being heard can be moved too
	EXPECT_EQ(rig.titles(), (Names{"D", "E", "A", "C"}));
	EXPECT_EQ(rig.session->state().current, 2);
	rig.play_out();
	EXPECT_EQ(rig.out->discard_count(), 0);                      // none of this touched the music
	EXPECT_EQ(rig.all_heard(), a.audio + c.audio);
}

// Several entries chosen at once: taken out in one change, or moved behind what is heard in
// the order they stand; what is heard is never moved, and taken out it gives way to the first
// that followed it and stays.
TEST(Session, SeveralEntriesAtOnce) {
	const Tune a = tune("A", 1.0, 31), b = tune("B", 0.5, 32), c = tune("C", 0.5, 33), d = tune("D", 0.5, 34), e = tune("E", 0.5, 35),
	           f = tune("F", 0.5, 36);
	Rig rig(true, kSecond / 4);
	rig.session->play({a.item, b.item, c.item, d.item, e.item, f.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= kSecond / 4; }));
	ASSERT_EQ(rig.out->play(2000), 2000u);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "A"; }));
	const int events = rig.queue_events.load();
	rig.session->move_next({rig.id_of("F"), rig.id_of("A"), rig.id_of("D")});
	EXPECT_EQ(rig.titles(), (Names{"A", "D", "F", "B", "C", "E"}));
	EXPECT_EQ(rig.queue_events.load(), events + 1);
	rig.session->remove({rig.id_of("F"), rig.id_of("C"), 999999});
	EXPECT_EQ(rig.titles(), (Names{"A", "D", "B", "E"}));
	EXPECT_EQ(rig.queue_events.load(), events + 2);
	EXPECT_EQ(rig.out->discard_count(), 0);                      // none of that touched the music
	// What is heard goes with the one after it: on with the next that stays.
	rig.session->remove({rig.id_of("A"), rig.id_of("D")});
	EXPECT_EQ(rig.titles(), (Names{"B", "E"}));
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);                                       // (the player waits for room to take requests)
		return rig.out->discard_count() == 1 && rig.current() == "B";
	}));
	rig.session->remove(std::vector<uint64_t>{});                // nothing: no change
	EXPECT_EQ(rig.titles(), (Names{"B", "E"}));
	rig.play_out();
	EXPECT_TRUE(rig.errors.empty());
}

// "Play next" of thousands of tracks into the queue of a whole library: at once, and the player is not kept waiting.
TEST(Session, ManyNextInAVeryLongQueue) {
	const Tune a = tune("long-a", 1.0, 41), b = tune("long-b", 0.5, 42);
	Rig rig(true, kSecond / 4);
	std::vector<QueueItem> library(100000, b.item), chosen(5000, b.item);
	library[0] = a.item;
	for (size_t i = 0; i < chosen.size(); ++i) chosen[i].title = "next " + std::to_string(i);
	rig.session->play(library);
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= kSecond / 4; }));
	ASSERT_EQ(rig.out->play(2000), 2000u);
	ASSERT_TRUE(wait_for([&] { return rig.current() == a.item.title; }));
	const auto began = std::chrono::steady_clock::now();
	rig.session->play_next(chosen);
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
	std::printf("    5,000 into 100,000: %.0f ms\n", took * 1000);
	EXPECT_LT(took, 0.5);
	const Names titles = rig.titles();
	ASSERT_EQ(titles.size(), 105000u);
	EXPECT_EQ(titles[0], a.item.title);
	for (size_t i = 0; i < chosen.size(); ++i) ASSERT_EQ(titles[1 + i], "next " + std::to_string(i));
	EXPECT_EQ(titles[5001], b.item.title);
}

TEST(Session, TakingAwayWhatIsBeingHeard) {
	const Tune a = tune("ra", 1.0, 21), b = tune("rb", 0.5, 22), c = tune("rc", 0.5, 23);
	Rig rig(true);
	rig.session->play({a.item, b.item, c.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= 2 * kSecond; }));
	ASSERT_EQ(rig.out->play(4000), 4000u);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "ra"; }));
	rig.session->remove(rig.id_of("ra"));                        // on with the one that followed it
	ASSERT_TRUE(wait_for([&] { return rig.out->discard_count() == 1; }));
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);
		return rig.current() == "rb";
	}));
	rig.session->clear();                                         // nothing left: silence
	ASSERT_TRUE(rig.idle());
	EXPECT_TRUE(rig.titles().empty());
	const Bytes heard = rig.all_heard();
	ASSERT_GE(heard.size(), 4000u);
	EXPECT_EQ(Bytes(heard.begin(), heard.begin() + 4000), Bytes(a.audio.begin(), a.audio.begin() + 4000));
	EXPECT_EQ(Bytes(heard.begin() + 4000, heard.end()), Bytes(b.audio.begin(), b.audio.begin() + (long)(heard.size() - 4000)));
}

// An output that fails for good while it plays (a DAC unplugged), seen from the session: the
// reason said once, nothing playing, the queue and the entry heard as they were; "play" tries the
// output once, says it is gone, and does not try again by itself; when it is back, "play" goes on
// where that entry was heard (it began the entry again until 2026-12-12). No test above the
// player failed an output, and the stand-in's every failure was got over by the next open.
TEST(Session, AnOutputThatFailsForGood) {
	const Tune a = tune("ga", 1.0, 31), b = tune("gb", 0.5, 32);
	Rig rig(true);
	rig.session->play({a.item, b.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= kSecond; }));
	ASSERT_EQ(rig.out->play(4000), 4000u);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "ga"; }));
	rig.out->fail_for_good();
	ASSERT_TRUE(rig.idle());
	{
		std::lock_guard lock(rig.mutex);
		ASSERT_EQ(rig.errors.size(), 1u);
		EXPECT_NE(rig.errors[0].find("the test output was told to fail"), std::string::npos) << rig.errors[0];
	}
	EXPECT_EQ(rig.titles(), (Names{"ga", "gb"}));
	const double place = rig.session->state().resume_seconds;
	EXPECT_NEAR(place, 0.25, 0.01) << "the place heard was not kept";
	const int opens = rig.out->open_count();
	wait_for([] { return false; }, 300);
	EXPECT_EQ(rig.out->open_count(), opens) << "the output was tried again by itself";
	// "Play": tried once, said, still at rest.
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.out->open_count() == opens + 1; }));
	ASSERT_TRUE(wait_for([&] {
		std::lock_guard lock(rig.mutex);
		return rig.errors.size() == 2;
	}));
	{
		std::lock_guard lock(rig.mutex);
		EXPECT_NE(rig.errors[1].find("the test output is gone"), std::string::npos) << rig.errors[1];
	}
	ASSERT_TRUE(rig.idle());
	wait_for([] { return false; }, 1000);
	EXPECT_EQ(rig.out->open_count(), opens + 1) << "the output was tried again by itself";
	EXPECT_EQ(rig.titles(), (Names{"ga", "gb"}));
	EXPECT_NEAR(rig.session->state().resume_seconds, place, 0.001);
	// Back: "play" goes on where the entry was heard, and on.
	rig.out->come_back();
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.session->state().playing && rig.current() == "ga"; }));
	rig.play_out();
	const auto streams = rig.out->snapshot();
	ASSERT_GE(streams.size(), 2u);
	const size_t from = (size_t)std::llround(place * 8000) * 2;
	EXPECT_TRUE(streams.back().heard == Bytes(a.audio.begin() + (std::ptrdiff_t)from, a.audio.end()) + b.audio) << "not on from the place";
}

// The same while paused (a DAC unplugged during a pause), with everything decoded already (the
// player waits for the stream to play out) and with more to decode (it waits in its pause): said
// once, at rest, the place kept, and "play" goes on there once the output is back. In its pause
// the player did not look at the output, and the failure was found only at "play".
// An output that stops taking audio while a stream plays out says so when it is asked whether it has
// finished: it has not, and the track was not heard to its end.
TEST(Session, AnOutputThatFailsWhileTheEndPlaysOut) {
	for (const char* after : {"nothing", "another format", "a stop"}) {
		SCOPED_TRACE(after);
		const Tune a = tune("wa", 0.6, 41);
		Tune b = tune("wb", 0.6, 42);
		const auto state = std::make_shared<fake::State>();
		state->manual = true;
		std::mutex mutex;
		std::vector<Listened> heard;
		std::vector<std::string> errors;
		SessionEvents on;
		on.on_listened = [&](const Listened& l) {
			std::lock_guard lock(mutex);
			heard.push_back(l);
		};
		on.on_error = [&](const std::string& e) {
			std::lock_guard lock(mutex);
			errors.push_back(e);
		};
		Session session(std::make_unique<fake::Output>(state), std::move(on));
		std::vector<QueueItem> queue{a.item};
		if (std::string(after) == "another format")
			b.item.ref = {test_files::write_file("session-wb-16k.wav", test_files::wav(1, 16000, 16, b.audio))};
		if (std::string(after) != "nothing") queue.push_back(b.item);
		session.play(queue);
		if (std::string(after) == "a stop") session.set_stop_after(true);
		if (std::string(after) == "a stop") {
			// What waits, not all that was ever written: the next track may have been decoded when the
			// stop came, and is dropped then, with the first one's rest written again.
			ASSERT_TRUE(wait_for([&] { return state->queued_bytes() == a.audio.size(); }));
		} else {
			ASSERT_TRUE(wait_for([&] { return state->is_finishing(); }));
		}
		ASSERT_EQ(state->play(3200), 3200u);                 // 0.2 of 0.6 s
		ASSERT_TRUE(wait_for([&] { return session.state().position > 0.19; }));
		{
			std::lock_guard lock(state->mutex);
			state->stuck_at_the_end = true;
		}
		wait_for([&] {
			std::lock_guard lock(mutex);
			return !errors.empty() || !heard.empty();
		});
		{
			std::lock_guard lock(state->mutex);
			state->stuck_at_the_end = false;       // whatever is opened after it is no concern of this test
		}
		ASSERT_TRUE(wait_for([&] {
			std::lock_guard lock(mutex);
			return !heard.empty();
		}));
		std::lock_guard lock(mutex);
		ASSERT_FALSE(errors.empty()) << "not a word of the audio that was not heard";
		EXPECT_NE(errors[0].find("the test output was told to fail"), std::string::npos) << errors[0];
		EXPECT_FALSE(heard[0].ended) << "a track of which a third was heard counts as heard to its end";
		EXPECT_NEAR(heard[0].left_at, 0.2, 0.05);
	}
}

TEST(Session, StopAfterThisTrackAskedWhileItIsBeingOpened) {
	const Tune a = tune("oa", 0.3, 51), b = tune("ob", 0.3, 52);
	Rig rig;
	rig.out->opening_takes = 300;
	rig.session->set_stop_after(true);
	EXPECT_FALSE(rig.session->state().stop_after) << "nothing plays and nothing is about to";
	rig.session->play({a.item, b.item});
	rig.session->set_stop_after(true);
	EXPECT_TRUE(rig.session->state().stop_after) << "not heard yet, but on its way";
	ASSERT_TRUE(wait_for([&] { return !rig.all_heard().empty(); }));      // (until then it looks idle)
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.all_heard(), a.audio);
	EXPECT_FALSE(rig.session->state().stop_after) << "it holds for one stop";
}

TEST(Session, AnOutputThatFailsForGoodWhilePaused) {
	for (const double seconds : {1.0, 3.0}) {
		SCOPED_TRACE(seconds < 2 ? "all decoded" : "more to decode");
		const Tune a = tune("pa", seconds, 33), b = tune("pb", 0.5, 34);
		Rig rig(true);
		rig.session->play({a.item, b.item});
		ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= kSecond / 4; }));
		ASSERT_EQ(rig.out->play(4000), 4000u);
		ASSERT_TRUE(wait_for([&] { return rig.current() == "pa"; }));
		rig.session->set_paused(true);
		ASSERT_TRUE(wait_for([&] { return rig.session->state().paused; }));
		rig.out->fail_for_good();
		ASSERT_TRUE(rig.idle()) << "a failed output was not noticed during the pause";
		{
			std::lock_guard lock(rig.mutex);
			ASSERT_EQ(rig.errors.size(), 1u);
		}
		EXPECT_EQ(rig.titles(), (Names{"pa", "pb"}));
		const double place = rig.session->state().resume_seconds;
		EXPECT_NEAR(place, 0.25, 0.01) << "the place heard was not kept";
		const int opens = rig.out->open_count();
		wait_for([] { return false; }, 300);
		EXPECT_EQ(rig.out->open_count(), opens) << "the output was tried again by itself";
		rig.out->come_back();
		rig.session->resume();
		ASSERT_TRUE(wait_for([&] { return rig.session->state().playing && rig.current() == "pa"; }));
		rig.play_out();
		const auto streams = rig.out->snapshot();
		ASSERT_GE(streams.size(), 2u);
		const size_t from = (size_t)std::llround(place * 8000) * 2;
		EXPECT_TRUE(streams.back().heard == Bytes(a.audio.begin() + (std::ptrdiff_t)from, a.audio.end()) + b.audio) << "not on from the place";
	}
}

TEST(Session, ShuffleAndBack) {
	std::vector<Tune> tunes;
	std::vector<QueueItem> items;
	Names natural;
	for (int i = 0; i < 8; ++i) {
		tunes.push_back(tune("s" + std::to_string(i), 0.25, 30 + (unsigned)i));
		items.push_back(tunes.back().item);
		natural.push_back("s" + std::to_string(i));
	}
	Rig rig(true, kSecond / 8);
	rig.session->play(items, 3);
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);
		return rig.current() == "s3";
	}));
	// Shuffling leaves what is being heard and what came before where they are, and mixes the rest.
	rig.session->set_shuffle(true);
	Names mixed = rig.titles();
	ASSERT_EQ(mixed.size(), 8u);
	EXPECT_EQ(Names(mixed.begin(), mixed.begin() + 4), (Names{"s0", "s1", "s2", "s3"}));
	EXPECT_NE(mixed, natural);
	Names sorted = mixed;
	std::sort(sorted.begin(), sorted.end());
	EXPECT_EQ(sorted, natural);                                   // everything once
	EXPECT_EQ(rig.current(), "s3");
	EXPECT_TRUE(rig.session->state().shuffle);
	// What is added while shuffling is mixed in behind what is being heard.
	const Tune extra = tune("s8", 0.25, 39);
	rig.session->append({extra.item});
	EXPECT_EQ(rig.titles().size(), 9u);
	EXPECT_EQ(rig.titles()[3], "s3");
	// Switched off: the order the queue was made in, and the music where it was.
	rig.session->set_shuffle(false);
	natural.push_back("s8");
	EXPECT_EQ(rig.titles(), natural);
	EXPECT_EQ(rig.current(), "s3");
	EXPECT_EQ(rig.session->state().current, 3);
	EXPECT_EQ(rig.out->discard_count(), 0);
	// A queue begun while shuffling: the chosen entry first, the others after it in any order.
	rig.session->set_shuffle(true);
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() > 0; }));
	rig.session->play(items, 5);
	ASSERT_TRUE(wait_for([&] {
		if (rig.out->discard_count() == 0) rig.out->play(50);    // the player gets to it once it can write again
		return rig.out->discard_count() == 1;
	}));
	const size_t before = rig.all_heard().size();
	const Names begun = rig.titles();
	ASSERT_EQ(begun.size(), 8u);
	EXPECT_EQ(begun[0], "s5");
	rig.play_out();
	size_t total = 0;
	for (const Tune& t : tunes) total += t.audio.size();
	const Bytes heard = rig.all_heard();
	ASSERT_EQ(heard.size() - before, total);                      // every one of them was played, once
	EXPECT_EQ(Bytes(heard.begin() + (long)before, heard.begin() + (long)(before + tunes[5].audio.size())), tunes[5].audio);
}

// An order made by hand is the queue's own: shuffled and back, it is that again. (It was the order the
// entries had come in.)
TEST(Session, AnOrderMadeByHandOutlivesShuffling) {
	std::vector<Tune> tunes;
	std::vector<QueueItem> items;
	for (int i = 0; i < 6; ++i) {
		tunes.push_back(tune("h" + std::to_string(i), 0.25, 60 + (unsigned)i));
		items.push_back(tunes.back().item);
	}
	Rig rig(true, kSecond / 8);
	rig.session->play({items[0], items[1], items[2], items[3], items[4]});
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);
		return rig.current() == "h0";
	}));
	rig.session->play_next({items[5]});
	rig.session->move(rig.session->state().queue[5].id, 2);
	const Names by_hand = rig.titles();
	ASSERT_EQ(by_hand, (Names{"h0", "h5", "h4", "h1", "h2", "h3"}));
	for (int i = 0; i < 3; ++i) {
		rig.session->set_shuffle(true);
		rig.session->set_shuffle(false);
		EXPECT_EQ(rig.titles(), by_hand);
	}
}

// "Clear" while nothing plays is no reason to pass over the next skip.
TEST(Session, ASkipAfterClearingAnIdleQueueCounts) {
	const Tune a = tune("ia", 2.0, 71, 7), b = tune("ib", 2.0, 72, 8);
	Rig rig(true);
	rig.session->clear();
	rig.session->play({a.item, b.item});
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(64);
		return rig.current() == "ia";
	}));
	ASSERT_TRUE(wait_for([&] { return rig.session->state().position > 0; }));
	rig.session->next();
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(64);
		return rig.current() == "ib";
	}));
	ASSERT_TRUE(wait_for([&] { return !rig.counted().empty(); }));
	EXPECT_EQ(rig.counted(), (std::vector<std::pair<int64_t, bool>>{{7, false}}));
}

// A track of the library counts as heard once half of it was, and as left if another was chosen before that.
// Shuffled by albums: each album stays together and in its order, the albums change places, and
// the album being heard is heard out first.
TEST(Session, ShufflesByAlbums) {
	std::vector<QueueItem> queue;
	const auto add = [&](const std::string& name, const std::string& group, const std::string& folder = "one") {
		Tune t = tune(folder + "/" + name, 0.2, (unsigned)queue.size() + 300);
		t.item.title = name;
		t.item.group = group;
		queue.push_back(t.item);
	};
	std::filesystem::create_directories(test_files::temp_dir() / "session-one");
	std::filesystem::create_directories(test_files::temp_dir() / "session-two");
	for (const char* name : {"a1", "a2", "a3"}) add(name, "album a");
	for (const char* name : {"b1", "b2"}) add(name, "album b");
	for (const char* name : {"c1", "c2", "c3"}) add(name, "album c");
	for (const char* name : {"d1"}) add(name, "album d");
	// Entries that name no album go by the folder they lie in.
	for (const char* name : {"e1", "e2"}) add(name, "", "two");
	const auto albums_of = [](const std::vector<std::string>& titles) {
		// The order of the albums, and that each is whole and in order: "a1 a2 a3" gives "a".
		std::string order;
		for (size_t i = 0; i < titles.size(); ++i) {
			if (i == 0 || titles[i][0] != titles[i - 1][0]) order += titles[i][0];
			else EXPECT_EQ(titles[i][1], titles[i - 1][1] + 1) << titles[i - 1] << " before " << titles[i];
		}
		return order;
	};
	// Room for the whole queue: an output that never plays and is full holds the player in its
	// write, and the next queue would wait there for ever (a test of the queue's order, not of the
	// sound; a decoder fast enough to fill one second before the next play() showed it).
	Rig rig(true);
	rig.session->set_shuffle_mode(Shuffle::Albums);
	EXPECT_EQ(rig.session->state().shuffle_mode, Shuffle::Albums);
	EXPECT_TRUE(rig.session->state().shuffle);
	rig.session->play(queue, 4);                                   // from "b2"
	ASSERT_TRUE(wait_for([&] { return rig.current() == "b2"; }));
	std::vector<std::string> titles = rig.titles();
	ASSERT_EQ(titles.size(), 11u);
	EXPECT_EQ(titles[0], "b2");
	EXPECT_EQ(titles.back(), "b1");                                // what came before it in its album is not lost: it comes last
	std::string order = albums_of(std::vector<std::string>(titles.begin() + 1, titles.end() - 1));
	EXPECT_EQ(order.size(), 4u);                                   // a, c, d, e: each once, each whole
	std::string sorted = order;
	std::sort(sorted.begin(), sorted.end());
	EXPECT_EQ(sorted, "acde");
	EXPECT_NE(order, "acde");                                      // (with this seed) not in the order they came in
	// Seeds differ, orders differ: it is a shuffle.
	std::set<std::string> seen;
	for (uint32_t seed = 1; seed <= 12; ++seed) {
		rig.session->seed_shuffle(seed);
		rig.session->play(queue, 0);
		ASSERT_TRUE(wait_for([&] { return rig.current() == "a1" && rig.titles().size() == 11; }));
		titles = rig.titles();
		EXPECT_EQ((std::vector<std::string>(titles.begin(), titles.begin() + 3)), (std::vector<std::string>{"a1", "a2", "a3"}));   // the album being heard is heard out
		seen.insert(albums_of(titles));
	}
	EXPECT_GT(seen.size(), 4u);
	// More music added: it takes its place among the albums, whole.
	rig.session->seed_shuffle(3);
	rig.session->play(std::vector<QueueItem>(queue.begin(), queue.begin() + 5), 0);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "a1" && rig.titles().size() == 5; }));
	rig.session->append(std::vector<QueueItem>(queue.begin() + 5, queue.end()));
	titles = rig.titles();
	ASSERT_EQ(titles.size(), 11u);
	EXPECT_EQ(albums_of(titles).size(), 5u);
	EXPECT_EQ(albums_of(titles)[0], 'a');
	// From albums to single tracks and off again: back in the order the queue was made in.
	rig.session->set_shuffle_mode(Shuffle::Tracks);
	EXPECT_EQ(rig.titles()[0], "a1");
	EXPECT_NE(rig.titles(), titles);
	rig.session->set_shuffle_mode(Shuffle::Off);
	EXPECT_EQ(rig.titles(), (std::vector<std::string>{"a1", "a2", "a3", "b1", "b2", "c1", "c2", "c3", "d1", "e1", "e2"}));
	EXPECT_FALSE(rig.session->state().shuffle);
	// One album alone is not shuffled at all.
	rig.session->set_shuffle_mode(Shuffle::Albums);
	rig.session->play(std::vector<QueueItem>(queue.begin() + 5, queue.begin() + 8), 0);
	ASSERT_TRUE(wait_for([&] { return rig.current() == "c1"; }));
	EXPECT_EQ(rig.titles(), (std::vector<std::string>{"c1", "c2", "c3"}));
}

// "Stop after this track": it plays to its end, nothing follows, and "play" goes on with what
// would have come. It holds for one stop.
TEST(Session, StopsAfterTheTrackBeingHeard) {
	const std::vector<Tune> q = {tune("sa0", 0.4, 320, 1), tune("sa1", 0.4, 321, 2), tune("sa2", 0.4, 322, 3)};
	Rig rig(true, kSecond / 8);
	// The output takes little at a time, so the player is never far ahead of what is heard; a
	// track is the one being heard once a little of it has been played.
	const auto hears = [&](const char* title) {
		return wait_for([&] {
			rig.out->play(100);
			return rig.current() == title;
		});
	};
	rig.session->set_stop_after(true);                             // nothing plays: there is nothing to stop after
	EXPECT_FALSE(rig.session->state().stop_after);
	rig.session->play({q[0].item, q[1].item, q[2].item});
	ASSERT_TRUE(hears("sa0"));
	rig.session->set_stop_after(true);
	EXPECT_TRUE(rig.session->state().stop_after);
	rig.play_out();
	EXPECT_EQ(rig.all_heard(), q[0].audio);
	SessionState s = rig.session->state();
	EXPECT_FALSE(s.playing);
	EXPECT_FALSE(s.stop_after);                                    // it has done what it was for
	EXPECT_EQ(s.resume, 1);                                        // "play" goes on with the second
	EXPECT_EQ(s.resume_seconds, 0);
	EXPECT_EQ(rig.counted(), (std::vector<std::pair<int64_t, bool>>{{1, true}}));
	rig.session->resume();
	ASSERT_TRUE(hears("sa1"));
	rig.play_out();
	EXPECT_EQ(rig.all_heard(), q[0].audio + q[1].audio + q[2].audio);
	// Asked and taken back: nothing stops.
	rig.session->play({q[0].item, q[1].item});
	ASSERT_TRUE(hears("sa0"));
	rig.session->set_stop_after(true);
	rig.session->set_stop_after(false);
	EXPECT_FALSE(rig.session->state().stop_after);
	rig.play_out();
	EXPECT_EQ(rig.session->state().resume, 0);                     // the queue played out: "play" begins it again
	// Halted while it was set: it does not wait for the next thing that plays.
	rig.session->play({q[0].item, q[1].item});
	ASSERT_TRUE(hears("sa0"));
	rig.session->set_stop_after(true);
	rig.session->halt();
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);                                       // (the player sees what is asked once the output takes what it holds)
		return !rig.session->state().playing && !rig.out->snapshot_open();
	}));
	EXPECT_FALSE(rig.session->state().stop_after);
	rig.session->play({q[1].item, q[2].item});
	ASSERT_TRUE(hears("sa1"));
	rig.play_out();
	const Bytes all = rig.all_heard();
	EXPECT_EQ(Bytes(all.end() - (long)(q[1].audio.size() + q[2].audio.size()), all.end()), q[1].audio + q[2].audio);
}

// Everything equally loud, through the session: what the queue's maker knows about each entry's
// loudness goes to the player with it.
TEST(Session, PlaysEquallyLoud) {
	std::vector<Tune> q = {tune("lv0", 0.3, 330), tune("lv1", 0.3, 331)};
	for (size_t i = 0; i < q.size(); ++i) {
		q[i].item.loudness.has_track = true;
		q[i].item.loudness.track_gain_db = i == 0 ? -6.0 : -10.0;
		q[i].item.loudness.track_peak = 0.5;
	}
	Rig rig;
	EXPECT_EQ(rig.session->state().level, LevelMode::Off);
	rig.session->set_level(LevelMode::Track);
	EXPECT_EQ(rig.session->state().level, LevelMode::Track);
	rig.session->play({q[0].item, q[1].item});
	ASSERT_TRUE(wait_for([&] { return rig.out->snapshot().size() == 1; }));
	ASSERT_TRUE(rig.idle());
	const auto streams = rig.out->snapshot();
	ASSERT_EQ(streams.size(), 1u);
	EXPECT_EQ(streams[0].format.pcm, PcmFormat::F32);
	std::vector<float> heard(streams[0].heard.size() / 4);
	std::memcpy(heard.data(), streams[0].heard.data(), heard.size() * 4);
	ASSERT_EQ(heard.size(), (q[0].audio.size() + q[1].audio.size()) / 2);
	const auto sample = [](const Bytes& audio, size_t i, double db) {
		int16_t v;
		std::memcpy(&v, audio.data() + i * 2, 2);
		return (float)(v / 32768.0 * std::pow(10.0, db / 20.0));
	};
	for (size_t i = 0; i < q[0].audio.size() / 2; ++i) ASSERT_EQ(heard[i], sample(q[0].audio, i, -6.0)) << i;
	const size_t second = q[0].audio.size() / 2;
	for (size_t i = 100; i < q[1].audio.size() / 2; ++i) ASSERT_EQ(heard[second + i], sample(q[1].audio, i, -10.0)) << i;
	// As loud as streaming services make it (-14 LUFS): 4 dB louder than ReplayGain's -18, and
	// the second track, whose peak is 0.5, is raised only as far as that allows (6 dB, to -4).
	rig.session->set_level_target(-14);
	EXPECT_EQ(rig.session->state().level_target, -14);
	rig.session->play({q[0].item, q[1].item});
	ASSERT_TRUE(wait_for([&] { return rig.out->snapshot().size() == 2; }));
	ASSERT_TRUE(rig.idle());
	{
		const auto louder = rig.out->snapshot()[1];
		std::vector<float> got(louder.heard.size() / 4);
		std::memcpy(got.data(), louder.heard.data(), got.size() * 4);
		ASSERT_EQ(got.size(), heard.size());
		for (size_t i = 0; i < q[0].audio.size() / 2; ++i) ASSERT_EQ(got[i], sample(q[0].audio, i, -2.0)) << i;
		for (size_t i = 100; i < q[1].audio.size() / 2; ++i) ASSERT_EQ(got[second + i], sample(q[1].audio, i, -6.0)) << i;
	}
	rig.session->set_level_target(-18);
	// Off again: the files as they are.
	rig.session->set_level(LevelMode::Off);
	rig.session->play({q[0].item});
	ASSERT_TRUE(wait_for([&] { return rig.out->snapshot().size() == 3; }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.out->snapshot()[2].heard, q[0].audio);
}

TEST(Session, CountsWhatWasHeard) {
	const Tune a = tune("ca", 2.0, 41, 7), b = tune("cb", 2.0, 42, 8), c = tune("cc", 1.0, 43, 9), d = tune("cd", 1.0, 44, 0);
	Rig rig(true);
	rig.session->play({a.item, b.item, c.item, d.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->written_bytes() >= 6 * kSecond; }));
	ASSERT_EQ(rig.out->play(kSecond * 5 / 4), kSecond * 5 / 4);  // more than half of the first
	ASSERT_TRUE(wait_for([&] { return rig.session->state().position >= 1.2; }));
	rig.session->next();
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(64);
		return rig.current() == "cb";
	}));
	ASSERT_TRUE(wait_for([&] { return rig.session->state().position > 0; }));
	rig.session->next();                                          // left almost at once
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(64);
		return rig.current() == "cc";
	}));
	rig.play_out();                                               // the third and the fourth to their ends
	ASSERT_TRUE(wait_for([&] { return rig.counted().size() == 3; }));
	EXPECT_EQ(rig.counted(), (std::vector<std::pair<int64_t, bool>>{{7, true}, {8, false}, {9, true}}));   // the fourth is not of the library
}

// How long each entry was heard, for a record of what was listened to: the time it played, not
// the place it had got to. On the output that plays at the speed of time, since time is the point.
// Whoever looks often says which queue it has, and is not handed the same one again: a queue
// of a whole library is not copied four times a second.
TEST(Session, TheQueueIsHandedOutOnlyWhenItChanged) {
	const auto items = [](int n, unsigned seed) {
		std::vector<QueueItem> out;
		for (int i = 0; i < n; ++i) out.push_back(tune("handed-" + std::to_string(seed) + "-" + std::to_string(i), 0.2, seed + (unsigned)i).item);
		return out;
	};
	Session session(std::make_unique<NullOutput>(), {});
	const SessionState empty = session.state();
	EXPECT_NE(empty.queue_version, 0u);
	EXPECT_FALSE(empty.queue_kept);
	session.restore(items(3, 900), 0, 0);
	const SessionState first = session.state(empty.queue_version);
	EXPECT_FALSE(first.queue_kept);
	ASSERT_EQ(first.queue.size(), 3u);
	EXPECT_NE(first.queue_version, empty.queue_version);
	const SessionState again = session.state(first.queue_version);
	EXPECT_TRUE(again.queue_kept);
	EXPECT_TRUE(again.queue.empty());
	EXPECT_EQ(again.queue_version, first.queue_version);
	EXPECT_EQ(session.state().queue.size(), 3u);                 // asked without saying which: all of it
	// Every change is another queue: one more, one fewer, another order, another way of shuffling.
	uint64_t have = first.queue_version;
	const auto changed = [&](const char* what) {
		const SessionState now = session.state(have);
		EXPECT_FALSE(now.queue_kept) << what;
		EXPECT_NE(now.queue_version, have) << what;
		have = now.queue_version;
		return now;
	};
	session.append(items(1, 950));
	const SessionState four = changed("append");
	ASSERT_EQ(four.queue.size(), 4u);
	session.move(four.queue[3].id, 0);
	changed("move");
	session.remove(four.queue[3].id);
	changed("remove");
	session.set_shuffle_mode(Shuffle::Tracks);
	changed("shuffle");
	session.clear();
	EXPECT_TRUE(changed("clear").queue.empty());
	// Another session's queue is never taken for this one's.
	Session other(std::make_unique<NullOutput>(), {});
	EXPECT_FALSE(other.state(have).queue_kept);
	EXPECT_NE(other.state().queue_version, have);
}

// An output that fails in the middle of a track, is to be opened again and is gone: the track was left there, not heard to its
// end; and "play" afterwards goes on with the same hearing, which is one play in all.
TEST(Session, AFailureInTheMiddleIsNoEndAndNoSecondPlay) {
	const Tune a = tune("mid", 8.0, 91, 5);
	auto out = std::make_shared<fake::State>();
	out->manual = true;
	std::mutex mutex;
	std::vector<Listened> left;
	int plays = 0;
	SessionEvents on;
	on.on_listened = [&](const Listened& l) { std::lock_guard lock(mutex); left.push_back(l); };
	on.on_heard = [&](int64_t, bool heard) { std::lock_guard lock(mutex); plays += heard; };
	Session session(std::make_unique<fake::Output>(out), std::move(on));
	const auto to = [&](double seconds) {
		while (session.state().position < seconds - 0.01) {
			const double at = session.state().position;
			out->play(4000);
			if (!wait_for([&] { return session.state().position > at + 0.2; }, 3000)) return false;
		}
		return true;
	};
	session.play({a.item});
	ASSERT_TRUE(wait_for([&] { return session.state().playing && out->written_bytes() >= 100000; }));
	ASSERT_TRUE(to(2));
	out->fail_for_good();
	out->fail_for_now();
	ASSERT_TRUE(wait_for([&] { return !session.state().goes_on && !session.state().playing; }));
	{
		std::lock_guard lock(mutex);
		ASSERT_EQ(left.size(), 1u);
		EXPECT_FALSE(left[0].ended);
		EXPECT_NEAR(left[0].left_at, 2, 0.05);
		EXPECT_EQ(plays, 0);
	}
	// On, to beyond the half: a play. Failed once more, and on to the end: still one.
	for (const double until : {5.0, 8.0}) {
		out->come_back();
		session.resume();
		ASSERT_TRUE(wait_for([&] { return session.state().playing; }));
		if (until < 8) {
			ASSERT_TRUE(to(until));
			out->fail_for_good();
		} else {
			ASSERT_TRUE(wait_for([&] { out->play(SIZE_MAX); return !session.state().playing && !session.state().goes_on; }));
		}
		ASSERT_TRUE(wait_for([&] { return !session.state().playing; }));
		std::lock_guard lock(mutex);
		EXPECT_EQ(plays, 1) << until;
	}
}

// Asked for at its very end while nothing plays, a track gives not a sample: that is no play.
TEST(Session, NothingHeardIsNoPlay) {
	Rig rig(true);
	const Tune a = tune("na", 1.0, 92, 5), b = tune("nb", 1.0, 93, 6);
	rig.session->restore({a.item, b.item}, 0, 0, Shuffle::Off);
	rig.session->seek_to(1.0);
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.current() == "nb"; }));
	for (const auto& [track, heard] : rig.counted()) EXPECT_FALSE(track == 5 && heard);
	rig.play_out();
	EXPECT_EQ(rig.counted().back(), (std::pair<int64_t, bool>(6, true)));
}

// Another output with nothing in the queue: the way of shuffling is still the listener's.
TEST(Session, ShufflingIsTakenOverWithAnEmptyQueue) {
	Rig one, two;
	one.session->set_shuffle_mode(Shuffle::Albums);
	two.session->take_over(one.session->state(), one.session->close());
	EXPECT_EQ(two.session->state().shuffle_mode, Shuffle::Albums);
}

// A library folder that moved: the sheet a queued track was opened by moves with it.
TEST(Session, TheSheetOfAnEntryMovesWithTheFolder) {
	Rig rig(true);
	Tune a = tune("sheeted", 1.0, 94);
	a.item.ref.path = "/old/set/disc/mark.wav", a.item.ref.sheet = "/old/album.cue";
	rig.session->restore({a.item}, 0, 0, Shuffle::Off);
	rig.session->relocate("/old", "/new");
	EXPECT_EQ(rig.session->state().queue.at(0).ref.path, "/new/set/disc/mark.wav");
	EXPECT_EQ(rig.session->state().queue.at(0).ref.sheet, "/new/album.cue");
}

TEST(Session, SaysHowLongEachEntryWasHeard) {
	Tune a = tune("ha", 1.2, 71, 5), b = tune("hb", 4.0, 72, 0), c = tune("hc", 8.0, 73, 6);
	a.item.artist = "An Artist";
	a.item.album = "An Album";
	std::mutex mutex;
	std::vector<Listened> heard;
	SessionEvents on;
	on.on_listened = [&](const Listened& l) {
		std::lock_guard lock(mutex);
		heard.push_back(l);
	};
	Session session(std::make_unique<NullOutput>(), on);
	const auto current = [&] {
		const SessionState s = session.state();
		return s.current >= 0 ? s.queue[(size_t)s.current].title : std::string();
	};
	session.play({a.item, b.item, c.item});
	// The first to its end; the second left after most of a second.
	ASSERT_TRUE(wait_for([&] { return current() == "hb" && session.state().position > 0.7; }, 8000));
	session.next();
	// The third: a pause in it, then a jump over five of its eight seconds, then to its end.
	ASSERT_TRUE(wait_for([&] { return current() == "hc" && session.state().position > 0.3; }, 8000));
	session.set_paused(true);
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(700));
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return session.state().position > 1.0; }, 8000));
	session.seek_to(6.5);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 8000));
	std::lock_guard lock(mutex);
	ASSERT_EQ(heard.size(), 3u);
	EXPECT_EQ(heard[0].title, "ha");
	EXPECT_EQ(heard[0].artist, "An Artist");
	EXPECT_EQ(heard[0].album, "An Album");
	EXPECT_EQ(heard[0].library_track, 5);
	EXPECT_NE(heard[0].path.find("session-ha.wav"), std::string::npos);
	EXPECT_TRUE(heard[0].counted);
	EXPECT_NEAR(heard[0].seconds, 1.2, 0.2);
	EXPECT_NEAR(heard[0].duration, 1.2, 0.01);
	EXPECT_FALSE(heard[0].dsd);
	EXPECT_TRUE(heard[0].whole_numbers);
	EXPECT_FALSE(heard[0].codec.empty());
	EXPECT_TRUE(heard[0].ended);
	EXPECT_EQ(heard[1].title, "hb");
	EXPECT_EQ(heard[1].library_track, 0);                         // not of a library: said all the same
	EXPECT_FALSE(heard[1].counted);
	EXPECT_FALSE(heard[1].ended);
	EXPECT_NEAR(heard[1].left_at, heard[1].seconds, 0.3);         // where it was left
	EXPECT_GT(heard[1].seconds, 0.4);
	EXPECT_LT(heard[1].seconds, 1.6);
	EXPECT_EQ(heard[2].title, "hc");
	EXPECT_TRUE(heard[2].counted);
	EXPECT_GT(heard[2].seconds, 1.8);                             // a second before the jump, a second and a half behind it ...
	EXPECT_LT(heard[2].seconds, 4.0);                             // ... and neither the pause nor the five seconds jumped over
}

// A play is what was heard, not the place a track was left at: a jump far into a track that is
// then left at once is none.
TEST(Session, AJumpFarIntoATrackIsNoPlay) {
	Tune a = tune("ja", 6.0, 74, 5), b = tune("jb", 3.0, 75, 6);
	std::mutex mutex;
	std::vector<Listened> heard;
	SessionEvents on;
	on.on_listened = [&](const Listened& l) {
		std::lock_guard lock(mutex);
		heard.push_back(l);
	};
	Session session(std::make_unique<NullOutput>(), on);
	session.play({a.item, b.item});
	ASSERT_TRUE(wait_for([&] { return session.state().position > 0.3; }, 8000));
	session.seek_to(4.5);
	ASSERT_TRUE(wait_for([&] { return session.state().position > 4.6; }, 8000));
	session.next();
	ASSERT_TRUE(wait_for([&] { std::lock_guard lock(mutex); return !heard.empty(); }, 8000));
	std::lock_guard lock(mutex);
	EXPECT_FALSE(heard[0].counted) << heard[0].seconds << " s heard of 6";
	EXPECT_LT(heard[0].seconds, 2.0);
}

// The output changed in mid-song is another session: one hearing is one play, whether the first
// part was long enough for one already or only both together are; and no skip.
TEST(Session, ASongHeardAcrossTwoOutputsIsOnePlay) {
	Tune a = tune("xa", 2.4, 76, 5), b = tune("xb", 2.0, 77, 6);
	for (const double change_at : {1.5, 0.7}) {
		std::mutex mutex;
		std::vector<Listened> heard;
		std::vector<bool> plays;
		SessionEvents on;
		on.on_listened = [&](const Listened& l) {
			std::lock_guard lock(mutex);
			if (l.library_track == 5) heard.push_back(l);
		};
		on.on_heard = [&](int64_t track, bool play) {
			std::lock_guard lock(mutex);
			if (track == 5) plays.push_back(play);
		};
		auto first = std::make_unique<Session>(std::make_unique<NullOutput>(), on);
		first->play({a.item, b.item});
		ASSERT_TRUE(wait_for([&] { return first->state().position > change_at; }, 8000));
		const SessionState before = first->state();
		const Hearing so_far = first->close();
		first.reset();
		EXPECT_EQ(so_far.entry, before.current_id);
		EXPECT_EQ(so_far.counted, change_at > 1.2);
		// A session that only held it meanwhile (the silent check of a device) hands it on.
		auto holding = std::make_unique<Session>(std::make_unique<NullOutput>(), on);
		holding->restore(before.queue, 0, before.position, before.shuffle_mode, so_far);
		const uint64_t held_as = holding->state().queue[0].id;
		const Hearing kept = holding->close();
		EXPECT_EQ(kept.entry, held_as);
		EXPECT_DOUBLE_EQ(kept.seconds, so_far.seconds);
		Session second(std::make_unique<NullOutput>(), on);
		second.restore(before.queue, 0, before.position, before.shuffle_mode, kept);
		second.resume();
		// Counted already: to its end, which alone would be a play. Not yet: left when both parts make one.
		if (change_at < 1.2) {
			ASSERT_TRUE(wait_for([&] { return second.state().position > 1.7; }, 8000));
			second.next();
		}
		ASSERT_TRUE(wait_for([&] { return second.state().current == 1; }, 8000));
		std::lock_guard lock(mutex);
		ASSERT_EQ(heard.size(), 2u);
		EXPECT_EQ((int)heard[0].counted + (int)heard[1].counted, 1) << "changed at " << change_at;
		EXPECT_EQ(plays, std::vector<bool>{true}) << "changed at " << change_at;
	}
}

// An entry started from a place (where it was left before, library.h) plays from there, by a new
// queue and by a jump in the queue, and says where it was left again.
TEST(Session, AnEntryStartedFromAPlace) {
	Tune a = tune("fa", 4.0, 81), b = tune("fb", 4.0, 82);
	std::mutex mutex;
	std::vector<Listened> heard;
	std::vector<std::pair<size_t, double>> announced;   // the entry and the place said when it was announced
	std::atomic<Session*> me{nullptr};
	SessionEvents on;
	on.on_listened = [&](const Listened& l) {
		std::lock_guard lock(mutex);
		heard.push_back(l);
	};
	on.on_track = [&] {
		if (Session* s = me.load()) {
			const SessionState now = s->state();
			std::lock_guard lock(mutex);
			if (now.playing) announced.emplace_back(now.current, now.position);
		}
	};
	Session session(std::make_unique<NullOutput>(), on);
	me = &session;
	session.play({a.item, b.item}, 1, 2.5);
	ASSERT_TRUE(wait_for([&] { const SessionState s = session.state(); return s.current == 1 && s.position > 0; }, 8000));
	EXPECT_GE(session.state().position, 2.5);
	const uint64_t first = session.state().queue[0].id;
	session.play_entry(first, 3.0);
	ASSERT_TRUE(wait_for([&] { const SessionState s = session.state(); return s.current == 0 && s.position > 0; }, 8000));
	EXPECT_GE(session.state().position, 3.0);
	// (It is told a moment after it is so.)
	ASSERT_TRUE(wait_for([&] { std::lock_guard lock(mutex); return announced.size() >= 2; }, 2000));
	{
		// The place is said with the entry, not a moment later (the window's bar showed 0 until
		// the next report, a quarter of a second).
		std::lock_guard lock(mutex);
		ASSERT_GE(announced.size(), 2u);
		EXPECT_EQ(announced[0].first, 1u);
		EXPECT_NEAR(announced[0].second, 2.5, 0.01);
		EXPECT_EQ(announced[1].first, 0u);
		EXPECT_NEAR(announced[1].second, 3.0, 0.01);
	}
	ASSERT_TRUE(wait_for([&] { std::lock_guard lock(mutex); return !heard.empty(); }, 8000));
	std::lock_guard lock(mutex);
	EXPECT_EQ(heard[0].title, "fb");
	EXPECT_FALSE(heard[0].ended);
	EXPECT_GE(heard[0].left_at, 2.5);
	EXPECT_LT(heard[0].left_at, 3.5);
}

TEST(Session, RepeatsAndReportsItsState) {
	const Tune a = tune("pa", 0.25, 51), b = tune("pb", 0.25, 52);
	Rig rig(true, kSecond / 8);
	rig.session->set_repeat(Player::Repeat::All);
	rig.session->set_volume_db(-12);
	rig.session->play({a.item, b.item});
	const size_t round = a.audio.size() + b.audio.size();
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(1000);
		return rig.out->written_bytes() >= 2 * round + 1000;
	}));
	SessionState s = rig.session->state();
	EXPECT_TRUE(s.playing);
	EXPECT_EQ(s.repeat, Player::Repeat::All);
	EXPECT_DOUBLE_EQ(s.volume_db, -12);
	EXPECT_EQ(s.now.codec, "PCM_S16LE");
	EXPECT_NEAR(s.duration, 0.25, 1e-6);
	EXPECT_FALSE(s.now.output_path.empty());
	EXPECT_NEAR(s.now.own_gain, std::pow(10.0, -12.0 / 20.0), 1e-4) << "Arietta's volume, for the window's step";
	rig.session->set_paused(true);
	ASSERT_TRUE(wait_for([&] {
		rig.out->play(100);                                       // the player hears of it once it can write again
		return rig.session->state().paused;
	}));
	rig.session->toggle_pause();
	ASSERT_TRUE(wait_for([&] { return !rig.session->state().paused; }));
	rig.session->set_repeat(Player::Repeat::Off);
	rig.play_out();
	EXPECT_EQ(rig.all_heard().size() % round, 0u);
	EXPECT_GE(rig.all_heard().size(), 2 * round);
	// A file that is not there is said and passed over.
	QueueItem gone;
	gone.ref = {(test_files::temp_dir() / "session-gone.wav").generic_string()};
	const size_t streams = rig.out->snapshot().size();
	rig.session->play({gone, a.item});
	ASSERT_TRUE(wait_for([&] { return rig.out->snapshot().size() > streams; }));
	rig.play_out();
	EXPECT_EQ(rig.errors.size(), 1u);
	EXPECT_EQ(rig.out->snapshot().back().heard, a.audio);
}

// A queue taken up shuffled (another output, the next start): in the order the listener had, and
// still shuffled, so that the bar says so and what comes later is mixed in.
TEST(Session, TakenUpShuffledAsItWas) {
	const Tune a = tune("ta", 0.25, 81), b = tune("tb", 0.25, 82), c = tune("tc", 0.25, 83), d = tune("td", 0.25, 84);
	Rig rig;
	rig.session->restore({c.item, a.item, d.item, b.item}, 1, 0, Shuffle::Albums);
	const SessionState s = rig.session->state();
	EXPECT_EQ(s.shuffle_mode, Shuffle::Albums);
	EXPECT_TRUE(s.shuffle);
	EXPECT_EQ(rig.titles(), (Names{"tc", "ta", "td", "tb"}));
	EXPECT_EQ(s.resume, 1);
	// Switched off: the order it was taken up in is the order it was made in, as far as this session knows.
	rig.session->set_shuffle_mode(Shuffle::Off);
	EXPECT_EQ(rig.titles(), (Names{"tc", "ta", "td", "tb"}));
	rig.session->restore({a.item}, 0, 0);
	EXPECT_EQ(rig.session->state().shuffle_mode, Shuffle::Off);
}

// The queue of last time is there again without anything playing, and "play" goes on where the listener was.
TEST(Session, ContinuesWhereItWasLeft) {
	const Tune a = tune("la", 0.5, 71), b = tune("lb", 1.0, 72), c = tune("lc", 0.5, 73);
	Rig rig;
	rig.session->restore({a.item, b.item, c.item}, 1, 0.25);
	std::this_thread::sleep_for(std::chrono::milliseconds(120));
	EXPECT_TRUE(rig.out->snapshot().empty());                    // no device was opened
	SessionState s = rig.session->state();
	EXPECT_FALSE(s.playing);
	EXPECT_EQ(s.queue.size(), 3u);
	EXPECT_EQ(s.resume, 1);
	EXPECT_DOUBLE_EQ(s.resume_seconds, 0.25);
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return !rig.out->snapshot().empty(); }));
	ASSERT_TRUE(rig.idle());
	EXPECT_EQ(rig.all_heard(), Bytes(b.audio.begin() + kSecond / 4, b.audio.end()) + c.audio);
	// After the queue has played out, "play" begins it again from the top.
	s = rig.session->state();
	EXPECT_EQ(s.resume, 0);
	EXPECT_DOUBLE_EQ(s.resume_seconds, 0);
	const size_t before = rig.all_heard().size();
	rig.session->resume();
	ASSERT_TRUE(wait_for([&] { return rig.all_heard().size() >= before + a.audio.size() + b.audio.size() + c.audio.size(); }));
	ASSERT_TRUE(rig.idle());
	// With nothing in the queue there is nothing to continue.
	rig.session->clear();
	EXPECT_EQ(rig.session->state().resume, -1);
	rig.session->resume();
	// A place that is not in the queue means its beginning.
	rig.session->restore({a.item}, 7, 3.0);
	EXPECT_EQ(rig.session->state().resume, 0);
	EXPECT_DOUBLE_EQ(rig.session->state().resume_seconds, 0);
}

// The output that plays into nothing does so at the speed of time, and stands still during a pause.
TEST(NullOutput, PlaysAtTheSpeedOfTime) {
	const Tune a = tune("null", 0.6, 61);
	SessionEvents none;
	Session session(std::make_unique<NullOutput>(), none);
	const auto begun = std::chrono::steady_clock::now();
	session.play({a.item});
	ASSERT_TRUE(wait_for([&] { return session.state().playing && session.state().position > 0.05; }));
	session.set_paused(true);
	ASSERT_TRUE(wait_for([&] { return session.state().paused; }));
	const double held = session.state().position;
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	EXPECT_NEAR(session.state().position, held, 0.05);
	session.set_paused(false);
	ASSERT_TRUE(wait_for([&] { return !session.state().playing; }, 4000));
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
	EXPECT_GT(took, 0.6 + 0.25);                                  // the length of the file and most of the pause
	EXPECT_LT(took, 3.0);
	EXPECT_NE(session.state().queue.size(), 0u);
}

// Entries take new names where they are (a disc's, looked up after it was queued); what they are
// stays as it was, and the queue is another one for whoever looks.
TEST(Session, EntriesAreRenamedWhereTheyAre) {
	const Tune a = tune("a", 0.3, 1), b = tune("b", 0.3, 2);
	Rig rig;
	rig.session->restore({a.item, b.item}, 0, 0);
	const SessionState before = rig.session->state();
	const int events = rig.queue_events.load();
	rig.session->rename([](QueueItem& q) {
		if (q.title != "b") return false;
		q.title = "Bee";
		q.album = "Letters";
		q.ref.path = "/elsewhere";                 // not taken: what it is stays
		return true;
	});
	const SessionState after = rig.session->state(before.queue_version);
	EXPECT_FALSE(after.queue_kept);
	ASSERT_EQ(after.queue.size(), 2u);
	EXPECT_EQ(after.queue[0].title, "a");
	EXPECT_EQ(after.queue[1].title, "Bee");
	EXPECT_EQ(after.queue[1].album, "Letters");
	EXPECT_EQ(after.queue[1].ref.path, b.item.ref.path);
	EXPECT_EQ(after.queue[1].id, before.queue[1].id);
	EXPECT_GT(rig.queue_events.load(), events);
	// Nothing changed: no new queue.
	rig.session->rename([](QueueItem&) { return false; });
	EXPECT_TRUE(rig.session->state(after.queue_version).queue_kept);
}

// Changes of the queue while nothing is heard, or while the entry asked for is still being opened
// (a receiver, a player on the network: seconds), go by the entry "play" goes on with, as they go
// by the one being heard while one is.
namespace {

// t0 .. t9, each with samples of its own; and by them, what was heard.
struct Ten {
	std::vector<Tune> tunes;
	std::vector<QueueItem> items;
	Tune added = tune("NEW", 0.1, 200, 11);
	Ten() {
		for (int i = 0; i < 10; ++i) {
			tunes.push_back(tune("t" + std::to_string(i), 0.1, 100 + (unsigned)i, i + 1));
			items.push_back(tunes.back().item);
		}
	}
	// The names of the tunes heard, whole and one after the other; "?" for anything else.
	Names heard(Rig& rig) const {
		const Bytes all = rig.all_heard();
		Names names;
		for (size_t at = 0; at < all.size();) {
			const auto is_at = [&](const Tune& t) { return at + t.audio.size() <= all.size() && std::equal(t.audio.begin(), t.audio.end(), all.begin() + (long)at); };
			const auto found = std::find_if(tunes.begin(), tunes.end(), is_at);
			if (found == tunes.end() && !is_at(added)) {
				names.push_back("?");
				break;
			}
			const Tune& t = found == tunes.end() ? added : *found;
			names.push_back(t.item.title);
			at += t.audio.size();
		}
		return names;
	}
	// "Play" with what the queue is now, to its end.
	Names play(Rig& rig) const {
		rig.session->resume();
		EXPECT_TRUE(wait_for([&] { return !rig.all_heard().empty(); }));
		EXPECT_TRUE(rig.idle());
		return heard(rig);
	}
};

// An output that takes a while to open.
struct SlowToOpen final : Output {
	fake::Output in;
	std::chrono::milliseconds takes;
	SlowToOpen(std::shared_ptr<fake::State> s, std::chrono::milliseconds t) : in(std::move(s)), takes(t) {}
	bool open(const AudioFormat& f, std::string* e) override {
		std::this_thread::sleep_for(takes);
		return in.open(f, e);
	}
	void close() override { in.close(); }
	bool is_open() const override { return in.is_open(); }
	const AudioFormat& format() const override { return in.format(); }
	bool write(const uint8_t* d, size_t b, const std::atomic<bool>& a) override { return in.write(d, b, a); }
	void finish() override { in.finish(); }
	bool finished() const override { return in.finished(); }
	void discard() override { in.discard(); }
	void set_paused(bool p) override { in.set_paused(p); }
	double bytes_per_second() const override { return in.bytes_per_second(); }
	uint64_t written_bytes() const override { return in.written_bytes(); }
	uint64_t played_bytes() const override { return in.played_bytes(); }
	bool failed() const override { return in.failed(); }
	std::string last_error() const override { return in.last_error(); }
	bool set_gain(double g) override { return in.set_gain(g); }
	OutputPath path() const override { return in.path(); }
};

}  // namespace

TEST(Session, TheQueueChangedWhileNothingPlays) {
	const Ten ten;
	const auto restored = [&](Rig& rig) { rig.session->restore(ten.items, 4, 0.05); };
	{
		Rig rig;                                     // nothing changed: from the place in t4 on
		restored(rig);
		rig.session->resume();
		ASSERT_TRUE(wait_for([&] { return !rig.all_heard().empty(); }));
		ASSERT_TRUE(rig.idle());
		EXPECT_EQ(rig.all_heard().size(), ten.tunes[4].audio.size() * 11 / 2);
	}
	{
		Rig rig;
		rig.session->restore(ten.items, 4, 0);
		rig.session->play_next({ten.added.item});
		EXPECT_EQ(rig.titles(), (Names{"t0", "t1", "t2", "t3", "t4", "NEW", "t5", "t6", "t7", "t8", "t9"}));
		EXPECT_EQ(ten.play(rig), (Names{"t4", "NEW", "t5", "t6", "t7", "t8", "t9"}));
	}
	{
		Rig rig;
		rig.session->restore(ten.items, 4, 0);
		EXPECT_EQ(rig.session->move_next({rig.id_of("t8"), rig.id_of("t4"), rig.id_of("t1")}), 2u);     // (t4 stays where it is)
		EXPECT_EQ(ten.play(rig), (Names{"t4", "t1", "t8", "t5", "t6", "t7", "t9"}));
	}
	// The entry to go on with taken out: the one that followed it, from its beginning.
	for (const bool several : {false, true}) {
		Rig rig;
		restored(rig);
		if (several) EXPECT_EQ(rig.session->remove(std::vector<uint64_t>{rig.id_of("t4"), rig.id_of("t2"), rig.id_of("t5")}), 3u);
		else rig.session->remove(rig.id_of("t4"));
		const SessionState s = rig.session->state();
		ASSERT_GE(s.resume, 0);
		EXPECT_EQ(s.queue[(size_t)s.resume].title, several ? "t6" : "t5");
		EXPECT_EQ(s.resume_seconds, 0);
		EXPECT_EQ(ten.play(rig), several ? (Names{"t6", "t7", "t8", "t9"}) : (Names{"t5", "t6", "t7", "t8", "t9"}));
	}
	{
		Rig rig;                                     // another one taken out: the place stays
		restored(rig);
		rig.session->remove(rig.id_of("t1"));
		EXPECT_EQ(rig.session->remove(std::vector<uint64_t>{rig.id_of("t0"), rig.id_of("t9")}), 2u);
		const SessionState s = rig.session->state();
		EXPECT_EQ(s.queue[(size_t)s.resume].title, "t4");
		EXPECT_NEAR(s.resume_seconds, 0.05, 1e-9);
	}
}

TEST(Session, ShufflingWhileNothingPlaysLosesNothingOfWhatWasToCome) {
	const Ten ten;
	int last = 0, last_of_an_ended_queue = 0;
	for (uint32_t seed = 1; seed <= 30; ++seed) {
		Session session(std::make_unique<NullOutput>(), {});
		session.seed_shuffle(seed);
		session.restore(ten.items, 4, 0);
		session.set_shuffle_mode(Shuffle::Tracks);
		SessionState s = session.state();
		ASSERT_EQ(s.resume, 4);
		std::set<std::string> to_come;
		for (size_t i = 4; i < s.queue.size(); ++i) to_come.insert(s.queue[i].title);
		EXPECT_EQ(to_come, (std::set<std::string>{"t4", "t5", "t6", "t7", "t8", "t9"}));
		// What is added is mixed into what is to come (session.h, restore).
		session.append({ten.added.item});
		s = session.state();
		EXPECT_EQ(s.queue[(size_t)s.resume].title, "t4");
		last += s.queue.back().title == "NEW";
		// The same for a queue that has played out: "play" begins at its first entry.
		Session ended(std::make_unique<NullOutput>(), {});
		ended.seed_shuffle(seed);
		ended.restore(ten.items, SIZE_MAX, 0, Shuffle::Tracks);
		ended.append({ten.added.item});
		s = ended.state();
		EXPECT_EQ(s.queue.front().title, "t0");
		last_of_an_ended_queue += s.queue.back().title == "NEW";
	}
	EXPECT_LT(last, 20);
	EXPECT_LT(last_of_an_ended_queue, 20);
}

TEST(Session, TheQueueChangedWhileTheOutputIsStillOpening) {
	const Ten ten;
	const auto slow = [&](Rig& rig) { rig.session = std::make_unique<Session>(std::make_unique<SlowToOpen>(rig.out, std::chrono::milliseconds(400)), SessionEvents{}); };
	const auto to_the_end = [&](Rig& rig, const std::string& last) {
		return wait_for([&] {
			const Names heard = ten.heard(rig);
			return !heard.empty() && heard.back() == last && !rig.session->state().playing && !rig.out->snapshot_open();
		});
	};
	{
		Rig rig;
		slow(rig);
		rig.session->play({ten.items[0], ten.items[1], ten.items[2]}, 1);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		EXPECT_EQ(rig.session->state().resume, 1);      // what was asked for, until it is heard
		rig.session->play_next({ten.added.item});
		EXPECT_TRUE(to_the_end(rig, "t2"));
		EXPECT_EQ(ten.heard(rig), (Names{"t1", "NEW", "t2"}));
		EXPECT_EQ(rig.session->state().resume, 0);      // played out: from the beginning again
	}
	{
		Rig rig;                                     // the entry asked for goes, and one before it
		slow(rig);
		rig.session->restore(ten.items, 0, 0);
		rig.session->play_entry(rig.id_of("t5"));
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		EXPECT_EQ(rig.session->remove(std::vector<uint64_t>{rig.id_of("t2"), rig.id_of("t5"), rig.id_of("t7")}), 3u);
		EXPECT_TRUE(to_the_end(rig, "t9"));
		EXPECT_EQ(ten.heard(rig), (Names{"t6", "t8", "t9"}));
	}
	{
		// Another entry asked for while one is heard: "play next" is behind the one asked for.
		Rig rig(true);
		slow(rig);
		std::vector<QueueItem> items(ten.items.begin(), ten.items.begin() + 3);
		items.push_back(tune("other-rate", 0.1, 210).item);
		items[3].ref = {test_files::write_file("session-other-rate.wav", test_files::wav(1, 16000, 16, Bytes(1600)))};
		items.push_back(ten.items[4]);
		rig.session->play(items);
		ASSERT_TRUE(wait_for([&] {
			rig.out->play(16);
			return rig.current() == "t0";
		}));
		rig.session->play_entry(rig.id_of("other-rate"));
		ASSERT_TRUE(wait_for([&] { return !rig.out->snapshot_open(); }));     // the new stream is being opened
		rig.session->play_next({ten.added.item});
		EXPECT_EQ(rig.titles(), (Names{"t0", "t1", "t2", "other-rate", "NEW", "t4"}));
		rig.play_out();
	}
	// The same where the next track begins to be heard in the very moment another is asked for:
	// that it does is news from before the listener's word, which holds.
	for (int time = 0; time < 5; ++time) {
		Rig rig(true);
		slow(rig);
		std::vector<QueueItem> items(ten.items.begin(), ten.items.begin() + 4);
		items[3].ref = {test_files::write_file("session-other-rate.wav", test_files::wav(1, 16000, 16, Bytes(1600)))};
		rig.session->play(items);
		ASSERT_TRUE(wait_for([&] {
			rig.out->play(16);
			return rig.current() == "t0";
		}));
		const uint64_t third = rig.id_of("t3");
		rig.out->play(ten.tunes[0].audio.size());
		rig.session->play_entry(third);
		ASSERT_TRUE(wait_for([&] { return !rig.out->snapshot_open(); }));
		rig.session->play_next({ten.added.item});
		EXPECT_EQ(rig.titles(), (Names{"t0", "t1", "t2", "t3", "NEW"}));
		rig.play_out();
	}
}

// What is asked while the output of the next entry is being opened, however that entry came to be
// next: the one before it had ended, or "next", "previous" or a click left it.
namespace {

// The fake output, held in open() for as long as the test says. With `gives_up` it lets go when
// whoever waits gives up, as a player on the network does; else it takes its time all the same, as
// a sound card does.
struct Held {
	std::shared_ptr<fake::State> out = std::make_shared<fake::State>();
	std::atomic<bool> hold{false};
	std::atomic<int> opening{0};           // how often open() was entered
	std::atomic<bool> hold_close{false}, closing{false};   // the same in close()
	bool gives_up = false;
};
struct HeldOutput final : Output {
	fake::Output in;
	std::shared_ptr<Held> held;
	explicit HeldOutput(std::shared_ptr<Held> h) : in(h->out), held(std::move(h)) {}
	bool open(const AudioFormat& f, std::string* e) override {
		++held->opening;
		for (int ms = 0; held->hold && ms < 20000; ++ms) {
			if (held->gives_up && net::given_up()) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return in.open(f, e);
	}
	void close() override {
		held->closing = true;
		for (int ms = 0; held->hold_close && ms < 20000; ++ms) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		held->closing = false;
		in.close();
	}
	bool is_open() const override { return in.is_open(); }
	const AudioFormat& format() const override { return in.format(); }
	bool write(const uint8_t* d, size_t b, const std::atomic<bool>& a) override { return in.write(d, b, a); }
	void finish() override { in.finish(); }
	bool finished() const override { return in.finished(); }
	void discard() override { in.discard(); }
	void set_paused(bool p) override { in.set_paused(p); }
	double bytes_per_second() const override { return in.bytes_per_second(); }
	uint64_t written_bytes() const override { return in.written_bytes(); }
	uint64_t played_bytes() const override { return in.played_bytes(); }
	bool failed() const override { return in.failed(); }
	std::string last_error() const override { return in.last_error(); }
	bool set_gain(double g) override { return in.set_gain(g); }
	OutputPath path() const override { return in.path(); }
};

// A session on it that notes what is heard, entry by entry, and what is said of each when it is left.
struct Watched {
	std::shared_ptr<Held> held = std::make_shared<Held>();
	std::mutex mutex;
	struct Heard {
		std::string name;
		int opening;                       // how many times the output had been opened then: the stream it is in
	};
	std::vector<Heard> heard;              // as each becomes audible
	std::vector<Listened> left;
	std::map<int64_t, std::vector<bool>> counted;   // on_heard: a play or a skip, by the library's track
	std::unique_ptr<Session> session;
	std::atomic<Session*> itself{nullptr};     // (the pointer above is empty while the session is made and while it goes, and it speaks then too)

	explicit Watched(bool gives_up) {
		held->out->manual = true;
		held->gives_up = gives_up;
		SessionEvents on;
		on.on_track = [this] {
			const Session* now = itself;
			if (now == nullptr) return;
			const SessionState s = now->state();
			std::lock_guard lock(mutex);
			if (s.playing) heard.push_back({fs::path(s.now.ref.path).stem().string().substr(8), held->opening});
		};
		on.on_listened = [this](const Listened& l) {
			std::lock_guard lock(mutex);
			left.push_back(l);
		};
		on.on_heard = [this](int64_t track, bool whole) {
			std::lock_guard lock(mutex);
			counted[track].push_back(whole);
		};
		session = std::make_unique<Session>(std::make_unique<HeldOutput>(held), std::move(on));
		itself = session.get();
	}
	~Watched() {
		held->hold = held->hold_close = false;
		session.reset();
	}
	uint64_t id_of(const std::string& title) const {
		for (const QueueItem& i : session->state().queue)
			if (i.title == title) return i.id;
		return 0;
	}
	Names names() {
		std::lock_guard lock(mutex);
		Names n;
		for (const Heard& h : heard) n.push_back(h.name);
		return n;
	}
	// The first entry is heard, a moment of it.
	bool begins() {
		return wait_for([&] {
			held->out->play(16);
			return !names().empty();
		});
	}
	bool plays_out() {
		return wait_for([&] {
			held->out->play(400);
			return !session->state().playing && !held->out->snapshot_open() && session->state().stop_after == false;
		}, 15000);
	}
};

// `name`, at a rate of its own if `rate` is another than the usual one.
Tune at_rate(const std::string& name, double seconds, unsigned seed, int64_t library_track, uint32_t rate) {
	Tune t = tune(name, seconds, seed, library_track);
	t.audio.resize((size_t)(seconds * rate) * 2, 7);
	t.item.ref = {test_files::write_file("session-" + name + ".wav", test_files::wav(1, rate, 16, t.audio))};
	return t;
}

}  // namespace

TEST(Session, WhatIsAskedWhileTheNextOutputOpens) {
	const Tune one = tune("one", 0.4, 301, 1), two = at_rate("two", 0.2, 302, 2, 16000), three = tune("three", 0.2, 303, 3), added = tune("NEW", 0.1, 304, 4);
	using Ask = std::function<void(Watched&)>;
	struct Case {
		const char* asked;
		Ask ask;
		Names after_its_end;               // heard, where "one" had ended by itself
		Names after_next;                  // ... and where "next" was pressed in it
	};
	const auto eq = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4"));
	const std::vector<Case> cases = {
		{"nothing", [](Watched&) {}, {"one", "two", "three"}, {"one", "two", "three"}},
		// "Next" is about what is heard: the window shows "one" until "two" sounds. Pressed once
		// before, it is about the one it went to.
		{"next", [](Watched& w) { w.session->next(); }, {"one", "two", "three"}, {"one", "three"}},
		{"next, then play next", [&](Watched& w) { w.session->next(); w.session->play_next({added.item}); }, {"one", "two", "NEW", "three"}, {"one", "three", "NEW"}},
		{"play next", [&](Watched& w) { w.session->play_next({added.item}); }, {"one", "two", "NEW", "three"}, {"one", "two", "NEW", "three"}},
		{"added", [&](Watched& w) { w.session->append({added.item}); }, {"one", "two", "three", "NEW"}, {"one", "two", "three", "NEW"}},
		{"moved to play next", [](Watched& w) { w.session->move_next({w.id_of("three")}); }, {"one", "two", "three"}, {"one", "two", "three"}},
		// Dragged between the two: it stands behind what is heard, and so it comes.
		{"dragged before it", [](Watched& w) { w.session->move(w.id_of("three"), 1); }, {"one", "three", "two"}, {"one", "three", "two"}},
		{"taken out", [](Watched& w) { w.session->remove(w.id_of("two")); }, {"one", "three"}, {"one", "three"}},
		{"the one before taken out", [](Watched& w) { w.session->remove(w.id_of("one")); }, {"one", "two", "three"}, {"one", "two", "three"}},
		{"both taken out", [](Watched& w) { w.session->remove(std::vector<uint64_t>{w.id_of("one"), w.id_of("two")}); }, {"one", "three"}, {"one", "three"}},
		{"the last one clicked", [](Watched& w) { w.session->play_entry(w.id_of("three")); }, {"one", "three"}, {"one", "three"}},
		{"an equaliser", [&](Watched& w) { w.session->set_equaliser(eq); }, {"one", "two", "three"}, {"one", "two", "three"}},
		{"everything equally loud", [](Watched& w) { w.session->set_level(LevelMode::Track); }, {"one", "two", "three"}, {"one", "two", "three"}},
		{"stop", [](Watched& w) { w.session->halt(); }, {"one"}, {"one"}},
		// It had ended: that is where it stops. After "next" it is about "two".
		{"stop after this track", [](Watched& w) { w.session->set_stop_after(true); }, {"one"}, {"one", "two"}},
	};
	// (Side by side: they mostly wait.)
	std::vector<std::thread> each;
	for (const bool gives_up : {false, true})
		for (const bool twice : {false, true})             // the output opened again at the system's rate, as PipeWire's is
			for (const bool pressed : {false, true})
				each.emplace_back([&, gives_up, twice, pressed] {
				for (const Case& c : cases) {
					SCOPED_TRACE(std::string(c.asked) + (pressed ? ", after \"next\"" : ", after its end") + (gives_up ? ", an output that can be given up" : "") + (twice ? ", opened twice" : ""));
					Watched w(gives_up);
					w.session->play({one.item, two.item, three.item});
					ASSERT_TRUE(w.begins());
					if (twice) {
						std::lock_guard lock(w.held->out->mutex);
						w.held->out->system_rate = 48000;
					}
					const int before = w.held->opening;
					w.held->hold = true;
					if (pressed) w.session->next();
					ASSERT_TRUE(wait_for([&] {
						if (!pressed) w.held->out->play(400);
						return w.held->opening > before;
					}));
					c.ask(w);
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
					w.held->hold = false;
					ASSERT_TRUE(w.plays_out());
					EXPECT_EQ(w.names(), pressed ? c.after_next : c.after_its_end);
					// "one" was heard to its end, or left: said once, and rightly, whatever came then.
					std::lock_guard lock(w.mutex);
					EXPECT_EQ(w.counted[1], std::vector<bool>{!pressed});
					ASSERT_FALSE(w.left.empty());
					EXPECT_EQ(w.left[0].title, "one");
					EXPECT_EQ(w.left[0].ended, !pressed);
					if (!pressed) EXPECT_NEAR(w.left[0].left_at, 0.4, 1e-6);
					else EXPECT_LT(w.left[0].left_at, 0.4);
					for (size_t i = 1; i < w.left.size(); ++i) EXPECT_TRUE(w.left[i].ended) << w.left[i].title;
				}
				});
	for (std::thread& t : each) t.join();
	// What is heard is taken out, and something put to play next while the one that follows opens: it
	// comes behind that one. The same with several taken out at once, and with "next" pressed besides.
	for (const int how : {0, 1, 2}) {
		SCOPED_TRACE(how);
		Watched w(false);
		w.session->play({one.item, two.item, three.item});
		ASSERT_TRUE(w.begins());
		const int before = w.held->opening;
		w.held->hold = true;
		const std::vector<QueueItem> queue = w.session->state().queue;
		if (how == 2) w.session->next();
		if (how == 1) w.session->remove(std::vector<uint64_t>{queue[0].id});
		else w.session->remove(queue[0].id);
		ASSERT_TRUE(wait_for([&] { return w.held->opening > before; }));
		w.session->play_next({added.item});
		w.held->hold = false;
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.names(), (Names{"one", "two", "NEW", "three"}));
	}
	// The entry before is clicked, and "next" pressed while it opens: that leads to the one heard
	// before, and what is put to play next then comes behind it.
	{
		Watched w(true);
		w.session->play({two.item, one.item, three.item}, 1);
		ASSERT_TRUE(w.begins());
		const int before = w.held->opening;
		w.held->hold = true;
		w.session->play_entry(w.id_of("two"));
		ASSERT_TRUE(wait_for([&] { return w.held->opening > before; }));
		w.session->next();
		w.held->hold = false;
		ASSERT_TRUE(wait_for([&] { return w.names().size() > 1; }));
		w.session->play_next({added.item});
		std::this_thread::sleep_for(std::chrono::milliseconds(150));      // (the sound stands meanwhile)
		ASSERT_TRUE(w.plays_out());
		Names heard = w.names();
		heard.erase(std::unique(heard.begin(), heard.end()), heard.end());       // (one opened anew is the same one)
		EXPECT_EQ(heard, (Names{"one", "NEW", "three"}));
	}
	// "Previous" leads to the entry before: "play next" is behind that one.
	{
		Watched w(false);
		w.session->play({two.item, one.item, three.item}, 1);
		ASSERT_TRUE(w.begins());
		const int before = w.held->opening;
		w.held->hold = true;
		w.session->previous();
		ASSERT_TRUE(wait_for([&] { return w.held->opening > before; }));
		w.session->play_next({added.item});
		w.held->hold = false;
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.names(), (Names{"one", "two", "NEW", "one", "three"}));
	}
	// What it stopped at is where "play" goes on.
	{
		Watched w(false);
		w.session->play({one.item, two.item, three.item});
		ASSERT_TRUE(wait_for([&] { return w.held->out->is_finishing(); }));
		w.held->hold = true;
		ASSERT_TRUE(wait_for([&] {
			w.held->out->play(400);
			return w.held->opening > 1;
		}));
		w.session->set_stop_after(true);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		w.held->hold = false;
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.session->state().resume, 1);
		w.session->resume();
		ASSERT_TRUE(wait_for([&] { return w.session->state().playing; }));
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.names(), (Names{"one", "two", "three"}));
	}
}

// The same at random: what is asked at any moment, of an output that takes any time to open. Once
// nothing more is asked, what is heard is the queue as it stands then, from some place in it to its
// end, and what was put to play next or added is among it.
TEST(Session, WhateverIsAskedAndWheneverNothingOfTheQueueIsLost) {
	unsigned first = 1, count = 48;                    // more: ARIETTA_TEST_QUEUE_SEEDS="FROM:COUNT"
	if (const char* more = std::getenv("ARIETTA_TEST_QUEUE_SEEDS")) std::sscanf(more, "%u:%u", &first, &count);
	std::vector<Tune> tunes;
	for (int i = 0; i < 6; ++i) tunes.push_back(at_rate("q" + std::to_string(i), 0.05 + 0.03 * i, 400 + (unsigned)i, i + 1, i % 3 == 1 ? 16000 : 8000));
	std::vector<Tune> added;
	for (int i = 0; i < 12; ++i) added.push_back(at_rate("n" + std::to_string(i), 0.05, 420 + (unsigned)i, 10 + i, i % 2 ? 16000 : 8000));
	const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4"));
	std::atomic<unsigned> next{first};
	const auto runs = [&] {
		for (unsigned seed; (seed = next++) < first + count;) {
			SCOPED_TRACE("seed " + std::to_string(seed));
			std::mt19937 rng(seed);
			const auto one_of = [&](unsigned n) { return (unsigned)(rng() % n); };
			Watched w(one_of(2) == 0);
			if (one_of(2) == 0) w.held->out->system_rate = 48000;
			std::vector<QueueItem> items;
			for (const Tune& t : tunes) items.push_back(t.item);
			w.session->play(items, one_of(3));
			std::atomic<bool> over{false};
			// The sound goes on by itself, and each opening takes a while.
			std::thread time([&, slow = one_of(3) != 0] {
				for (int ms = 0; !over; ++ms) {
					w.held->out->play(96);
					if (slow) w.held->hold = ms % 40 < 30;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				w.held->hold = false;
			});
			std::string asked;
			std::string wanted;                        // what the last thing asked put into the queue to be heard
			size_t heard_before = 0;
			std::vector<size_t> nexts;                 // how many had been heard when "next" was pressed, each time
			bool goes_back = false, stopped = false;
			const unsigned things = 2 + one_of(5);
			for (unsigned k = 0; k < things; ++k) {
				std::this_thread::sleep_for(std::chrono::milliseconds(one_of(3) == 0 ? 0 : one_of(60)));
				const SessionState s = w.session->state();
				stopped = !s.playing;
				const uint64_t some = s.queue[one_of((unsigned)s.queue.size())].id;
				heard_before = w.names().size();
				wanted.clear();
				switch (one_of(9)) {
				case 0:
				case 1: asked += " next"; nexts.push_back(heard_before); w.session->next(); break;
				case 2: asked += " previous"; goes_back = true; w.session->previous(); break;
				case 3:
				case 4: asked += " play-next"; wanted = added[k].item.title; w.session->play_next({added[k].item}); break;
				case 5: asked += " add"; wanted = added[k].item.title; w.session->append({added[k].item}); break;
				case 6: asked += " take-out"; if (s.queue.size() > 3) w.session->remove(some); break;
				case 7: asked += " click"; goes_back = true; w.session->play_entry(some); break;
				default: asked += " equaliser"; w.session->set_equaliser(k % 2 ? profile : nullptr); break;
				}
			}
			// Still going on when the last was asked, and a while after?
			std::this_thread::sleep_for(std::chrono::milliseconds(120));
			const bool goes_on = w.names().size() > heard_before && w.session->state().playing;
			const bool ended = wait_for([&] { return !w.session->state().playing && !w.held->out->snapshot_open(); }, 20000);
			over = true;
			time.join();
			ASSERT_TRUE(ended) << asked;
			Names queue, heard;
			for (const QueueItem& i : w.session->state().queue) queue.push_back(i.title);
			Names each_time = w.names();
			std::string all = asked + " (" + std::to_string(heard_before) + " heard by then); heard";
			{
				std::lock_guard lock(w.mutex);
				for (const Watched::Heard& h : w.heard) all += " " + h.name + "/" + std::to_string(h.opening);      // (in which opening of the output)
			}
			// ("Next" is about the one that was heard when it was pressed. What came by itself until it was
			// carried out, while other entries were put behind that one, is left again for them: it comes behind them, whole.)
			const auto place = [&](const std::string& n) { return std::find(queue.begin(), queue.end(), n) - queue.begin(); };
			for (auto at = nexts.rbegin(); !goes_back && at != nexts.rend(); ++at)
				for (size_t i = *at + 1; i < each_time.size() && place(each_time[*at]) < (long)queue.size(); ++i)
					if (each_time[i] != each_time[i - 1] && place(each_time[i]) <= place(each_time[*at])) {
						each_time.erase(each_time.begin() + (long)*at, each_time.begin() + (long)i);
						break;
					}
			for (const std::string& n : each_time)
				if (heard.empty() || heard.back() != n) heard.push_back(n);        // (one opened anew is the same one)
			all += "; the queue";
			for (const std::string& n : queue) all += " " + n;
			// The queue's end is heard as it stands: the longest stretch of it that was.
			size_t same = 0;
			while (same < std::min(queue.size(), heard.size()) && queue[queue.size() - 1 - same] == heard[heard.size() - 1 - same]) ++same;
			if (goes_on && !wanted.empty()) {
				const auto at = std::find(queue.begin(), queue.end(), wanted);
				ASSERT_NE(at, queue.end());
				// (Asked in the very moment one track gives way to the next in the same stream, it was
				// put behind the one that had just ended. That is no matter of an output that opens. The one that came
				// stands behind it, or was taken out in the same moment.)
				std::lock_guard lock(w.mutex);
				bool gave_way = heard_before > 0 && w.heard[heard_before].opening == w.heard[heard_before - 1].opening && std::find(queue.begin(), at, w.heard[heard_before].name) == at;
				// (These tracks last a tenth of a second: on a busy computer one may have come between the look at what was
				// heard and the asking, and it is that one, right before what was put there, which gave way.)
				if (heard_before + 1 < w.heard.size() && at != queue.begin())
					gave_way = gave_way || (w.heard[heard_before].name == *(at - 1) && w.heard[heard_before + 1].opening == w.heard[heard_before].opening && std::find(queue.begin(), at, w.heard[heard_before + 1].name) == at);
				// (And where it had come to its end, "play next" is what a new start begins with; a
				// "previous" pressed just before may lead further.)
				if (!gave_way && !stopped) EXPECT_GE(same, (size_t)(queue.end() - at)) << wanted << " was to be heard:" << all;
			}
			if (goes_on) EXPECT_GE(same, 1u) << all;
			if (!goes_back) EXPECT_EQ(std::set<std::string>(heard.begin(), heard.end()).size(), heard.size()) << "one heard twice:" << all;
			// Every entry left is said once each time it was heard, and those heard to their end so.
			std::lock_guard lock(w.mutex);
			for (const Listened& l : w.left)
				if (!l.ended) EXPECT_LT(l.left_at, l.duration + 0.001) << l.title << all;
		}
	};
	std::vector<std::thread> each;
	for (int i = 0; i < 8; ++i) each.emplace_back(runs);
	for (std::thread& t : each) t.join();
}

// Where playback goes by what was asked, however busy the player is with its output: one entry to go
// by, for "next", "previous", what is put to play next, "stop", and for another output that takes over.
TEST(Session, ThereIsOneEntryToGoBy) {
	const Tune a = at_rate("oneA", 0.6, 501, 1, 8000), b = at_rate("oneB", 0.6, 502, 2, 8100), c = at_rate("oneC", 0.6, 503, 3, 8200), x = at_rate("NEW", 0.1, 504, 4, 8300);
	const auto eq = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4"));
	const auto queue_of = [](Watched& w) {
		Names n;
		for (const QueueItem& i : w.session->state().queue) n.push_back(i.title);
		return n;
	};
	const auto place = [](Watched& w) {
		const SessionState s = w.session->state();
		return s.place >= 0 ? s.queue[(size_t)s.place].title : std::string();
	};
	// Let go: it plays to its end, all of it.
	const auto finishes = [](Watched& w) {
		w.held->hold = false;
		return wait_for([&] {
			w.held->out->play(400);
			const SessionState s = w.session->state();
			return !s.goes_on && !s.playing && !w.held->out->snapshot_open();
		}, 15000);
	};
	// The player is in open(), at the entry it plays from.
	const auto held_at = [&](Watched& w, size_t index) {
		w.held->hold = true;
		w.session->play({a.item, b.item, c.item}, index);
		return wait_for([&] { return w.held->opening == 1; });
	};
	// "Previous", then something to play next: it goes behind the one that leads to.
	for (const bool gives_up : {false, true}) {
		Watched w(gives_up);
		ASSERT_TRUE(held_at(w, 1));
		w.session->previous();
		w.session->play_next({x.item});
		EXPECT_EQ(queue_of(w), (Names{"oneA", "NEW", "oneB", "oneC"}));
		ASSERT_TRUE(finishes(w));
		EXPECT_EQ(w.names(), (Names{"oneA", "NEW", "oneB", "oneC"}));
	}
	// "Next" at the last entry of a repeated queue leads to the first.
	{
		Watched w(false);
		w.session->set_repeat(Player::Repeat::All);
		ASSERT_TRUE(held_at(w, 2));
		w.session->next();
		w.session->play_next({x.item});
		w.session->set_repeat(Player::Repeat::Off);           // (that was pressed while it was repeated)
		EXPECT_EQ(queue_of(w), (Names{"oneA", "NEW", "oneB", "oneC"}));
		ASSERT_TRUE(finishes(w));
		EXPECT_EQ(w.names(), (Names{"oneA", "NEW", "oneB", "oneC"}));
	}
	// "Stop" and "next" while the output is being opened anew: silence, and the second entry waits,
	// also for what is put to play next and for another output that takes over.
	for (const bool gives_up : {false, true}) {
		Watched w(gives_up);
		w.session->play({a.item, b.item, c.item}, 2);
		ASSERT_TRUE(w.begins());
		const int before = w.held->opening;
		w.held->hold = true;
		w.session->set_equaliser(eq);
		ASSERT_TRUE(wait_for([&] { return w.held->opening > before; }));
		w.session->halt();
		w.session->next();
		EXPECT_FALSE(w.session->state().goes_on);
		EXPECT_EQ(place(w), "oneB");
		w.session->play_next({x.item});
		EXPECT_EQ(queue_of(w), (Names{"oneA", "oneB", "NEW", "oneC"}));
		ASSERT_TRUE(finishes(w));
		const SessionState s = w.session->state();
		EXPECT_EQ(s.resume, 1);
		EXPECT_FALSE(s.goes_on);
		EXPECT_EQ(w.names(), (Names{"oneC"}));
	}
	// "Next" at the last entry before the player has looked: the queue has ended, and "previous" then
	// starts nothing.
	{
		std::atomic<bool> hold{true}, held{false};
		SessionEvents on;
		on.on_track = [&] {
			held = true;
			wait_for([&] { return !hold; });
		};
		const auto out = std::make_shared<fake::State>();
		Session session(std::make_unique<fake::Output>(out), std::move(on));
		ASSERT_TRUE(wait_for([&] { return held.load(); }));   // the player says that it is idle, and is kept at that
		session.play({a.item, b.item}, 1);
		session.next();
		EXPECT_FALSE(session.state().goes_on);
		hold = false;
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		session.previous();
		std::this_thread::sleep_for(std::chrono::milliseconds(150));
		EXPECT_EQ(out->open_count(), 0) << "\"previous\" in a queue that waits played it";
		EXPECT_EQ(session.state().resume, 0);
	}
	// The first has ended and the second is being opened when the third is moved in front of it, and
	// then the output says no: what waits is what came next by then.
	for (const bool gives_up : {false, true}) {
		Watched w(gives_up);
		w.session->play({a.item, b.item, c.item});
		ASSERT_TRUE(w.begins());
		w.held->hold = true;
		ASSERT_TRUE(wait_for([&] {
			w.held->out->play(SIZE_MAX);
			return w.held->opening == 2;
		}));
		{
			std::lock_guard lock(w.held->out->mutex);
			w.held->out->refuse_all = true;
		}
		w.session->move(w.session->state().queue[2].id, 1);
		EXPECT_EQ(place(w), "oneC");
		w.held->hold = false;
		ASSERT_TRUE(wait_for([&] { return !w.session->state().goes_on; }));
		EXPECT_EQ(place(w), "oneC");
		{
			std::lock_guard lock(w.held->out->mutex);
			w.held->out->refuse_all = false;
		}
		w.session->resume();
		ASSERT_TRUE(finishes(w));
		EXPECT_EQ(w.names(), (Names{"oneA", "oneC", "oneB"}));
	}
	// The entry to begin with, 0.4 s in, is taken out at once: the one behind it is heard whole.
	{
		Rig rig;
		rig.session->restore({a.item, b.item}, 1, 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(60));
		rig.session->play_entry(rig.id_of("oneA"), 0.4);
		rig.session->remove(rig.id_of("oneA"));
		ASSERT_TRUE(wait_for([&] { return !rig.all_heard().empty(); }));
		ASSERT_TRUE(rig.idle());
		EXPECT_EQ(rig.all_heard().size(), b.audio.size());
	}
	// The output fails, and another entry is clicked while that is being said: it is tried.
	{
		std::atomic<bool> hold{true}, held{false};
		SessionEvents on;
		on.on_error = [&](const std::string&) {
			held = true;
			wait_for([&] { return !hold; });
		};
		const auto out = std::make_shared<fake::State>();
		out->manual = true;
		Session session(std::make_unique<fake::Output>(out), std::move(on));
		session.play({a.item, b.item});
		ASSERT_TRUE(wait_for([&] { return session.state().playing; }));
		out->fail();
		ASSERT_TRUE(wait_for([&] { return held.load(); }));
		session.play_entry(session.state().queue[1].id);
		hold = false;
		EXPECT_TRUE(wait_for([&] { return session.state().playing && session.state().current == 1; })) << "what was asked for was lost with the output";
		EXPECT_EQ(out->open_count(), 2);
	}
}

// Another output is chosen while the first is still being opened: all that was asked until then holds
// on it, the pause, the volume and "stop after this track" as much as the place. (Until the 26th of
// December 2026 the pause and the volume went by what the old output had been told, and a mute asked
// in that moment came out at full volume on the new one.)
TEST(Session, AnotherOutputTakesOverAllThatWasAsked) {
	const Tune a = tune("overA", 1, 801, 1), b = at_rate("overB", 1, 802, 2, 16000), c = tune("overC", 1, 803, 3);
	for (const bool first : {false, true})
		for (const char* asked : {"nothing", "pause", "mute", "quieter", "stop", "stop-after", "pause, stop-after", "mute, louder", "pause, on"}) {
			SCOPED_TRACE(std::string(asked) + (first ? " in the very first open" : " as the next one opens"));
			const std::string what = asked;
			const auto has = [&](const char* word) { return what.find(word) != std::string::npos; };
			Watched w(false);
			Session& s = *w.session;
			if (first) {
				w.held->hold = true;
				s.play({a.item, b.item, c.item}, 1);
				ASSERT_TRUE(wait_for([&] { return w.held->opening == 1; }));
			} else {
				s.play({a.item, b.item, c.item});
				ASSERT_TRUE(w.begins());
				w.held->hold = true;
				s.next();
				ASSERT_TRUE(wait_for([&] { return w.held->opening == 2; }));
			}
			if (has("pause")) s.toggle_pause();
			if (has("on")) s.toggle_pause();
			if (has("mute")) s.set_volume_db(-100);
			if (has("quieter")) s.set_volume_db(-20);
			if (has("louder")) s.player().change_volume_db(3);
			if (what == "stop") s.halt();
			if (has("stop-after")) s.set_stop_after(true);
			const bool paused = has("pause") && !has("on"), stops = has("stop-after");
			const double db = has("louder") ? -60 : has("mute") ? -100 : has("quieter") ? -20 : 0;
			const SessionState before = s.state();
			EXPECT_EQ(before.volume_db, db);
			EXPECT_EQ(before.goes_on, what != "stop");
			EXPECT_EQ(before.place_paused, paused);
			EXPECT_EQ(before.stop_after, stops);
			w.held->hold = false;
			const Hearing heard = s.close();

			Rig other(true);
			Session& on = *other.session;
			on.take_over(before, heard);
			const SessionState after = on.state();
			EXPECT_EQ(after.volume_db, db);
			EXPECT_EQ(after.goes_on, what != "stop" && !paused);
			EXPECT_EQ(after.stop_after, stops);
			EXPECT_EQ(after.place, what == "stop" ? 0 : 1);
			if (!after.goes_on) {
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
				EXPECT_EQ(other.out->open_count(), 0) << "it played";
				on.resume();
			}
			ASSERT_TRUE(wait_for([&] { return other.out->open_count() > 0 && other.out->is_finishing(); }));
			EXPECT_NEAR(other.out->snapshot()[0].gain, db <= -100 ? 0 : std::pow(10, db / 20), 1e-9);
			EXPECT_EQ(on.state().stop_after, stops);
			if (stops) {
				other.play_out();
				EXPECT_EQ(other.all_heard(), b.audio) << "it did not stop after that track";
				EXPECT_EQ(on.state().place, 2);
			}
		}
}

// "Stop" is "stop", whatever is done with "stop after this track" before it, behind it, and in the
// moments in which the player is still at the end of the track or lets go of its output; and an
// option taken for one stop is there for that one, and is said while it is there and only then.
TEST(Session, StopAfterThisTrackIsForOneStopAndNeverUndoesAnother) {
	const Tune a = tune("optA", 0.4, 811, 1), b = at_rate("optB", 0.5, 812, 2, 16000), b2 = tune("optB2", 0.4, 813, 2), c = tune("optC", 0.4, 814, 3);
	{
		// The next one is being opened: to stop after the one that has ended, "stop", and the first taken back.
		Watched w(false);
		Session& s = *w.session;
		s.play({a.item, b.item});
		ASSERT_TRUE(w.begins());
		w.held->hold = true;
		ASSERT_TRUE(wait_for([&] {
			w.held->out->play(SIZE_MAX);
			return w.held->opening == 2;
		}));
		s.set_stop_after(true);
		EXPECT_TRUE(s.state().stop_after);
		EXPECT_FALSE(s.state().goes_on);
		s.set_stop_after(false);                                 // taken back by itself, it goes on
		EXPECT_TRUE(s.state().goes_on);
		s.set_stop_after(true);
		s.halt();
		EXPECT_FALSE(s.state().stop_after);
		s.set_stop_after(false);
		EXPECT_FALSE(s.state().goes_on) << "a stop was undone";
		EXPECT_EQ(s.state().place, 1);
		w.held->hold = false;
		ASSERT_TRUE(wait_for([&] { return s.player().at_rest() && !s.state().playing; }));
		EXPECT_EQ(w.names(), (Names{"optA"}));
		EXPECT_EQ(w.held->out->queued_bytes(), 0u);
	}
	{
		// Paused while the next one is being opened, told to stop after the one that has ended, and set going again:
		// "play" is no "play, paused". (Taken back instead, it goes on as it was: paused.)
		for (const bool back : {false, true}) {
			SCOPED_TRACE(back ? "taken back" : "play");
			Watched w(false);
			Session& s = *w.session;
			s.play({a.item, b.item});
			ASSERT_TRUE(w.begins());
			w.held->hold = true;
			ASSERT_TRUE(wait_for([&] {
				w.held->out->play(SIZE_MAX);
				return w.held->opening == 2;
			}));
			s.set_paused(true);
			s.set_stop_after(true);
			EXPECT_FALSE(s.state().place_paused) << "a queue that waits is not paused";
			if (back) s.set_stop_after(false);
			else s.resume();
			EXPECT_TRUE(s.state().goes_on);
			EXPECT_EQ(s.state().place_paused, back);
			w.held->hold = false;
			if (back) s.set_paused(false);
			ASSERT_TRUE(w.plays_out());
			EXPECT_EQ(w.names(), (Names{"optA", "optB"}));
		}
	}
	{
		// Set going, to stop after its first track, and stopped before anything of it was done.
		std::atomic<int> idle{0};
		std::atomic<bool> hold{true};
		SessionEvents on;
		on.on_track = [&] {
			if (++idle == 1) wait_for([&] { return !hold; });
		};
		const auto out = std::make_shared<fake::State>();
		Session s(std::make_unique<fake::Output>(out), on);
		ASSERT_TRUE(wait_for([&] { return idle == 1; }));
		s.play({a.item, b2.item});
		s.set_stop_after(true);
		s.halt();
		hold = false;
		ASSERT_TRUE(wait_for([&] { return idle >= 2; }));
		EXPECT_FALSE(s.state().stop_after);
		s.resume();
		ASSERT_TRUE(wait_for([&] { return !s.state().goes_on && !s.state().playing && out->open_count() > 0; }));
		EXPECT_EQ(out->snapshot().back().heard, a.audio + b2.audio) << "it stopped after the first, though that was no longer asked";
	}
	{
		// It has stopped after A, and another is clicked while the output is still being let go of.
		Watched w(false);
		Session& s = *w.session;
		w.held->hold = true;
		s.play({a.item, b2.item, c.item});
		s.set_stop_after(true);
		w.held->hold = false;
		ASSERT_TRUE(w.begins());
		w.held->hold_close = true;
		ASSERT_TRUE(wait_for([&] {
			w.held->out->play(SIZE_MAX);
			return w.held->closing.load();
		}));
		s.play_entry(w.id_of("optB2"));
		w.held->hold_close = false;
		ASSERT_TRUE(wait_for([&] { return s.state().current == 1; }));
		EXPECT_FALSE(s.state().stop_after);
		s.set_stop_after(true);
		EXPECT_TRUE(s.state().stop_after);
		ASSERT_TRUE(wait_for([&] { return s.player().at_rest(); }));       // (these tracks last for some milliseconds)
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.names().back(), "optB2") << "it said that it would stop, and went on";
		EXPECT_EQ(s.state().place, 2);
	}
}

// The output fails, and another entry is clicked before the player has seen that: it is played, on
// an output opened anew, also where it is of the format the failed one had.
TEST(Session, AClickJustAfterAFailureIsPlayed) {
	const Tune a = tune("brokeA", 1, 821, 1);
	for (const uint32_t rate : {8000u, 16000u}) {
		SCOPED_TRACE(rate);
		const Tune b = at_rate("brokeB", 1, 822, 2, rate);
		const auto out = std::make_shared<fake::State>();
		out->manual = true;
		std::atomic<bool> hold{true};
		std::atomic<int> count{0};
		SessionEvents on;
		on.on_track = [&] {
			if (out->snapshot_open() && ++count == 1) wait_for([&] { return !hold; });
		};
		Session s(std::make_unique<fake::Output>(out), on);
		s.play({a.item, b.item});
		ASSERT_TRUE(wait_for([&] { return count == 1; }));
		out->fail();
		s.play_entry(s.state().queue[1].id);
		hold = false;
		ASSERT_TRUE(wait_for([&] { return s.state().current == 1 && out->queued_bytes() == b.audio.size(); })) << "goes on: " << s.state().goes_on << ", opened " << out->open_count();
		EXPECT_EQ(out->open_count(), 2);
	}
}

// An output refuses, with a seek and a change of the queue still to be carried out: they lead to the
// same place as with one that opens, in the order they were asked in.
TEST(Session, ARefusedOpenKeepsTheOrderOfWhatWasAsked) {
	const Tune a = tune("orderA", 2, 831), b = tune("orderB", 2, 832), c = tune("orderC", 2, 833);
	for (const bool refuses : {true, false})
		for (const bool seek_first : {true, false}) {
			SCOPED_TRACE(std::string(refuses ? "refused" : "opened") + (seek_first ? ", the seek first" : ", the seek last"));
			Watched w(false);
			Session& s = *w.session;
			w.held->hold = true;
			w.held->out->refuse_all = refuses;
			s.play({a.item, b.item, c.item}, 1);
			ASSERT_TRUE(wait_for([&] { return w.held->opening == 1; }));
			if (seek_first) s.seek_to(0.75);
			s.remove(w.id_of("orderB"));
			if (!seek_first) s.seek_to(0.75);
			const double place = seek_first ? 0 : 0.75;
			EXPECT_EQ(s.state().place, 1);
			EXPECT_DOUBLE_EQ(s.state().place_seconds, place);
			w.held->hold = false;
			ASSERT_TRUE(wait_for([&] { return s.player().at_rest() && (refuses ? !s.state().goes_on : s.state().playing); }));
			EXPECT_EQ(s.state().place, 1);
			EXPECT_NEAR(s.state().place_seconds, place, 1e-9);
			if (refuses) {
				{
					std::lock_guard lock(w.held->out->mutex);
					w.held->out->refuse_all = false;
				}
				s.resume();
			}
			ASSERT_TRUE(wait_for([&] { return w.held->out->is_finishing(); }));
			EXPECT_EQ(w.held->out->queued_bytes(), c.audio.size() - (size_t)(place * 8000) * 2);
		}
}

// With nothing left to play, nobody waits for an output that is being opened for it.
TEST(Session, WithTheQueueEmptiedItWaitsForNoOutput) {
	const Tune a = tune("gone", 1, 841);
	for (const char* how : {"clear", "remove", "stop"}) {
		SCOPED_TRACE(how);
		Watched w(true);
		Session& s = *w.session;
		w.held->hold = true;
		s.play({a.item});
		ASSERT_TRUE(wait_for([&] { return w.held->opening == 1; }));
		if (std::string(how) == "clear") s.clear();
		else if (std::string(how) == "remove") s.remove(w.id_of("gone"));
		else s.halt();
		EXPECT_FALSE(s.state().goes_on);
		EXPECT_TRUE(wait_for([&] { return s.player().at_rest(); }, 2000)) << "it still waits for the output";
	}
}

// "Previous" within a track's first three seconds goes to the one before, by where it was when the
// listener asked, however long the player takes to get to it.
TEST(Session, PreviousIsJudgedWhenItIsAsked) {
	const Tune a = tune("backA", 0.5, 851), b = tune("backB", 5, 852), c = tune("backC", 0.5, 853), x = tune("NEW", 0.5, 854);
	Rig r(true, 8192);                                               // (the player waits for room, and hears of it when there is some)
	Session& s = *r.session;
	s.play({a.item, b.item, c.item}, 1);
	ASSERT_TRUE(wait_for([&] { return r.out->queued_bytes() == 8192 && s.state().playing; }));
	for (int i = 0; i < 11; ++i) {
		r.out->play(4096);
		ASSERT_TRUE(wait_for([&] { return r.out->queued_bytes() == 8192; }));
	}
	const double at = s.state().place_seconds;
	ASSERT_LT(at, 3.0);
	s.previous();
	s.play_next({x.item});
	EXPECT_EQ(s.state().queue[(size_t)s.state().place].title, "backA");
	r.out->play(4096);                                               // 3.07 s by now
	ASSERT_TRUE(wait_for([&] { return r.out->discard_count() >= 1 && s.player().at_rest(); }));
	r.play_out();
	EXPECT_EQ(r.all_heard(), Bytes(b.audio.begin(), b.audio.begin() + 12 * 4096) + a.audio + x.audio + b.audio + c.audio);
}

// An output that fails before a sample was heard: the listener passed over nothing.
TEST(Session, AnOutputThatFailsAtOnceIsNoSkip) {
	const Tune a = tune("zeroA", 0.6, 861, 1), b = tune("zeroB", 0.6, 862, 2);
	for (const bool two : {false, true}) {
		SCOPED_TRACE(two);
		Watched w(false);
		Session& s = *w.session;
		w.held->out->stuck_at_the_end = true;
		if (two) s.play({a.item, b.item});
		else s.play({a.item});
		ASSERT_TRUE(wait_for([&] { return !s.state().goes_on && !s.state().playing && w.held->opening > 0; }));
		EXPECT_EQ(s.state().place, 0);
		EXPECT_EQ(s.state().place_seconds, 0);
		{
			std::lock_guard lock(w.mutex);
			EXPECT_TRUE(w.left.empty());
			EXPECT_TRUE(w.counted.empty()) << "said to be passed over";
		}
		{
			std::lock_guard lock(w.held->out->mutex);
			w.held->out->stuck_at_the_end = false;
		}
		s.resume();
		ASSERT_TRUE(wait_for([&] { return s.state().playing; }));
		ASSERT_TRUE(w.plays_out());
		EXPECT_EQ(w.held->out->snapshot().back().heard.size(), two ? 19200u : 9600u);
	}
}

// The same at random, against a listener's account of it, kept here by names: after everything that is
// asked the session says the same at once, whatever the player is waiting for (the queue, whether it goes
// on, where, whether it is paused, how loud, whether it stops after this track), and once the output lets
// it, that is what is heard (or nothing is). Among it: outputs that take any time to open and to close,
// that refuse, that fail with something asked in that moment, tracks that end by themselves or go over
// into the next in one stream, another output that takes over, callbacks that take their time.
// More: ARIETTA_TEST_STANDING_SEEDS="FROM:COUNT"
namespace {

struct Account {
	Names queue;
	bool going = false;
	std::string entry;                 // heard, being opened, or waited at; empty: the first is waited at
	double at = 0;
	std::string ended;                 // what is still shown: it has ended, and `entry` comes by itself
	double ended_at = 0;
	std::string after;                 // `entry` is not heard yet and comes because it follows this one
	bool all = false;                  // repeated
	bool paused = false;
	double db = 0;
	bool stops = false;                // to stop after this track
	bool held = false;                 // it waits only because that was asked once the track had ended: taken back, it goes on

	size_t place(const std::string& name) const { return name.empty() ? queue.size() : (size_t)(std::find(queue.begin(), queue.end(), name) - queue.begin()); }
	void wait(const std::string& name, double seconds) {
		going = paused = stops = held = false;
		entry = name;
		at = name.empty() ? 0 : seconds;
		ended.clear();
		after.clear();
	}
	// Moved while it waits: what is to happen once it goes on stays.
	void wait_on(const std::string& name, double seconds) {
		const bool then = stops;
		wait(name, seconds);
		stops = then && !name.empty();
	}
	void play(size_t to, double seconds = 0) {
		if (to >= queue.size()) return wait("", 0);
		const bool still = going && paused, then = stops;
		wait(queue[to], seconds);
		going = true;
		paused = still;
		stops = then;
	}
	void click(size_t to, double seconds) {
		play(to, seconds);
		paused = false;
	}
	void go_on() {
		if (!going && !queue.empty()) entry.empty() ? play(0) : play(place(entry), at);
	}
	void stop() {
		if (going) return wait("", 0);
		stops = held = false;
	}
	void next() {
		if (queue.empty()) return;
		if (!going) return wait_on(entry.empty() ? queue[std::min<size_t>(1, queue.size() - 1)] : queue[(place(entry) + 1) % queue.size()], 0);
		const std::string from = ended.empty() ? entry : ended;
		const size_t to = place(from) + 1;
		play(to == queue.size() && all ? 0 : to);
		if (going) after = from;
	}
	void previous() {
		if (queue.empty()) return;
		const bool shows = going && !ended.empty();
		const std::string from = shows ? ended : entry;
		const double where = shows ? ended_at : at;
		const size_t here = from.empty() ? 0 : place(from), to = where > 3 || here == 0 ? here : here - 1;
		if (going) play(to);
		else wait_on(queue[to], 0);
	}
	void seek(double seconds) {
		if (queue.empty()) return;
		if (going) play(place(ended.empty() ? entry : ended), seconds);
		else wait_on(entry.empty() ? queue[0] : entry, seconds);
	}
	void stop_after(bool on) {
		if (!on) {
			stops = false;
			going = going || held;
			held = false;
		} else if (going && !ended.empty()) {
			going = stops = false;
			held = true;
		} else if (going) {
			stops = true;
		}
	}
	// The queue is another one; `instead`: what stands where a removed entry did.
	void edited(Names now, const std::string& instead) {
		queue = std::move(now);
		if (!ended.empty() && place(ended) == queue.size()) ended.clear();
		if (going && !after.empty() && place(after) < queue.size()) {
			const size_t follows = place(after) + 1;
			if (follows < queue.size() && place(entry) > follows) {
				entry = queue[follows];
				at = 0;
				return;
			}
		}
		if (entry.empty() || place(entry) < queue.size()) return;
		if (!going) return wait_on(instead, 0);
		play(place(instead));
	}
	// The track heard has played to its end.
	void ends(double length) {
		const std::string was = entry;
		size_t to = place(entry) + 1;
		if (to == queue.size() && all) to = 0;
		if (stops) return wait(to < queue.size() ? queue[to] : "", 0);
		play(to);
		if (!going) return;
		after = to > 0 ? queue[to - 1] : "";
		ended = was;
		ended_at = length;
	}
	// The output says no, or fails.
	Account let_down() const {
		Account m = *this;
		if (going) m.wait(entry, at);
		return m;
	}
	// Another output takes over.
	void taken_over() {
		held = false;
		if (going && !paused) play(place(entry), at);
		else wait_on(entry.empty() && !queue.empty() ? queue[0] : entry, at);
		going = going && !paused;
	}
	std::string said() const {
		std::string s = going ? "goes at " : "waits at ";
		s += entry + " " + std::to_string(at) + (ended.empty() ? "" : " behind " + ended) + (going && paused ? " paused" : "") + " " + std::to_string((int)db) + " dB" + (stops ? " and stops" : held ? " held" : "") + ":";
		for (const std::string& n : queue) s += " " + n;
		return s;
	}
	// The first thing the session says otherwise; empty: it says the same.
	std::string otherwise(const SessionState& s) const {
		Names titles;
		for (const QueueItem& i : s.queue) titles.push_back(i.title);
		const int here = queue.empty() ? -1 : place(entry) < queue.size() ? (int)place(entry) : 0;
		if (titles != queue) return "the queue";
		if (s.goes_on != going) return "whether it goes on";
		if (s.place != here) return "the entry";
		if (std::fabs(s.place_seconds - at) > 0.001) return "the place in it";
		if (s.place_paused != (going && paused)) return "whether it is paused";
		if (s.volume_db != db) return "how loud it is";
		if (s.stop_after != (stops || held)) return "whether it stops after this track";
		return {};
	}
};

// The held output, which also says whether the player has given it all there is of a track and waits,
// and takes a moment for one thing or another.
struct Parked final : Output {
	HeldOutput in;
	std::shared_ptr<std::atomic<bool>> parked;
	std::function<void()> nap;
	Parked(std::shared_ptr<Held> h, std::shared_ptr<std::atomic<bool>> p, std::function<void()> n) : in(std::move(h)), parked(std::move(p)), nap(std::move(n)) {}
	bool open(const AudioFormat& f, std::string* e) override { return *parked = false, nap(), in.open(f, e); }
	void close() override { *parked = false, nap(), in.close(); }
	bool is_open() const override { return in.is_open(); }
	const AudioFormat& format() const override { return in.format(); }
	bool write(const uint8_t* d, size_t b, const std::atomic<bool>& a) override { return *parked = false, in.write(d, b, a); }
	void finish() override { nap(), in.finish(), *parked = true; }
	bool finished() const override { return in.finished(); }
	void discard() override { *parked = false, nap(), in.discard(); }
	void set_paused(bool p) override { nap(), in.set_paused(p); }
	double bytes_per_second() const override { return in.bytes_per_second(); }
	uint64_t written_bytes() const override { return in.written_bytes(); }
	uint64_t played_bytes() const override { return in.played_bytes(); }
	bool failed() const override { return in.failed(); }
	std::string last_error() const override { return in.last_error(); }
	bool set_gain(double g) override { return in.set_gain(g); }
	OutputPath path() const override { return in.path(); }
};

}  // namespace

TEST(Session, WhereItStandsIsWhereAListenerWouldSay) {
	unsigned first = 1, count = 64;
	if (const char* more = std::getenv("ARIETTA_TEST_STANDING_SEEDS")) std::sscanf(more, "%u:%u", &first, &count);
	// Most at a rate of their own, so that the output is opened for each; now and then two of one rate, which share a stream.
	std::vector<Tune> tunes;
	const auto rate_at = [](int i) { return 8000 + 50 * (uint32_t)(i % 5 == 4 ? i - 1 : i); };
	for (int i = 0; i < 48; ++i) tunes.push_back(at_rate("s" + std::to_string(i), i % 3 == 0 ? 2.0 : 4.5, 600 + (unsigned)i, i + 1, rate_at(i)));
	const auto length_of = [](const std::string& name) { return std::stoi(name.substr(1)) % 3 == 0 ? 2.0 : 4.5; };
	const auto rate_of = [&](const std::string& name) { return name.empty() ? 0 : rate_at(std::stoi(name.substr(1))); };
	// (Repeated, a queue of one rate is a stream without an end, which the output here would take whole.)
	const auto endless = [&](const Names& queue) { return std::all_of(queue.begin(), queue.end(), [&](const std::string& n) { return rate_of(n) == rate_of(queue[0]); }); };
	const auto gain_of = [](double db) { return db <= -100 ? 0 : std::pow(10, db / 20); };
	const auto profile = std::make_shared<EqProfile>(parse_eq("Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4"));
	std::atomic<unsigned> next{first};
	std::atomic<int> asked_in_all{0}, handed_over{0}, refused{0}, failed{0}, ended{0};
	const auto run = [&](unsigned seed) {
		std::mt19937 rng(seed);
		const auto one_of = [&](unsigned n) { return (unsigned)(rng() % n); };
		SCOPED_TRACE("seed " + std::to_string(seed));
		std::string story;
		// (What the player's thread does takes a moment, now and then.)
		const auto naps = std::make_shared<std::atomic<uint32_t>>(seed * 2654435761u);
		const auto nap = [naps] {
			const uint32_t n = naps->fetch_add(0x9e3779b9u);
			const uint32_t r = (n ^ (n >> 15)) * 0x2c1b3c6du >> 16;
			if (r % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(r % 3000));
		};
		std::shared_ptr<Held> held;
		std::shared_ptr<std::atomic<bool>> parked;
		std::unique_ptr<Session> session;
		const auto make = [&] {
			held = std::make_shared<Held>();
			held->out->manual = true;
			held->gives_up = one_of(2) == 0;
			parked = std::make_shared<std::atomic<bool>>(false);
			SessionEvents on;
			on.on_track = on.on_progress = on.on_queue = nap;
			on.on_error = [nap](const std::string&) { nap(); };
			on.on_listened = [nap](const Listened&) { nap(); };
			session = std::make_unique<Session>(std::make_unique<Parked>(held, parked, nap), std::move(on));
			session->seed_shuffle(rng());
		};
		make();
		unsigned used = 0;
		const auto fresh = [&](unsigned n) {
			std::vector<QueueItem> items;
			for (; n > 0 && used < tunes.size(); --n) items.push_back(tunes[used++].item);
			return items;
		};
		Account m;
		double loudest = 0;                    // asked for since all was last carried out,
		size_t opened = 0;                     // and how many streams there had been then
		const auto titles = [&] {
			Names n;
			for (const QueueItem& i : session->state().queue) n.push_back(i.title);
			return n;
		};
		const auto id_of = [&](const std::string& title) {
			for (const QueueItem& i : session->state().queue)
				if (i.title == title) return i.id;
			return (uint64_t)0;
		};
		const auto heard_in = [](const SessionState& s) { return s.playing && s.current >= 0 && (size_t)s.current < s.queue.size() ? s.queue[(size_t)s.current].title : std::string("-"); };
		const auto is = [&] {
			const SessionState s = session->state();
			std::string text = std::string(s.goes_on ? "goes at " : "waits at ") + std::to_string(s.place) + " " + std::to_string(s.place_seconds) + (s.place_paused ? " paused" : "") + " " + std::to_string((int)s.volume_db) + " dB" + (s.stop_after ? " and stops" : "") + ":";
			for (const QueueItem& i : s.queue) text += " " + i.title;
			return text + (s.playing ? "; plays " + heard_in(s) : "; silent") + (parked->load() ? ", parked" : "") + (held->out->snapshot_open() ? ", open" : "") + (held->out->failed ? ", failed" : "") + (session->player().at_rest() ? ", at rest" : "");
		};
		bool certain = false;                  // the player stands in open(), and nothing is done until it is let go
		// The same, at once.
		const auto agrees = [&](const char* when) {
			const SessionState s = session->state();
			// (To stop after what has ended, it may have come to rest already, and that is not taken back then.)
			if (m.held && !certain && !s.stop_after) m.held = false;
			const std::string otherwise = m.otherwise(s);
			if (otherwise.empty()) return true;
			ADD_FAILURE() << when << ", " << otherwise << ": it " << is() << "\nand not: it " << m.said() << "\nafter" << story;
			return false;
		};
		// And so it is in fact, once everything is carried out.
		const auto there = [&](const Account& m) {
			const SessionState s = session->state();
			if (!session->player().at_rest()) return false;
			if (!m.going) return !s.playing && !held->out->snapshot_open() && s.stop_after == m.stops;
			if (heard_in(s) != m.entry || session->player().standing().after != 0) return false;       // (or it was that one before)
			return m.paused ? s.paused : parked->load() && !held->out->failed && held->out->snapshot().back().format.rate == rate_of(m.entry);
		};
		const auto carried_out = [&] {
			m.held = false;
			m.ended.clear(), m.after.clear();
			if (m.going && !m.paused) EXPECT_NEAR(held->out->gain_now(), gain_of(m.db), 1e-9) << story;
			const auto streams = held->out->snapshot();
			for (; opened < streams.size(); ++opened) EXPECT_LE(streams[opened].gain, gain_of(loudest) + 1e-9) << "louder than was asked for, after" << story;
			loudest = m.db;
		};
		const auto settles = [&] {
			if (wait_for([&] { return there(m); }, 8000)) return carried_out(), agrees("settled");
			ADD_FAILURE() << "it did not come to: it " << m.said() << "\nbut: it " << is() << "\nafter" << story;
			return false;
		};
		{
			const std::vector<QueueItem> items = fresh(3 + one_of(4));
			for (const QueueItem& i : items) m.queue.push_back(i.title);
			const size_t at = one_of((unsigned)items.size());
			const double seconds = one_of(2) ? 0 : 1.5;
			session->restore(items, at, seconds);
			m.wait(m.queue[at], seconds);
			story += " restore";
			if (!agrees("restored")) return;
			if (one_of(4) != 0) {
				session->resume();
				m.play(at, seconds);
				story += " play";
			}
		}
		if (!settles()) return;
		for (int round = 0; round < 8; ++round) {
			// Whether what comes next is heard, or kept waiting for its output, while more is asked.
			const bool holds = one_of(3) != 0;
			const std::string open_for = m.going && !m.paused ? m.entry : "";
			certain = holds && !held->gives_up;
			held->hold = holds;
			if (holds) story += " [";
			if (m.going && !m.paused && m.at < 2.8 && length_of(m.entry) > 4 && one_of(6) == 0) {
				// Heard until just before its three seconds are over (which the session has said), or just beyond them.
				const double to = one_of(2) ? 2.9 : 3.1;
				const AudioFormat f = held->out->snapshot().back().format;       // (with the equaliser of more bytes than the file)
				const auto plays = [&](double seconds) { held->out->play((size_t)(seconds * f.rate) * f.frame_bytes()); };
				plays(to - m.at);
				story += " hears-" + std::to_string(to).substr(0, 3);
				if (!wait_for([&] { return std::fabs(session->state().place_seconds - to) < 0.01; })) {
					ADD_FAILURE() << "it was not heard on: " << is() << "\nafter" << story;
					return;
				}
				m.at = session->state().place_seconds;
				if (one_of(2)) {
					// A little more, and "previous" in that moment: which it is, the session says, and keeps to it.
					plays(0.2);
					session->previous();
					const SessionState s = session->state();
					const size_t here = m.place(m.entry);
					story += " and-a-little-more-previous";
					if ((size_t)std::max(0, s.place) == here) m.play(here);
					else m.previous();
					if (!agrees("near three seconds")) return;
				}
			}
			if (m.going && !m.paused && holds && one_of(3) == 0) {
				// It plays to its end. (Where the next is of another rate: else it goes over into it.)
				Account then = m;
				const double length = length_of(m.entry);
				then.ends(length);
				const int before = held->opening;
				if (!(then.going && rate_of(then.entry) == rate_of(m.entry)) && session->player().at_rest() && parked->load()) {
					m = then;
					story += " ends";
					++ended;
					const bool over = wait_for([&] {
						held->out->play(SIZE_MAX);
						return m.going ? held->opening > before : !session->state().goes_on;
					}, 8000);
					if (!over) {
						ADD_FAILURE() << "its end did not come: " << m.said() << "\nbut: it " << is() << "\nafter" << story;
						return;
					}
					if (!agrees("ended")) return;
					if (!m.going && !settles()) return;
				}
			}
			bool idle = !m.going;                  // (it is at rest, and known to be)
			bool was_paused = m.paused;
			// One thing asked of the session, and what it is to a listener. False: not now.
			std::function<void(Account&)> to_them;
			const auto ask = [&]() -> bool {
				// Nothing of the entry has been heard: only where its output is certainly kept waiting.
				const bool unheard = !m.after.empty() && holds && !was_paused && rate_of(m.entry) != rate_of(open_for);
				const auto one = [&](const std::string& what, std::function<void(Account&)> does) {
					story += " " + what;
					to_them = std::move(does);
				};
				switch (one_of(28)) {
				case 0:
				case 1:
				case 2: one("next", [](Account& m) { m.next(); }), session->next(); return true;
				case 3:
				case 4: one("previous", [](Account& m) { m.previous(); }), session->previous(); return true;
				case 5:
				case 6: {
					if (m.queue.empty()) return false;
					const std::string what = one_of(4) == 0 && !m.entry.empty() ? m.entry : m.queue[one_of((unsigned)m.queue.size())];
					const double seconds = one_of(3) ? 0 : 1.0;
					one("click-" + what, [=](Account& m) { m.click(m.place(what), seconds); });
					session->play_entry(id_of(what), seconds);
					return true;
				}
				case 7: one("stop", [](Account& m) { m.stop(); }), session->halt(); return true;
				case 8:
				case 9:
					if (m.going) return false;
					one("play", [](Account& m) { m.go_on(); }), session->resume();
					return true;
				case 10: {
					if (!m.going && !idle) return false;          // (about the track still being let go of: passed over)
					const double seconds = one_of(2) ? 0.5 : 3.2;
					if (m.queue.empty() || (length_of(m.going && !m.ended.empty() ? m.ended : m.entry.empty() ? m.queue[0] : m.entry) < 4 && seconds > 1)) return false;
					one("seek", [=](Account& m) { m.seek(seconds); }), session->seek_to(seconds);
					return true;
				}
				case 11:
				case 12:
				case 13: {
					const std::vector<QueueItem> items = fresh(1 + one_of(2));
					if (items.empty()) return false;
					Names now = m.queue;
					const size_t at = m.place(m.entry) < now.size() ? m.place(m.entry) + 1 : 0;
					std::string names;
					for (size_t i = 0; i < items.size(); ++i) now.insert(now.begin() + (long)(at + i), items[i].title), names += "-" + items[i].title;
					one("play-next" + names, [=](Account& m) { m.edited(now, ""); }), session->play_next(items);
					return true;
				}
				case 14: {
					const std::vector<QueueItem> items = fresh(1);
					if (items.empty() || session->state().shuffle) return false;
					Names now = m.queue;
					now.push_back(items[0].title);
					one("add-" + items[0].title, [=](Account& m) { m.edited(now, ""); }), session->append(items);
					return true;
				}
				case 15:
				case 16: {
					// One taken out, or several, and now and then the last.
					if (m.queue.empty() || (m.queue.size() < 4 && one_of(4) != 0)) return false;
					std::set<std::string> out;
					for (unsigned n = 1 + one_of(2); n > 0; --n) out.insert(one_of(3) == 0 && !m.entry.empty() ? m.entry : m.queue[one_of((unsigned)m.queue.size())]);
					std::string names;
					std::vector<uint64_t> ids;
					for (const std::string& n : out) ids.push_back(id_of(n)), names += "-" + n;
					Names now;
					std::string instead;
					const size_t here = m.place(m.entry);
					for (size_t i = 0; i < m.queue.size(); ++i) {
						if (out.count(m.queue[i])) continue;
						now.push_back(m.queue[i]);
						if (instead.empty() && i > here) instead = m.queue[i];
					}
					if (m.all && endless(now)) return false;
					one("take-out" + names, [=](Account& m) { m.edited(now, instead); });
					if (ids.size() == 1 && one_of(2)) session->remove(ids[0]);
					else session->remove(ids);
					return true;
				}
				case 17: {
					// One dragged elsewhere. (Between two of which the second may be heard by now or not: left out.)
					if (m.queue.size() < 2) return false;
					const std::string what = m.queue[one_of((unsigned)m.queue.size())];
					const size_t to = one_of((unsigned)m.queue.size());
					Names now = m.queue;
					now.erase(std::find(now.begin(), now.end(), what));
					now.insert(now.begin() + (long)to, what);
					Account then = m;
					then.edited(now, "");
					if (then.entry != m.entry && !unheard) return false;
					one("drag-" + what + "-" + std::to_string(to), [=](Account& m) { m.edited(now, ""); }), session->move(id_of(what), to);
					return true;
				}
				case 18: {
					const bool on = !m.all;
					if (on && m.queue.size() < 4) return false;
					one(on ? "repeat" : "no-repeat", [=](Account& m) { m.all = on; }), session->set_repeat(on ? Player::Repeat::All : Player::Repeat::Off);
					return true;
				}
				case 19: one("equaliser", [](Account&) {}), session->set_equaliser(one_of(2) ? profile : nullptr); return true;
				case 20: {
					// Shuffled: what is behind the place, and only that. (Which way, the session says.)
					if (!m.after.empty()) return false;
					const bool on = !session->state().shuffle;
					if (!on && m.going) return false;
					const Names was = m.queue;
					session->set_shuffle_mode(on ? (one_of(2) ? Shuffle::Tracks : Shuffle::Albums) : Shuffle::Off);
					const Names now = titles();
					one(on ? "shuffle" : "no-shuffle", [=](Account& m) { m.queue = now; });
					Names one = was, other = now;
					std::sort(one.begin(), one.end());
					std::sort(other.begin(), other.end());
					EXPECT_EQ(one, other) << story;
					const size_t kept = std::min(m.place(m.entry) < was.size() ? m.place(m.entry) + 1 : 1, was.size());
					if (on) EXPECT_TRUE(std::equal(was.begin(), was.begin() + (long)kept, now.begin())) << story;
					return true;
				}
				case 21:
				case 22: {
					// (With nothing going there is nothing to pause.)
					const bool on = !(m.going && m.paused);
					one(on ? "pause" : "unpause", [=](Account& m) { m.paused = m.going && on; });
					if (one_of(2)) session->toggle_pause();
					else session->set_paused(on);
					return true;
				}
				case 23:
				case 24: {
					const double to = std::array<double, 4>{0, -20, -45.5, -100}[one_of(4)];
					const bool step = one_of(3) == 0, up = one_of(2);
					const double db = !step ? to : std::min(0.0, up ? std::max(m.db + 3, -60.0) : m.db - 3 < -60 ? -100.0 : m.db - 3);
					one("volume" + std::to_string((int)db), [=](Account& m) { m.db = db; });
					loudest = std::max(loudest, db);
					if (step) session->player().change_volume_db(up ? 3 : -3);
					else session->set_volume_db(to);
					return true;
				}
				case 25:
				case 26: {
					// To stop after this track, or not after all. Late (it has ended, and it waits only for that), it goes on
					// or not by whether the player has come to rest: known only where it stands in open().
					const bool on = one_of(3) == 0 ? m.stops || m.held : !(m.stops || m.held);
					if (m.held && !on && !certain) return false;
					one(on ? "stop-after" : "no-stop-after", [=](Account& m) { m.stop_after(on); }), session->set_stop_after(on);
					return true;
				}
				default: {
					if (one_of(3) != 0) return false;
					if (one_of(2)) {
						if (m.all) return false;
						one("clear", [](Account& m) { m.edited({}, ""); }), session->clear();
						return true;
					}
					const std::vector<QueueItem> items = fresh(3);
					if (items.empty()) return false;
					Names now;
					for (const QueueItem& i : items) now.push_back(i.title);
					session->play(items);
					now = titles();                                // (shuffled, perhaps)
					one("play-anew", [=](Account& m) { m.queue = now, m.click(0, 0); });
					return true;
				}
				}
			};
			for (unsigned k = one_of(6); k > 0; --k) {
				if (one_of(3) == 0) std::this_thread::sleep_for(std::chrono::microseconds(one_of(4000)));
				if (!ask()) continue;
				++asked_in_all;
				const bool shown = m.going && !m.ended.empty();
				to_them(m);
				if (m.going) idle = false;
				if (m.paused) was_paused = true;
				if (!agrees("at once")) return;
				// (Paused with an output that gives up, the next is shown as heard, or the one before still is.)
				if (shown && m.going && m.paused && !certain) break;
			}
			const unsigned what = one_of(6);
			if (what == 0) {
				// Another output takes over, whatever the first is at.
				story += " other-output";
				++handed_over;
				const SessionState s = session->state();
				held->hold = false;
				const Hearing heard = session->close();
				session.reset();
				make();
				loudest = m.db;
				opened = 0;
				session->take_over(s, heard);
				m.taken_over();
				if (!agrees("handed over")) return;
			} else if (m.going && (holds ? what == 1 : what == 2)) {
				// The output will not have it, or it fails; and perhaps something is asked in that moment, before or after
				// the player has seen that: then it is asked of what goes on or of what waits. (One that was open for the
				// entry all along goes on where the output only refuses.)
				const bool fails = what == 2;
				if (fails && !settles()) return;
				if (fails && !m.going) continue;
				story += fails ? " fails" : " refused";
				++(fails ? failed : refused);
				const Account was = m;
				if (fails) {
					held->out->fail();
				} else {
					std::lock_guard lock(held->out->mutex);
					held->out->refuse_all = true;
				}
				held->hold = false;
				certain = false;
				std::vector<Account> may;
				if (one_of(3) != 0) {
					if (one_of(2)) std::this_thread::sleep_for(std::chrono::microseconds(one_of(30000)));
					// To what goes on (where it had ended, that may be seen still, or what comes), or to what waits.
					Account heard = m, waits = m.let_down();
					heard.after.clear(), heard.ended.clear();
					was_paused = true, idle = false;
					if (ask()) {
						++asked_in_all;
						const Account before = waits;
						const SessionState s = session->state();
						bool of_going = false, of_waiting = false;
						for (Account* one : {&m, &heard, &waits}) {
							to_them(*one);
							if (!one->otherwise(s).empty()) continue;
							(one == &waits ? of_waiting : of_going) = true;
							may.push_back(*one);
						}
						for (const Account* one : {&m, &heard})
							if (one->let_down().otherwise(s).empty()) of_waiting = true;            // (seen to have stopped there since)
						if (before.otherwise(s).empty()) of_waiting = true, may.push_back(before);      // (a seek of what is just being let go of is passed over)
						if (!of_going && !of_waiting) {
							ADD_FAILURE() << "at once: it " << is() << "\nand neither: it " << m.said() << "\nnor: it " << waits.said() << "\nafter" << story;
							return;
						}
						// Where that leads elsewhere, it is tried, whatever became of the output before; and not else.
						const bool elsewhere = m.going && !m.paused && m.entry != was.entry;
						if (!(fails && elsewhere && of_going && !of_waiting)) may.push_back(m.let_down()), may.push_back(heard.let_down());
						if (!fails) may.push_back(waits.let_down());
					}
				}
				if (may.empty()) {
					if (!fails) may.push_back(m);
					may.push_back(m.let_down());
				}
				if (fails && m.paused) may.push_back(m), may.push_back(was);      // (paused, it may only be opened now, and nothing of the failure is left)
				const Account* came = nullptr;
				const bool rests = wait_for([&] {
					if (fails && [&] { std::lock_guard lock(held->out->mutex); return held->out->failed && held->out->open; }()) return false;     // (not seen yet)
					for (const Account& one : may)
						if (there(one) && one.otherwise(session->state()).empty()) return came = &one, true;
					return false;
				}, 8000);
				if (!rests) {
					ADD_FAILURE() << "it did not come to: it " << may[0].said() << (may.size() > 1 ? "\nnor: it " + may[1].said() : "") << "\nbut: it " << is() << "\nafter" << story;
					return;
				}
				m = *came;
				carried_out();
				if (!m.going && !m.queue.empty()) {
					// (Waiting at the first, it may be meant by its name or by its place: by its name from now on.)
					session->seek_to(0);
					m.seek(0);
				}
				std::lock_guard lock(held->out->mutex);
				held->out->refuse_all = false;
			}
			held->hold = false;
			if (holds) story += " ]";
			if (!settles()) return;
		}
	};
	std::vector<std::thread> each;
	for (int i = 0; i < 8; ++i)
		each.emplace_back([&] {
			for (unsigned seed; (seed = next++) < first + count;) run(seed);
		});
	for (std::thread& t : each) t.join();
	std::printf("    %d asked, %d ended by themselves, %d handed over, %d refused, %d failed\n", asked_in_all.load(), ended.load(), handed_over.load(), refused.load(), failed.load());
}
