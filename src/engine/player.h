// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plays a queue of tracks through one Output. Tracks with the same stream format follow each
// other without a gap; a format change (e.g. FLAC -> DSD) plays out the old stream and opens a new one.
//
// The decoder runs ahead of what is heard (the output buffers about two seconds). Everything the
// listener does refers to what they hear: "next" goes to the track after the audible one, seeking
// moves within the audible one.
#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/crossfade.h"
#include "engine/device_caps.h"
#include "engine/eq.h"
#include "engine/processing.h"
#include "engine/resampler.h"
#include "engine/output.h"
#include "engine/source.h"

namespace arietta {

struct NowPlaying {
	size_t index = 0;
	TrackRef ref;
	TrackInfo info;
	std::string codec;
	AudioFormat source_format;
	std::string output_path;       // what happens between the file and the device, for display
	// The same in its parts: what Arietta does to the samples, one entry per stage and in their
	// order (empty: nothing), and what becomes of them from there to the device.
	std::vector<std::string> stages;
	std::vector<std::string> stage_kinds;   // each stage's kind (Processor::kind: "eq", "resample", "crossfade" ...), "" for none
	std::string device_path;
	uint32_t stream_rate = 0, system_rate = 0;  // format sent and clock observed (zero if unknown)
	bool system_resampled = false;
	// What reaches the device is what is in the file, sample for sample (bit for bit, for DSD
	// that goes out as DSD), and that is checked: Arietta does nothing to it, and nothing does
	// on the way from there. What a window lights its mark for.
	bool exact = false;
	bool shaped = false;           // a dither on the way is noise-shaped (the listener's setting at work: dither.h)
	// Arietta's own volume as the output applies it (1: full or none; 0: silent). Named in the
	// path's own words with the device's part; a window shows it as Arietta's step too.
	double own_gain = 1.0;
	double duration = 0;
	double from = 0;                   // where in it it is first heard (further in after a jump, or going on where it was left)
	bool converted_from_dsd = false;   // the file holds DSD, but PCM made from it is what plays
	uint64_t id = 0;                   // the queue entry's own number (see QueueEntry); it stays when the queue is edited
	// If it is played at another level than its own, to be as loud as the rest (see level.h):
	// by how much, and the words for it that are also part of `output_path`.
	double level_db = 0;
	std::string level;
	bool level_for_peaks = false;      // ... or lower only so that its peaks have room (LevelChoice::for_peaks), with nothing switched on for it
	// Levelling is on and this track is left at its own level: why ("a disc in the drive is not
	// measured", "DSD goes out as DSD"). Part of `output_path` as "not levelled (...)", not a
	// stage: nothing is done to the samples, and the mark stays lit.
	std::string not_levelled;
	// Said again of the entry being heard because what it plays has other names now (a station
	// said what song it sends): only `info` is new, and the entry goes on where it is.
	bool retitled = false;
	// It is talk (an audiobook, a podcast: is_talk in speed.h), which has a speed of its own.
	bool talk = false;
};

// One place in the queue. The number tells entries apart, also two that are the same track, and
// follows an entry when the queue is edited; the caller chooses it (never 0).
struct QueueEntry {
	TrackRef ref;
	uint64_t id = 0;
	// What is known about its loudness from elsewhere (a library's own measurement). Where this
	// says nothing, the file's tags are asked.
	LoudnessValues loudness = {};
};

// Something that interrupted the sound, said as it happens (PlayerEvents::on_interruption), for a
// count of them over a stretch of time (the app's diagnostics under the report about the output).
struct Interruption {
	enum Kind {
		RanDry,       // the output had nothing to play for `seconds` (the decoder or the source fell behind)
		Underruns,    // the device ran dry `count` times and was brought back by its driver; how long is not known
		CarriedOn,    // the output failed and was opened again at the place heard (`why`)
		Failed,       // the output failed and could not be carried on (`why`): playing stopped there
	} kind = RanDry;
	double seconds = 0;
	uint64_t count = 1;
	std::string why;
};

struct PlayerEvents {
	std::function<void(const NowPlaying&)> on_track;                  // when a track becomes audible
	std::function<void(double position, double duration, bool paused)> on_progress;
	std::function<void(const std::string&)> on_error;                 // something could not be played as it should
	std::function<void(const std::string&)> on_notice;                // worth knowing, nothing went wrong
	// The way to the device changed while a track plays (for example the sound system started to
	// resample because another program began to play). The text replaces NowPlaying::output_path.
	std::function<void(const std::string&)> on_output_path;
	std::function<void(double db)> on_volume;                         // the volume was set (0 = full, -100 = silent)
	// Nothing plays any more and nothing is waiting to (the queue ended, or playback was halted), in
	// a player that was told to stay (set_stay).
	std::function<void()> on_idle;
	// Playback stopped at the end of a track because that was asked for (set_stop_after), or at an
	// entry the output would not take or failed in (a player that stays). `next`: the number of the
	// entry "play" goes on with, 0 if none; `seconds`: where in it (0 after a track's end; the
	// place heard where the output failed). on_idle follows.
	std::function<void(uint64_t next, double seconds)> on_stopped_after;
	// An entry is no longer the one being heard, having got as far as `position` seconds. `ended`:
	// it played to its end (and the next one follows, or nothing does); otherwise the listener left
	// it, for another entry or for silence. Going elsewhere within the same entry is not leaving it.
	std::function<void(const NowPlaying&, double position, bool ended)> on_left;
	// Comes with on_output_path: the same change as its parts, with what goes with them (the
	// NowPlaying of what is heard: stages, device_path, exact, shaped, not_levelled).
	std::function<void(const NowPlaying&)> on_path_parts;
	// What interrupted the sound, as it happens (a stream's lack of audio and its device's
	// recoveries are looked at with each report of the place, and at its end).
	std::function<void(const Interruption&)> on_interruption;
};

class Player {
public:
	// What to do with DSD.
	enum class DsdMode {
		Auto,     // native DSD if the output takes it, otherwise convert to PCM and say so
		Native,   // native DSD or nothing
		Pcm,      // always convert to PCM
	};

	// What to do when the sound system does not run at a stream's rate and would resample it.
	enum class ResampleMode {
		Auto,     // resample here, with our own filter, to the rate the sound system runs at
		Off,      // leave it to the sound system
	};

	// What to do with audio coded in a form a receiver decodes itself (Dolby Digital and the
	// like: bitstream.h).
	enum class StreamMode {
		Auto,     // handed to the receiver as the file has it, where the output says its receiver takes
		          // it and nothing is to be done to the sound here; decoded here otherwise
		Off,      // always decoded here
	};

	explicit Player(std::unique_ptr<Output> output);
	void set_events(PlayerEvents ev) { events_ = std::move(ev); }
	void set_dsd_mode(DsdMode mode) { dsd_mode_ = mode; }
	// Changed while something plays, what plays is opened anew at its place (a stream that is
	// handed over is decoded from there on, or the other way round).
	void set_stream_mode(StreamMode mode);
	void set_resample_mode(ResampleMode mode) { resample_mode_ = mode; }
	// What to do with audio the device has no loudspeakers for (5.1 on a stereo DAC).
	enum class DownmixMode {
		Auto,     // mix it down here, by known rules (see downmix.h), and say so
		Off,      // hand it on as it is: the sound system mixes, a direct output refuses
	};
	void set_downmix_mode(DownmixMode mode) { downmix_mode_ = mode; }
	// Playing everything equally loud (see level.h). Off unless asked for. Tracks whose loudness
	// nobody knows play as they are, untouched. `target_lufs`: how loud everything is to be.
	// `also_dsd`: DSD is converted to PCM for it; otherwise DSD that goes out as DSD is left at
	// its own level. Thread-safe; what plays is rebuilt at the place it is at.
	void set_level(LevelMode mode, double target_lufs = -18.0, bool also_dsd = false);
	// An equaliser for everything that plays (see eq.h); null: none. Off unless asked for. DSD is
	// converted to PCM for it (and that is said), unless native DSD was demanded: then DSD goes
	// past it. Thread-safe; what plays is rebuilt at the place it is at.
	void set_equaliser(std::shared_ptr<const EqProfile> profile);
	// A correction filter for everything it has filters for (see correction.h); null: none. As
	// with the equaliser: off unless asked for, DSD is converted to PCM for it and that is said.
	void set_correction(std::shared_ptr<const Correction> correction);
	// Crossfeed for headphones, on audio that is left and right (see crossfeed.h); a setting that
	// is off: none. The same holds for it.
	void set_crossfeed(const CrossfeedSetting& setting);
	// The levels of a mix down (see downmix.h); a change rebuilds what plays at its place, like
	// the stages above.
	void set_downmix_levels(const MixLevels& levels);
	// The filter and level for DSD converted to PCM (see dsd_to_pcm.h); DSD that goes out as DSD
	// has nothing to do with it.
	void set_dsd_to_pcm(const DsdConversion& choice);
	// Whether pre-emphasis is undone where a disc or its sheet says it was mastered with it (on
	// unless switched off; see deemphasis.h). Such a track has the stage, and only such a track.
	void set_deemphasis(bool on);
	// Another speed or pitch (see speed.h), for music or for talk (`talk`: an audiobook, a
	// podcast; is_talk), never for a station; as recorded: off. Like the equaliser it works on
	// PCM: DSD is converted for it (and that is said), and Dolby and DTS are decoded here instead
	// of being handed to a receiver. The place in the track goes on in the track's own seconds (a
	// minute of a track at twice its speed takes half a minute).
	void set_speed(const SpeedSetting& setting, bool talk = false);
	// Everything as DSD: PCM is made into DSD at this rate (2822400 for DSD64, twice, four and
	// eight times that for DSD128, DSD256 and DSD512) with the modulator that looks ahead where
	// this computer keeps up with it (`order` 0), or the plain one of order 5 or 7 (see
	// pcm_to_dsd.h); 0: off. DSD that nothing is done to still goes out as it is. DSD that has to become PCM on
	// the way (an equaliser, a mix, levelling) is made into DSD again. Where the output takes no
	// DSD at that rate, and while the volume is turned down, PCM is played and that is said.
	// Thread-safe; what plays is rebuilt at the place it is at.
	void set_dsd_output(uint32_t dsd_rate, unsigned order = 0);
	uint32_t dsd_output() const { return to_dsd_rate_.load(); }
	// DSD stays DSD (off unless asked): where DSD would be made into PCM for the volume, a filter
	// (equaliser, correction, crossfeed), levelling or a mix, it is made into PCM for that and into
	// DSD again at its own rate by Arietta's modulator (the one set_dsd_output names), where the
	// output takes it; the volume then works before the modulator (make_live_gain), heard as late
	// as what is queued. Never bit-perfect, and said in the path. DSD that nothing is done to
	// still goes out as it is. Thread-safe; what plays is rebuilt at the place it is at.
	void set_dsd_stays(bool on);
	bool dsd_stays() const { return dsd_stays_.load(); }
	// Which of Arietta's filters does the work wherever the sample rate is changed here (see
	// resampler.h); the sharp, symmetric one unless another is asked for.
	void set_resample_filter(ResampleFilter filter);
	// Upsampling: PCM the device would take as it is goes out at the highest rate the device has
	// that is a power of two times its own, through that filter. Off unless asked for. Not for
	// DSD, and not where "everything as DSD" does the same in its own way.
	void set_upsampling(bool on);
	// Which rate upsampling goes to (device_caps.h): as it is made, the highest rate the device has
	// that is two to sixteen times the file's; or at most so many times, at most a rate, rates of
	// the other family too, or one rate for everything. Taken on as set_upsampling is, where it
	// is on.
	void set_upsample_to(const UpsampleTo& to);
	// Bits per sample to send. 0 (default): as many as the audio has, reduced with dither only if the
	// device takes fewer. -1: never reduce here. 8 to 24: always reduce to that many, with dither.
	void set_output_bits(int bits) { output_bits_ = bits; }
	void run(const std::vector<TrackRef>& queue);   // blocks until the queue ends or stop()
	// The same with entries that carry their own numbers, from a place in the queue. `start_index`
	// beyond the queue: nothing plays until play_at() says what (a player that stays, see below).
	void run(std::vector<QueueEntry> queue, size_t start_index = 0, double start_seconds = 0);

	// For a program that stays open: when the queue has played out, run() does not return but waits
	// for what comes next (play_at, a new queue), with the output closed. Set before run().
	void set_stay(bool stay) { stay_ = stay; }
	// What happens at the end of a track and of the queue. One: the track is played again. All: after
	// the last track comes the first. Both without a gap.
	enum class Repeat { Off, All, One };
	void set_repeat(Repeat repeat) { repeat_ = repeat; }
	// The end of a track laid over the beginning of the next (crossfade.h), where the next joins
	// the same stream by itself (not after a jump), both are music of a known length that is not
	// read from a disc in a drive, and, unless asked, they are not of one album. Taken on at the
	// next join.
	void set_crossfade(const CrossfadeSetting& setting) {
		crossfade_seconds_ = std::clamp(setting.seconds, 0.0, kLongestCrossfade);
		crossfade_within_ = setting.within_albums;
	}

	// Thread-safe controls.
	void next() { post({Request::Next, 0}); }
	// Back to the start of the track; within its first three seconds, to the track before it.
	void previous() { post({Request::Previous, 0}); }
	void toggle_pause() { post({Request::TogglePause, 0}); }
	void set_paused(bool paused) { post({Request::Pause, paused ? 1.0 : 0.0}); }
	void seek_by(double seconds) { post({Request::Seek, seconds}); }
	void seek_to(double seconds) { post({Request::SeekTo, seconds}); }
	// Play the entry at this place of the queue, from the given second. A place beyond the queue
	// ends playback (halt() does that).
	void play_at(size_t index, double seconds = 0) { post({Request::Jump, seconds, index}); }
	void halt() { play_at(SIZE_MAX); }
	// Whether a play_at(), play_queue() or halt() has still to be carried out: what the events say
	// until then is of before it was asked.
	bool jump_to_come() const { return jumps_to_come_ > 0; }
	// Where playback has gone, and is asked to go, beyond what is heard now.
	struct Ahead {
		// The entry it has gone to and that is not heard yet, with nothing else heard meanwhile (its
		// output may take seconds to open): after "next" or "previous", a jump, or the end of the one
		// before it. 0: none.
		uint64_t opening = 0;
		// It comes by itself behind one that has just ended: "next" is about that one still, and
		// leads to it.
		bool by_itself = false;
		// How many next() are not carried out yet: those asked for since the last play_at(),
		// play_queue() or halt() that is not either; and of them those since the last set_queue()
		// that said what to go on at.
		size_t nexts = 0, nexts_since_named = 0;
	};
	Ahead ahead() const;
	// Stop when the track being heard has ended, instead of going on to the next. It holds for
	// one stop and is off again afterwards. Whatever was already decoded of the next track is
	// dropped, so not a sample of it is heard: if that is the case when this is asked for (in a
	// track's last two seconds), the rest of the track is decoded anew after a short fade.
	void set_stop_after(bool on) { post({Request::StopAfter, on ? 1.0 : 0.0}); }
	// A new queue in place of the one that plays. The music goes on undisturbed if the entry being
	// heard is still in it (found by its number) and what was already decoded behind it still
	// follows it; if only the first holds, it goes on from where it is after a short fade. If the
	// entry is gone, playback continues with the entry at `if_gone`, or ends if that is beyond the queue.
	void set_queue(std::vector<QueueEntry> queue, size_t if_gone = SIZE_MAX);
	// A new queue, and on with the entry at `index` of it whatever is being heard now.
	void play_queue(std::vector<QueueEntry> queue, size_t index, double seconds = 0);
	// The volume in dB, 0 or below. 0 is full volume: nothing touches the samples then. Below it the
	// output applies the volume as the samples leave (see volume.h), heard at once. -100 or less is
	// silence. DSD that goes out as DSD has no volume: it is converted to PCM while the volume is
	// down (or, where native DSD was demanded, the volume stays at full and a notice says why).
	void set_volume_db(double db) { post({Request::Volume, db}); }
	void change_volume_db(double step) { post({Request::VolumeStep, step}); }
	double volume_db() const { return volume_db_.load(); }
	void stop() {
		stop_ = true;
		leaving_ = true;
	}

private:
	struct Request {
		// Level: another way of levelling. Settings: another setting of what is done to the sound.
		enum What { Next, Previous, TogglePause, Pause, Seek, SeekTo, Jump, Queue, Volume, VolumeStep, StopAfter, Level, Settings } what;
		double seconds;
		size_t index = 0;                      // of Jump; of Queue 1: it names a place to go on at, 2: and goes there
	};
	void post(Request r);
	std::vector<Request> take_requests();
	void going_to(uint64_t id, bool by_itself = false);
	// Something was asked that moves playback elsewhere or stops it (what an opening that takes
	// long gives up for).
	bool moving_asked();
	bool requests_waiting();               // anything asked and not yet taken

	std::unique_ptr<Output> out_;
	PlayerEvents events_;
	DsdMode dsd_mode_ = DsdMode::Auto;
	std::atomic<StreamMode> stream_mode_{StreamMode::Auto};
	ResampleMode resample_mode_ = ResampleMode::Auto;
	DownmixMode downmix_mode_ = DownmixMode::Auto;
	int output_bits_ = 0;
	std::atomic<bool> stop_{false};
	std::atomic<int> jumps_to_come_{0};
	// The player is to end, to stop or to go to another entry: what an output that is being opened
	// (which may wait long for something that does not answer) is given up for. Narrower than
	// moving_asked(): a change of the queue must not begin a slow opening anew.
	std::atomic<bool> leaving_{false};
	std::atomic<double> volume_db_{0.0};
	std::atomic<bool> stay_{false};
	std::atomic<Repeat> repeat_{Repeat::Off};
	std::atomic<double> crossfade_seconds_{0.0};
	std::atomic<bool> crossfade_within_{false};
	std::atomic<LevelMode> level_mode_{LevelMode::Off};
	std::atomic<double> level_target_{-18.0};
	std::atomic<bool> level_dsd_{false};
	std::atomic<uint32_t> to_dsd_rate_{0};
	std::atomic<bool> dsd_stays_{false};
	std::atomic<unsigned> to_dsd_order_{0};
	std::atomic<ResampleFilter> filter_{ResampleFilter::Sharp};
	std::atomic<bool> upsampling_{false};
	UpsampleTo upsample_to_;          // under mutex_
	// Those four as one number: what a stream of PCM was opened under.
	uint64_t conversion_key() const {
		return ((uint64_t)to_dsd_rate_.load() << 16) | ((uint64_t)to_dsd_order_.load() << 8) | ((uint64_t)filter_.load() << 1) | (upsampling_.load() ? 1 : 0);
	}
	mutable std::mutex mutex_;
	std::vector<Request> requests_;
	std::vector<Request> under_way_;           // those taken and not carried out yet, the first being so now
	uint64_t opening_ = 0;                     // see Ahead
	bool by_itself_ = false;
	// What is switched on to change the sound; never null. Under mutex_; replaced as a whole.
	std::shared_ptr<const Processing> processing_ = std::make_shared<Processing>();
	template <typename Change> void change_processing(Change change);
	// What set_queue() and play_queue() brought, one for each Queue request and in the order they
	// came, until the loop takes them. (One shared slot, "the last change is the queue", carried a
	// later queue out before a stop asked for between the two: "play this, stop, play that" within
	// one look of the loop played nothing.)
	struct QueueChange {
		std::vector<QueueEntry> queue;
		size_t if_gone = SIZE_MAX;
		bool jumps = false;                    // play_queue(): go to if_gone in any case
		double seconds = 0;
	};
	std::deque<QueueChange> queue_changes_;
};

}  // namespace arietta
