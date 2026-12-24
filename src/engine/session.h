// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A listening session: a player that stays, in a thread of its own, and the queue as a listener
// sees it. This is what a program with a window talks to. Everything here may be called from any
// thread; what happens is reported through the callbacks, from the player's thread or the caller's.
//
// The queue is kept in the order it plays. Shuffling reorders what comes after the entry being
// heard (so nothing is played twice before everything was played once), and switching it off puts
// the queue back in the order it was made in. Shuffling by albums keeps each album together and
// in its own order, and shuffles the albums. Edits never interrupt the music unless they take
// away what is being heard (see Player::set_queue).
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "engine/player.h"

namespace arietta {

struct QueueItem {
	uint64_t id = 0;                   // given by the session; tells entries apart for good
	TrackRef ref;
	int64_t library_track = 0;         // the track in the library, if it is from there
	std::string title, artist, album;  // for showing the queue without asking anybody
	double seconds = 0;
	// What is known about its loudness from elsewhere (a library's measurement); see level.h.
	LoudnessValues loudness = {};
	// What it stays together with when the queue is shuffled by albums: a name for its album,
	// the same for all tracks of it. Empty: the folder its file lies in stands for the album.
	std::string group;
};

enum class Shuffle { Off, Tracks, Albums };

struct SessionState {
	std::vector<QueueItem> queue;      // in playing order
	// Which queue that is: a number that is another one after every change of the queue (and
	// for every session). Whoever looks often says which one it has (`Session::state(have)`):
	// if that is the queue there is, `queue` comes back empty and `queue_kept` says so, and a
	// queue of a whole library is not copied four times a second.
	uint64_t queue_version = 0;
	bool queue_kept = false;
	int current = -1;                  // the place in it of what is being heard; -1: nothing
	uint64_t current_id = 0;
	bool playing = false;              // something is heard or about to be (also while paused)
	bool paused = false;
	double position = 0, duration = 0;
	NowPlaying now;                    // codec, format and the way to the device of what is heard
	double volume_db = 0;
	Player::Repeat repeat = Player::Repeat::Off;
	bool shuffle = false;              // in any way
	Shuffle shuffle_mode = Shuffle::Off;
	bool stop_after = false;           // playback will stop when the track being heard has ended
	LevelMode level = LevelMode::Off;  // everything played equally loud, and how (see level.h)
	double level_target = -18.0;       // and how loud that is, in LUFS
	bool deemphasis = true;            // pre-emphasis is undone where a disc or its sheet says so
	CrossfadeSetting crossfade;        // the end of a track laid over the beginning of the next; off: none
	std::string equaliser;             // the name of the equaliser's profile; empty: none
	std::string correction;            // the name of the correction filter; empty: none
	CrossfeedSetting crossfeed;        // crossfeed for headphones; off: none
	SpeedSetting speed, talk_speed;    // another speed or pitch for music, and for talk; as recorded: off
	uint32_t to_dsd = 0;               // everything as DSD at this rate (Player::set_dsd_output); 0: off
	unsigned to_dsd_order = 0;         // and its modulator: 0 the one that looks ahead where it keeps up, or 7 or 5
	bool streams = true;               // coded streams go to a receiver that takes them (Player::set_stream_mode)
	bool upsampling = false;           // PCM goes out at the device's highest rate that suits it
	UpsampleTo upsample_to;            // or the rate chosen (Player::set_upsample_to)
	ResampleFilter filter = ResampleFilter::Sharp;   // the filter wherever the rate is changed here
	// Where "play" continues while nothing plays: the queue of last time and the place in it
	// (see restore()), or the queue's beginning. -1: there is nothing to continue.
	int resume = -1;
	double resume_seconds = 0;
};

// An entry of the queue has stopped being heard: what it was and how much of it was heard,
// for whoever keeps a record of what was listened to. Said of every entry, of a library or not.
struct Listened {
	int64_t library_track = 0;         // the track in the library, if it is from there
	std::string path;                  // its file
	std::string title, artist, album;  // as the queue showed it
	// How long it was heard: the time it played, without pauses and without what a jump in it
	// passed over (so a track heard twice over by jumping back counts twice its length).
	double seconds = 0;
	double duration = 0;               // how long it is; 0: not known
	bool counted = false;              // to its end, or half of it, or four minutes: a play
	double left_at = 0;                // where it was when it stopped being heard
	bool ended = false;                // it was heard to its end
	std::string codec;                 // "FLAC", "DSF" ...
	bool dsd = false;                  // the file holds DSD
	bool whole_numbers = true;         // its samples are whole numbers (false: decoded from a lossy kind of file, or a file of fractions)
};

struct SessionEvents {
	std::function<void()> on_queue;                           // the queue changed
	std::function<void()> on_track;                           // another entry is heard, or nothing any more
	std::function<void()> on_progress;                        // position, pause, the way to the device, volume
	std::function<void(const std::string&)> on_error;
	std::function<void(const std::string&)> on_notice;
	std::function<void(const Interruption&)> on_interruption;   // PlayerEvents::on_interruption, as it comes
	// A track of the library was heard (half of it or four minutes), or left early for another one.
	std::function<void(int64_t library_track, bool heard)> on_heard;
	// Any entry was left after something of it was heard (see Listened).
	std::function<void(const Listened&)> on_listened;
};

class Session {
public:
	explicit Session(std::unique_ptr<Output> output, SessionEvents events = {});
	~Session();
	Session(const Session&) = delete;
	Session& operator=(const Session&) = delete;

	Player& player() { return player_; }                     // for its settings (DSD mode and the like), before anything plays
	SessionState state(uint64_t have_queue = 0) const;

	// A new queue, playing from `index` (from `seconds` into it). With shuffle on, that entry comes
	// first and the rest follow shuffled.
	void play(std::vector<QueueItem> items, size_t index = 0, double seconds = 0);
	void append(std::vector<QueueItem> items);                // at the end
	void play_next(std::vector<QueueItem> items);             // behind what is being heard
	void remove(uint64_t id);
	size_t remove(const std::vector<uint64_t>& ids);          // several at once (one change of the queue); how many went
	void move(uint64_t id, size_t to);                        // to that place in the queue
	size_t move_next(const std::vector<uint64_t>& ids);       // behind what is being heard, in the order they stand; how many
	void clear();                                             // empties the queue; the music stops
	void play_entry(uint64_t id, double seconds = 0);
	// New names for entries already in the queue (a disc's, looked up after it was queued):
	// `change` is given each entry and says whether it changed it. Only what is shown changes.
	void rename(const std::function<bool(QueueItem&)>& change);
	// The entries whose files lie under the folder `from` lie under `to` now (a library folder found
	// again elsewhere): their paths are changed, and the player is handed the queue again.
	void relocate(const std::string& from, const std::string& to);
	// The queue of an earlier session, and the place the listener was at: nothing plays (no device
	// is opened) until resume() is called. `shuffle`: how it was being shuffled; the order stays
	// as it is given (it is the order the listener had), and what is added later is mixed in.
	void restore(std::vector<QueueItem> items, size_t index, double seconds, Shuffle shuffle = Shuffle::Off);
	// Plays from the place to continue at; does nothing if something plays or the queue is empty.
	void resume();

	void next() { player_.next(); }
	void previous() { player_.previous(); }
	void set_paused(bool paused) { player_.set_paused(paused); }
	void toggle_pause() { player_.toggle_pause(); }
	void seek_to(double seconds) { player_.seek_to(seconds); }
	void halt();
	void set_volume_db(double db) { player_.set_volume_db(db); }
	void set_repeat(Player::Repeat repeat);
	void set_shuffle(bool shuffle) { set_shuffle_mode(shuffle ? Shuffle::Tracks : Shuffle::Off); }
	void set_shuffle_mode(Shuffle mode);
	// Stop when the track being heard has ended; "play" then goes on with what would have come.
	// Holds for one stop (see Player::set_stop_after).
	void set_stop_after(bool on);
	// Everything equally loud (Player::set_level). What plays goes on at its new level from where it is.
	void set_level(LevelMode mode);
	// How loud "equally loud" is, in LUFS (-18 is ReplayGain's reference).
	void set_level_target(double target_lufs);
	// An equaliser for everything that plays (Player::set_equaliser); null: none.
	void set_equaliser(std::shared_ptr<const EqProfile> profile);
	std::shared_ptr<const EqProfile> equaliser() const;
	// A correction filter (Player::set_correction); null: none.
	void set_correction(std::shared_ptr<const Correction> correction);
	std::shared_ptr<const Correction> correction() const;
	// Crossfeed for headphones (Player::set_crossfeed); a setting that is off: none.
	void set_crossfeed(const CrossfeedSetting& setting);
	// The levels of a mix down (Player::set_downmix_levels).
	void set_downmix_levels(const MixLevels& levels);
	// The filter and level of DSD converted to PCM (Player::set_dsd_to_pcm).
	void set_dsd_to_pcm(const DsdConversion& choice);
	// Whether pre-emphasis is undone (Player::set_deemphasis; on unless switched off).
	void set_deemphasis(bool on);
	// The end of a track laid over the beginning of the next (Player::set_crossfade).
	void set_crossfade(const CrossfadeSetting& setting);
	// Another speed or pitch for music, or for talk (Player::set_speed).
	void set_speed(const SpeedSetting& setting, bool talk = false);
	// Everything as DSD (Player::set_dsd_output); 0: off. `order`: 0 the modulator that looks
	// ahead where this computer keeps up with it (else the plain one of order 7), or 7 or 5.
	void set_dsd_output(uint32_t dsd_rate, unsigned order = 0);
	// DSD stays DSD where it would be made into PCM on the way (Player::set_dsd_stays).
	void set_dsd_stays(bool on);
	// Upsampling and the filter that does it (Player::set_upsampling, set_resample_filter).
	void set_upsampling(bool on);
	void set_upsample_to(const UpsampleTo& to);
	void set_resample_filter(ResampleFilter filter);
	// Dolby and DTS streams handed to a receiver that decodes them (Player::StreamMode::Auto), or
	// always decoded here.
	void set_streams(bool on);
	// What is set here, for another player (the self-test's) to play as music plays: the stages,
	// their settings and the volume, as they are now (a copy: it may be used from any thread, and
	// after this session is gone).
	std::function<void(Player&)> configuration() const;
	// For tests: the same shuffle every time.
	void seed_shuffle(uint32_t seed) { random_.seed(seed); }

private:
	struct Entry {
		QueueItem item;
		uint64_t natural = 0;          // its place in the order the queue was made in
	};
	void push_queue(size_t if_gone);   // hands the queue to the player; call with the mutex held
	size_t place_of(uint64_t id) const;
	// The place what comes "next" is counted from: the entry being heard; the one that was asked
	// for or that playback has gone to ("next", "previous", the end of the one before), while it
	// is still being opened; or, while nothing plays, the one "play" goes on with. The queue's
	// size where there is none ("play" then begins at the first).
	size_t place_to_go_by() const;
	void go_on_at(size_t place, double seconds);   // where "play" goes on while nothing plays; no place: at the first
	void go_on_with_the_next(size_t place);        // that entry was taken out: with the one that stands at `place` now
	void shuffle_behind(size_t index);
	void queue_changed();              // another number for the queue; the mutex is held
	uint64_t queue_version_ = 0;

	SessionEvents events_;
	Player player_;
	mutable std::mutex mutex_;
	std::vector<Entry> entries_;
	uint64_t next_id_ = 1, next_natural_ = 1;
	uint64_t current_id_ = 0;
	bool playing_ = false, paused_ = false, stop_after_ = false;
	Shuffle shuffle_ = Shuffle::Off;
	LevelMode level_ = LevelMode::Off;
	double level_target_ = -18.0;
	std::shared_ptr<const EqProfile> equaliser_;
	std::shared_ptr<const Correction> correction_;
	CrossfeedSetting crossfeed_;
	SpeedSetting speed_, talk_speed_;
	MixLevels downmix_levels_;
	DsdConversion dsd_to_pcm_;
	bool deemphasis_ = true;
	CrossfadeSetting crossfade_;
	uint32_t to_dsd_ = 0;
	unsigned to_dsd_order_ = 0;
	bool dsd_stays_ = false;
	bool upsampling_ = false;
	UpsampleTo upsample_to_;
	bool streams_ = true;
	ResampleFilter filter_ = ResampleFilter::Sharp;
	double position_ = 0, duration_ = 0;
	int64_t current_library_track_ = 0;
	QueueItem current_item_;           // what is being heard, kept like the number above
	double heard_ = 0;                 // how long it has been heard so far
	double heard_until_ = -1;          // the place in it at the last report; -1: none yet
	uint64_t resume_id_ = 0;           // the entry to continue with while nothing plays; 0: the first
	uint64_t instead_id_ = 0;          // the one that comes in the place of what was heard and has been taken out
	double resume_seconds_ = 0;
	bool asked_ = false;               // that entry was asked for and is not heard yet (its output may take seconds to open)
	std::atomic<bool> leaving_for_silence_{false};   // halted, cleared or closed: what is left now is not "skipped"
	NowPlaying now_;
	double volume_db_ = 0;
	Player::Repeat repeat_ = Player::Repeat::Off;
	std::mt19937 random_{std::random_device{}()};
	std::thread thread_;
};

}  // namespace arietta
