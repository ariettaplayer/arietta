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
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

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
