// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/player.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <deque>
#include <optional>
#include <thread>
#include <utility>

#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/cd_toc.h"
#include "engine/device_caps.h"
#include "engine/net.h"
#include "engine/processor.h"
#include "engine/radio.h"
#include "engine/recoveries.h"
#include "engine/runs_on.h"

namespace arietta {

namespace {
double source_bytes_per_second(const AudioFormat& f) {
	return f.kind == SampleKind::DSD ? f.rate / 8.0 * f.channels : (double)f.rate * (double)f.frame_bytes();
}

// How many of these samples a device that takes whole numbers cuts off at full scale.
uint64_t above_full_scale(const uint8_t* data, size_t bytes, const AudioFormat& f) {
	if (f.kind != SampleKind::PCM || !floating_pcm(f.pcm)) return 0;
	uint64_t over = 0;
	const auto look = [&](auto v) {
		for (size_t at = 0; at + sizeof v <= bytes; at += sizeof v) {
			std::memcpy(&v, data + at, sizeof v);
			over += v > 1 || v < -1;
		}
	};
	if (f.pcm == PcmFormat::F64) look(0.0);
	else look(0.0f);
	return over;
}
}  // namespace

Player::Player(std::unique_ptr<Output> output) : out_(std::move(output)) {}

void Player::post(Asked asked) {
	std::lock_guard lock(mutex_);
	// Settled with the facts of this moment (standing.h), and what it leads to is what the player will do.
	const auto [now, queue] = asked_so_far();
	asked = as_asked(now, std::move(asked), repeat_.load());
	if (leaves(now, asked, led(now, asked, *queue))) leaving_ = true;
	requests_.push_back(std::move(asked));
	out_->asked(true);
}

bool Player::requests_waiting() {
	std::lock_guard lock(mutex_);
	return !requests_.empty();
}

bool Player::at_rest() const {
	std::lock_guard lock(mutex_);
	return requests_.empty() && !carrying_out_;
}

std::pair<Standing, const std::vector<QueueEntry>*> Player::asked_so_far() const {
	std::pair<Standing, const std::vector<QueueEntry>*> so_far{stand_, &queue_};
	const auto step = [&](const Asked& r) {
		so_far.first = led(so_far.first, r, *so_far.second);
		if (r.queue) so_far.second = r.queue.get();
	};
	for (const Asked& r : under_way_) step(r);
	for (const Asked& r : requests_) step(r);
	return so_far;
}

Standing Player::standing() const {
	std::lock_guard lock(mutex_);
	return asked_so_far().first;
}

bool Player::moving_asked() {
	if (stop_) return true;
	std::lock_guard lock(mutex_);
	return leaving_ || std::any_of(requests_.begin(), requests_.end(), [](const Asked& r) {
		return r.what != Asked::Volume && r.what != Asked::Level && r.what != Asked::Settings && r.what != Asked::StopAfter && r.what != Asked::Repeats;
	});
}

std::vector<Asked> Player::take_requests() {
	std::lock_guard lock(mutex_);
	std::vector<Asked> taken;
	taken.swap(requests_);
	out_->asked(false);
	under_way_.assign(taken.begin(), taken.end());
	carrying_out_ = !taken.empty();
	leaving_ = false;
	if (stop_) leaving_ = true;                    // (asked for by any thread, without the lock)
	return taken;
}

void Player::set_queue(std::vector<QueueEntry> queue, size_t if_gone) {
	post({.what = Asked::Edit, .index = if_gone, .queue = std::make_shared<std::vector<QueueEntry>>(std::move(queue))});
}

void Player::wait_at(std::vector<QueueEntry> queue, size_t index, double seconds, bool stop_after) {
	post({.what = Asked::Wait, .value = seconds, .index = index, .on = stop_after, .queue = std::make_shared<std::vector<QueueEntry>>(std::move(queue))});
}

void Player::play_queue(std::vector<QueueEntry> queue, size_t index, double seconds) {
	post({.what = Asked::Play, .value = seconds, .index = index, .queue = std::make_shared<std::vector<QueueEntry>>(std::move(queue))});
}

void Player::set_level(LevelMode mode, double target_lufs, bool also_dsd) {
	level_mode_ = mode;
	level_target_ = target_lufs;
	level_dsd_ = also_dsd;
	post({Asked::Level});
}

// Another set of what changes the sound: what plays is opened anew at the place it is at, if it
// is made otherwise with it (Asked::Settings).
template <typename Change>
void Player::change_processing(Change change) {
	{
		std::lock_guard lock(mutex_);
		auto next = std::make_shared<Processing>(*processing_);
		change(*next);
		processing_ = std::move(next);
	}
	post({Asked::Settings});
}

void Player::set_equaliser(std::shared_ptr<const EqProfile> profile) {
	change_processing([&](Processing& p) { p.equaliser = profile && !profile->empty() ? std::move(profile) : nullptr; });
}

void Player::set_correction(std::shared_ptr<const Correction> correction) {
	change_processing([&](Processing& p) { p.correction = correction && !correction->empty() ? std::move(correction) : nullptr; });
}

void Player::set_crossfeed(const CrossfeedSetting& setting) {
	change_processing([&](Processing& p) { p.crossfeed = setting.on() ? setting : CrossfeedSetting{}; });
}

void Player::set_deemphasis(bool on) {
	change_processing([&](Processing& p) { p.deemphasis = on; });
}

void Player::set_speed(const SpeedSetting& setting, bool talk) {
	change_processing([&](Processing& p) { (talk ? p.talk_speed : p.speed) = setting.on() ? setting.held() : SpeedSetting{}; });
}

void Player::set_dsd_to_pcm(const DsdConversion& choice) {
	change_processing([&](Processing& p) { p.dsd_to_pcm = choice; });
}

void Player::set_downmix_levels(const MixLevels& levels) {
	change_processing([&](Processing& p) { p.downmix = levels; });
}

void Player::set_dsd_output(uint32_t dsd_rate, unsigned order) {
	to_dsd_rate_ = dsd_rate;
	to_dsd_order_ = order;
	post({Asked::Settings});
}

void Player::set_dsd_stays(bool on) {
	dsd_stays_ = on;
	post({Asked::Settings});
}

void Player::set_resample_filter(ResampleFilter filter) {
	filter_ = filter;
	post({Asked::Settings});
}

void Player::set_upsampling(bool on) {
	upsampling_ = on;
	post({Asked::Settings});
}

void Player::set_upsample_to(const UpsampleTo& to) {
	{
		std::lock_guard lock(mutex_);
		upsample_to_ = to;
	}
	post({Asked::Settings});
}

void Player::set_stream_mode(StreamMode mode) {
	if (stream_mode_.exchange(mode) != mode) post({Asked::Settings});
}

void Player::run(const std::vector<TrackRef>& tracks) {
	std::vector<QueueEntry> entries;
	for (const TrackRef& t : tracks) entries.push_back({t, entries.size() + 1});
	run(std::move(entries), 0, 0);
}

void Player::run(std::vector<QueueEntry> entries, size_t start_index, double start_seconds) {
	// The queue and the place in it are this thread's to write, and others look at them (standing()).
	const std::vector<QueueEntry>& queue = queue_;
	const auto stands = [&](const auto& change) {
		std::lock_guard lock(mutex_);
		change(stand_);
	};
	{
		std::lock_guard lock(mutex_);
		queue_ = std::move(entries);
		stand_ = goes_on_at(stand_, queue_, start_index, start_seconds);
	}
	using clock = std::chrono::steady_clock;
	std::vector<uint8_t> buf(64 * 1024), converted;

	// What is being decoded.
	size_t di = start_index;          // the track being decoded, or the next one to open
	double start_at = start_seconds;  // where in that track to start, in seconds
	bool idle = false;                // a player that stays: nothing plays, and nothing will until it is told what
	size_t failed_in_a_row = 0;       // tracks that could not be opened, or gave nothing, one after the other
	// The output would not take the entry being opened (a device busy or gone, a receiver that says no):
	// playing stops there, and "play" tries it again. Every track would meet the same answer, and
	// running through the queue said so once a track, in a moment (an AirPlay receiver that
	// refused, 2026-12-10). A track the output takes and its own file does not is passed over.
	bool output_refused = false;
	// It stopped at an entry (that, an output that failed, the end of a track to be stopped after), to
	// be said (on_stopped_after) once it is at rest.
	bool stopped_here = false;
	std::unique_ptr<Source> src;
	// The track of a disc in a drive that was decoded last, kept until the next entry is open: the
	// drive's reader lives as long as a track of its disc is held (cd_drive.cpp), and with it what
	// it has read ahead. Let go of any earlier, the drive was opened anew for every track and jump.
	std::unique_ptr<Source> last_of_disc;
	// The same source going on with another kind of audio (Source::go_on), or behind a stream that
	// could hold no more (Output::full), to be taken up in a stream of its own as entry
	// `continued_id` from `continued_from` seconds; and where the part of the track that is being
	// decoded began at a change of its kind (below 0: it did not).
	std::unique_ptr<Source> continued;
	uint64_t continued_id = 0;
	double continued_from = 0, continued_part = -1, part_from = -1;
	NowPlaying decoding;
	size_t chunk = buf.size();        // bytes to read per round

	// The output stream in use.
	std::unique_ptr<Processor> proc;  // changes the samples between decoder and output, if anything does
	AudioFormat stream_in;            // the source format this stream takes (what goes into `proc`)
	bool stream_ended = false;        // finish() was called and nothing has been written since
	bool stream_has_audio = false;    // audio went into the stream (or its stages) since it was opened or emptied
	bool stream_dsd_levelled = false; // its DSD was made into PCM at 0 dB, for a track that is levelled
	bool stream_levelled = false;     // the stream has the stage that plays each track at a level set for it
	bool stream_lossy = false;        // what it is opened for comes from a lossy decoder: the level's stage is there for its peaks too
	bool stream_rate_changed = false; // Arietta changes the stream's rate (and so leaves room for its tracks' peaks: with_room_for_peaks)
	bool stream_deemphasised = false; // the stream has the stage that undoes pre-emphasis (its tracks were mastered with it)
	bool stream_dsd_native = false;   // DSD goes out as DSD (nothing can be done to its level)
	bool stream_dsd_stays = false;    // opened while DSD was to stay DSD (set_dsd_stays)
	bool stream_dsd_refused = false;  // PCM only because the output would not have DSD then
	// The volume of DSD made anew (set_dsd_stays), which the stage before the modulator reads as it
	// plays; null where the stream has none.
	std::shared_ptr<std::atomic<double>> remade_gain;
	bool stream_coded = false;        // a coded stream goes out as the file has it, for a receiver to decode (nothing can be done to it)
	bool stream_talk = false;         // its tracks are talk (is_talk), which has a speed of its own
	SpeedSetting stream_speed;        // the speed and pitch its stage plays at (off: no such stage)
	std::string said_of_streams;      // the last notice about a coded stream that had to be decoded here (said once, not per track)
	std::string said_of_core;         // the same for the core of DTS-HD handed over instead of the whole
	std::shared_ptr<const Processing> stream_processing;   // what was switched on when the stream was opened (PCM streams)
	uint64_t stream_conversion = 0;   // "everything as DSD", the filter and upsampling as they were set when the stream was opened (conversion_key)
	UpsampleTo stream_upsample_to;    // and the rate upsampling went to
	StreamMode stream_streams = StreamMode::Auto;   // Dolby and DTS to a receiver or not, as it was set when the stream was opened
	// Which of the settings that may change while it plays the stream uses: another value of one
	// it does not use is taken on without opening it anew (made_otherwise).
	struct Uses {
		bool dsd_to_pcm = false;      // DSD is converted to PCM here, with the listener's filter and level
		bool downmix = false;         // channels are mixed down here, at the listener's levels
		bool rate_filter = false;     // a resampler, or the modulator of "everything as DSD", with the listener's filter
		bool emphasised = false;      // a track mastered with pre-emphasis went into it
		bool coded = false;           // a track of Dolby or DTS went into it (handed over, or decoded here)
		bool station = false;         // it is a station's, heard as it comes (never at another speed)
		AudioFormat audio;            // the audio as the listener's stages get it (after any mixing down)
	} stream_uses;
	bool opening_next = false;        // a track waits for the stream before it to play out, opened with the settings of that moment
	bool soft_start = false;          // the audio that comes next starts in mid-music (after a seek): let it come up softly
	// The crossfade (crossfade.h): the end of the track being decoded held back, or the beginning
	// of the next laid over it. `fade_from` to `fade_to`: where the fade lies in the stream that is
	// open (for the path line while it is heard); below 0, none.
	Crossfader fader;
	std::vector<uint8_t> faded;
	int64_t fade_from = -1, fade_to = -1;
	double fade_seconds = 0;
	uint64_t fade_into = 0;           // the entry it fades into
	std::string held_album;           // the album of the track whose end is held
	double fade_wanted = 0;           // how long the fade is to be, in seconds as they are heard
	double queued_at_hold = 0;        // seconds the output had queued when the holding began
	int64_t track_bytes = 0;          // what was read of the track being decoded, from `track_offset` on
	double track_offset = 0;

	// What is audible. Tracks that are queued in the output but not heard yet wait in `pending`.
	struct Pending {
		int64_t start_byte;           // output position where the track's audio begins
		double offset;                // position within the track at that point, in seconds
		NowPlaying np;
		bool goes_on = false;         // the entry heard goes on (in a stream of another kind): it is not left
		double speed = 1.0;           // seconds of the track per second of the stream (see speed.h)
		uint64_t stream = 0;          // which stream it is in (stream_number when it was queued)
	};
	std::deque<Pending> pending;
	// Other names for what an entry plays, from a place in the output on (a station said what
	// song it sends): said when that place is heard.
	struct Retitle {
		int64_t start_byte;
		uint64_t id;
		TrackInfo info;
	};
	std::deque<Retitle> retitles;
	NowPlaying current;
	int64_t current_start = 0;
	double current_offset = 0;
	double current_speed = 1.0;
	uint64_t current_stream = 0, stream_number = 0;   // the stream of what is heard, and of what is queued now
	double stream_left_at = 0;        // where what is heard had got to when its stream was closed
	bool current_goes_on = false;     // its stream was closed because it changes its kind of audio: it goes on in the next
	bool have_current = false;
	// What was heard, while its place is opened anew (a jump in it, another setting, an output that
	// failed): it is not left yet, and is if something else comes instead.
	struct Interrupted {
		NowPlaying np;
		double at;
		bool ended;
	};
	std::optional<Interrupted> interrupted;
	bool told_to_pause = false;       // what the output that is open was last told
	auto last_progress = clock::now();

	const auto error = [&](const std::string& what) {
		if (events_.on_error) events_.on_error(what);
	};
	// The way of a track's samples to the device: what is done to them here, stage by stage, and
	// what the output says happens from there. Written into `np`; true if anything is new.
	const auto describe_path = [&](NowPlaying& np) -> bool {
		std::vector<Fact> said;
		std::vector<std::string> stages, kinds;
		if (np.converted_from_dsd && np.source_format.kind == SampleKind::PCM) {
			said.push_back(fact(Phrase::DsdByFfmpeg));
			kinds.push_back("");
		}
		if (proc) proc->describe(said, kinds);
		if (fade_to > 0 && np.id == fade_into) {
			const int64_t at = (int64_t)out_->played_bytes();
			if (at >= fade_from && at < fade_to) {
				said.push_back(fact(Phrase::Crossfaded, {fade_seconds}));
				kinds.push_back("crossfade");
			}
		}
		// The level a track is played at is this track's own matter: the stage leaves its place
		// in the list, and the words for this track go there.
		bool placed = false;
		for (size_t i = 0; i < said.size();) {
			if (said[i].words != kLevelStage) {
				++i;
			} else if (np.level.empty()) {
				said.erase(said.begin() + (ptrdiff_t)i);
				kinds.erase(kinds.begin() + (ptrdiff_t)i);
			} else {
				said[i++] = np.level_said;
				placed = true;
			}
		}
		if (!placed && !np.level.empty()) {
			said.push_back(np.level_said);
			kinds.push_back("level");
		}
		for (const Fact& stage : said) stages.push_back(stage.words);
		const OutputPath path = out_->path();
		// Channels only put in their places (stereo on the first two outputs of four, one channel on
		// both) copy every sample as it is: the device still gets the file's own samples.
		const unsigned made = (unsigned)std::count_if(kinds.begin(), kinds.end(), [](const std::string& k) { return k != "arrange"; });
		const bool samples_of_its_own = np.source_format.kind == SampleKind::PCM && np.source_format.pcm != PcmFormat::F32 && !stream_lossy;
		SentAway sent = path.sent;
		sent.untouched = made == 0 && samples_of_its_own && !path.text_untouched.empty();
		std::string device = sent.untouched ? path.text_untouched : path.text;
		std::string text;
		for (const std::string& stage : stages) text += stage + "; ";
		if (!np.not_levelled.empty()) text += "not levelled (" + np.not_levelled + "); ";
		text += device;
		const bool exact = path.exact && made == 0;
		const bool shaped = path.shaped || (proc && proc->shapes());
		const uint32_t sent_rate = proc ? proc->output_format().rate : stream_in.rate;
		const bool same_clock = np.stream_rate == sent_rate && np.system_rate == path.system_rate && np.system_resampled == path.resampled;
		np.stream_rate = sent_rate;
		np.system_rate = path.system_rate;
		np.system_resampled = path.resampled;
		if (same_clock && text == np.output_path && said == np.stages_said && path.way == np.way && exact == np.exact && shaped == np.shaped && path.own_gain == np.own_gain && path.system_gain == np.system_gain &&
		    path.device == np.device && made + path.changes == np.changes && path.verified == np.checked && sent == np.sent) return false;
		np.shaped = shaped;
		np.own_gain = path.own_gain;
		np.system_gain = path.system_gain;
		np.output_path = std::move(text);
		np.stages = std::move(stages);
		np.stages_said = std::move(said);
		np.way = path.way;
		np.stage_kinds = std::move(kinds);
		np.device_path = std::move(device);
		np.sent = std::move(sent);
		np.device = path.device;
		np.exact = exact;
		np.changes = made + path.changes;
		np.checked = path.verified;
		return true;
	};
	// True if a track became audible.
	// The stream of what is heard is over: it played out, and the next entry needs one of its own,
	// which may take seconds to open. What the output counts from then on is of that other stream.
	const auto stream_over = [&] { return have_current && current_stream != stream_number; };
	// And what was heard in it has ended with it.
	// (Not where the stream was closed under it to be opened anew.)
	bool cut_short = false;
	const auto heard_out = [&] { return stream_over() && !current_goes_on && !cut_short; };
	const auto not_taken_up = [&] {
		if (interrupted && events_.on_left) events_.on_left(interrupted->np, interrupted->at, interrupted->ended);
		interrupted.reset();
	};
	const auto announce_due = [&]() -> bool {
		bool announced = false;
		while (!pending.empty() && (int64_t)out_->played_bytes() >= pending.front().start_byte) {
			// What was being heard has played to the point where the next entry begins (unless it
			// is the same going on).
			const bool goes_on = pending.front().goes_on && have_current && current.id == pending.front().np.id;
			if (have_current && events_.on_left && !goes_on) {
				// Where the next entry begins; or, if it begins in another stream, where the stream
				// of this one ended (the byte counts of two streams have nothing to do with each other).
				const double bps = out_->bytes_per_second();
				// (One that gave not a sample, asked for at its very end or cut off behind its header, was not heard to its end.)
				const bool heard_any = pending.front().stream != current_stream || pending.front().start_byte > current_start;
				events_.on_left(current, pending.front().stream != current_stream ? stream_left_at
				                         : current_offset + (bps > 0 ? (double)(pending.front().start_byte - current_start) / bps * current_speed : 0.0), heard_any);
			}
			if (interrupted && interrupted->np.id == pending.front().np.id) interrupted.reset();
			not_taken_up();
			current = std::move(pending.front().np);
			current_start = pending.front().start_byte;
			current_offset = pending.front().offset;
			current.from = current_offset;
			current_speed = pending.front().speed;
			current_stream = pending.front().stream;
			current_goes_on = false;
			pending.pop_front();
			have_current = true;
			stands([&](Standing& s) {
				s = goes_on_at(s, queue, current.index, current_offset);
				s.length = current.duration;
			});
			describe_path(current);
			if (events_.on_track) events_.on_track(current);
			out_->now_heard({current.info.title, current.info.artist, current.info.album, current.from, current.duration});
			announced = true;
		}
		while (!retitles.empty() && (int64_t)out_->played_bytes() >= retitles.front().start_byte) {
			if (have_current && current.id == retitles.front().id) {
				current.info = std::move(retitles.front().info);
				current.retitled = true;
				if (events_.on_track) events_.on_track(current);
				current.retitled = false;
				out_->now_heard({current.info.title, current.info.artist, current.info.album, 0, 0});
			}
			retitles.pop_front();
		}
		return announced;
	};
	// Where the listener is in what they hear.
	const auto audible_position = [&]() -> double {
		if (stream_over()) return stream_left_at;
		if (have_current) {
			const double bps = out_->bytes_per_second();
			return current_offset + (bps > 0 ? (double)((int64_t)out_->played_bytes() - current_start) / bps * current_speed : 0.0);
		}
		return !pending.empty() ? pending.front().offset : start_at;
	};
	// Where playback goes on if it is opened anew as it is (another setting, an output that failed):
	// what is heard, at its place; with that heard out, the entry that comes, where it begins.
	const auto here_index = [&]() -> size_t { return have_current && !stream_over() ? current.index : !pending.empty() ? pending.front().np.index : di; };
	const auto here_position = [&]() -> double {
		if (have_current && !stream_over()) return std::max(0.0, audible_position());
		return !pending.empty() ? pending.front().offset : start_at;
	};
	const auto report_route_change = [&] {
		if (events_.on_notice && out_->take_route_change())
			events_.on_notice("the sound system changed outputs during playback. A brief interruption is possible.");
	};
	// What the output in use has lacked or recovered from since it was opened, as far as said.
	double starved_said = 0;
	uint64_t recovered_said = 0;
	const auto say_interruptions = [&] {
		if (!events_.on_interruption || !out_->is_open()) return;
		const double starved = out_->starved_seconds();
		if (starved > starved_said + 1e-6) {
			events_.on_interruption({Interruption::RanDry, starved - starved_said, 1, {}});
			starved_said = starved;
		}
		const uint64_t recovered = out_->recovered_underruns();
		if (recovered > recovered_said) {
			events_.on_interruption({Interruption::Underruns, 0, recovered - recovered_said, {}});
			recovered_said = recovered;
		}
	};
	// Where in it what is heard has got to, for whoever asks where playback stands.
	const auto note_place = [&] {
		if (!have_current || stream_over() || stand_.entry != current.id) return;
		const double place = std::max(0.0, audible_position());
		stands([&](Standing& s) { s.seconds = place; });
	};
	const auto progress = [&](bool force) {
		if (!have_current) return;
		note_place();
		if (!force && clock::now() - last_progress < std::chrono::milliseconds(250)) return;
		last_progress = clock::now();
		say_interruptions();
		report_route_change();
		// The output learns about its path as it goes (and the path can change): keep the text current.
		if (!stream_over() && describe_path(current)) {
			if (events_.on_output_path) events_.on_output_path(current.output_path);
			if (events_.on_path_parts) events_.on_path_parts(current);
		}
		if (events_.on_progress) events_.on_progress(std::max(0.0, audible_position()), current.duration, stand_.paused);
	};
	// At decoder EOF the filters may still hold the loudest samples. Wait until
	// the stream has been flushed or the next track is about to use the same
	// filters. Never flush between gapless tracks just to read their counters.
	std::optional<std::string> report_for;
	// Samples a lossy file came above full scale with, where no room could be made for them: of the
	// track being decoded, of the one to be reported, and the album they were last said of (once is enough).
	uint64_t over_full = 0, report_over = 0;
	std::string report_album, over_said_of;
	const auto report_track = [&] {
		if (!report_for) return;
		std::string note = proc->report();
		if (note.empty() && report_over > 0 && report_album != over_said_of) {
			note = std::to_string(report_over) + " sample(s) went above full scale in decoding, as loud masters do in lossy files (measured by Arietta, it is played just low enough for them)";
			over_said_of = report_album;
		}
		if (!note.empty() && events_.on_notice) events_.on_notice(*report_for + ": " + note);
		report_for.reset();
	};
	// Done with the track being decoded.
	const auto let_go = [&] {
		if (src && is_cd_path(decoding.ref.path)) last_of_disc = std::move(src);
		src.reset();
	};
	// How often an output that failed was opened again, and how much sound there was in between
	// (recoveries.h): this stream's, as far as it has been counted.
	Recoveries recoveries;
	double played_counted = 0;
	const auto note_played = [&] {
		const double bps = out_->is_open() ? out_->bytes_per_second() : 0;
		if (bps <= 0) return;
		const double played = (double)out_->played_bytes() / bps;
		recoveries.went_on(played - played_counted);
		played_counted = played;
	};
	// Drop everything that is queued and carry on with track `index` at `seconds`; beyond the queue,
	// with nothing. (Where playback stands then is settled already, or stays as it was.)
	const auto jump = [&](size_t index, double seconds) {
		stopped_here = false;
		// Leaving what is being heard, unless this is a move within it. What had ended, with the next
		// one still being opened, was heard to its end whatever is asked then.
		const uint64_t to = index < queue.size() ? queue[index].id : 0;
		if (have_current) interrupted = Interrupted{current, std::max(0.0, audible_position()), heard_out()};
		cut_short = false;
		if (interrupted && interrupted->np.id != to) not_taken_up();
		report_track();
		if (out_->is_open()) {
			note_played();
			out_->discard();
			const double bps = out_->bytes_per_second();
			if (bps > 0) played_counted = (double)out_->played_bytes() / bps;      // (what is thrown away counts as played there)
		}
		if (proc) proc->reset();
		fader.reset();
		fade_from = fade_to = -1;
		pending.clear();
		retitles.clear();
		have_current = false;
		current_goes_on = false;
		let_go();
		continued.reset();
		di = index;
		start_at = seconds;
		stream_ended = false;
		stream_has_audio = false;
		// A track played from its first sample starts as it was recorded; one entered in the middle
		// would start with a step.
		soft_start = seconds > 0;
	};
	// The same place opened anew: what comes comes for the reason it did.
	const auto jump_anew = [&](size_t index, double seconds) {
		jump(index, seconds);
		stands([&](Standing& s) { s.seconds = seconds; });
	};
	// It comes to a stop by itself (the queue's end, a track to be stopped after, an output that says no),
	// and "play" goes on at this entry and place. Not before all that was asked until then is carried
	// out, which was asked of what goes on: false.
	const auto comes_to_wait = [&](uint64_t entry, double seconds, size_t hint) -> bool {
		std::lock_guard lock(mutex_);
		if (!requests_.empty()) return false;
		stand_ = waits_at(stand_, entry, seconds);
		stand_.hint = hint;
		return true;
	};
	// Report missing audio and device recoveries separately when the stream closes.
	const auto close_output = [&] {
		report_track();
		note_played();
		played_counted = 0;
		if (out_->is_open()) {
			// Where what is heard had got to when its stream ended.
			if (have_current && current_stream == stream_number) stream_left_at = std::max(0.0, audible_position());
			++stream_number;
			report_route_change();
			say_interruptions();
			// In words at the end, for a listener that does not hear of each as it happens.
			const double starved = events_.on_interruption ? 0.0 : out_->starved_seconds();
			if (starved > 0 && events_.on_notice) {
				char text[160];
				std::snprintf(text, sizeof text, "the output ran out of audio for %.2f s in total", starved);
				events_.on_notice(text);
			}
			const uint64_t recovered = events_.on_interruption ? 0 : out_->recovered_underruns();
			if (recovered && events_.on_notice)
				events_.on_notice("recovered from " + std::to_string(recovered) + " device underrun" + (recovered == 1 ? "" : "s"));
		}
		fader.reset();
		fade_from = fade_to = -1;
		out_->close();
		starved_said = 0;
		recovered_said = 0;
	};
	// The volume: what is set, and whether the stream that is open carries DSD converted to PCM only
	// because the volume is down (at full volume it can be DSD again).
	bool converted_for_volume = false;
	const auto gain_of = [](double db) { return db <= -100.0 ? 0.0 : std::pow(10.0, db / 20.0); };
	const auto volume_stays_full = [&] {
		if (events_.on_notice) events_.on_notice("native DSD has no volume in the player: the volume stays at full, the DAC's own applies");
		stands([](Standing& s) { s.volume_db = 0; });
		if (events_.on_volume) events_.on_volume(0.0);
		out_->set_gain(1.0);
	};
	// Whether what plays would be made otherwise with the settings as they are now. A setting it
	// does not use (the filter for DSD while PCM plays, the levels of a mix while nothing is mixed,
	// pre-emphasis for music mastered without it, the receiver's streams for plain PCM, the
	// resampling filter where nothing is resampled) is no reason to break into the music: it
	// comes into force with the next stream that uses it.
	// The speed and pitch a track is to be played at: its kind's (music or talk), never another
	// for a station, and none where this build cannot change them.
	const auto wanted_speed = [](const Processing& p, bool talk, bool station) -> SpeedSetting {
		if (station || !speed_available()) return {};
		const SpeedSetting& s = p.speed_for(talk);
		return s.on() ? s : SpeedSetting{};
	};
	// For a stream of PCM: whether `now` would make it otherwise than it was made (also asked when
	// the next track is to go into it).
	const auto pcm_made_otherwise = [&](const Processing& now) -> bool {
		if (!stream_processing) return true;
		const Processing& was = *stream_processing;
		if (was.equaliser != now.equaliser || was.correction != now.correction) return true;
		if ((was.downmix.mono != now.downmix.mono || !(was.crossfeed == now.crossfeed)) && crossfeed_suits(stream_uses.audio)) return true;
		if (!(was.dsd_to_pcm == now.dsd_to_pcm) && stream_uses.dsd_to_pcm) return true;
		// (Also where everything goes out as DSD but for the volume, which then goes before the modulator.)
		if (stream_dsd_stays != dsd_stays_.load() && (stream_uses.dsd_to_pcm || (to_dsd_rate_.load() != 0 && stand_.volume_db < 0.0))) return true;
		if (!(was.downmix == now.downmix) && stream_uses.downmix) return true;
		if (was.deemphasis != now.deemphasis && stream_uses.emphasised) return true;
		if (!(stream_speed == wanted_speed(now, stream_talk, stream_uses.station))) return true;
		// "Everything as DSD" and upsampling are about every stream of PCM; the filter only where
		// the sample rate is changed.
		constexpr uint64_t filter_bits = 0xFEu;
		const uint64_t key = conversion_key();
		if ((key & ~filter_bits) != (stream_conversion & ~filter_bits)) return true;
		if ((key & filter_bits) != (stream_conversion & filter_bits) && stream_uses.rate_filter) return true;
		// The rate upsampling goes to, where it is on.
		if (stream_conversion & 1) {
			std::lock_guard lock(mutex_);
			if (!(upsample_to_ == stream_upsample_to)) return true;
		}
		return false;
	};
	const auto made_otherwise = [&]() -> bool {
		if (!out_->is_open() || opening_next) return true;
		const std::shared_ptr<const Processing> now = [&] {
			std::lock_guard lock(mutex_);
			return processing_;
		}();
		if (stream_mode_.load() != stream_streams && stream_uses.coded) return true;
		if (stream_coded) return now->equaliser || now->correction || now->crossfeed.on() || now->downmix.mono || wanted_speed(*now, stream_talk, false).on();   // it would be decoded here for them
		if (stream_dsd_native) return dsd_mode_ == DsdMode::Auto && !now->at_work_on(stream_in, stream_talk).empty();
		return pcm_made_otherwise(*now);
	};

	const auto tell_pause = [&] {
		if (!out_->is_open() || told_to_pause == stand_.paused) return;
		told_to_pause = stand_.paused;
		out_->set_paused(told_to_pause);
	};
	uint64_t turns = 0;               // how often the listener went elsewhere (leaves() in standing.h)
	// Carries out what the listener asked for. True if playback now continues somewhere else.
	const auto handle_requests = [&]() -> bool {
		bool moved = false;
		// Paused, or set going, at the device's own controls: that holds here as if it had been asked here.
		if (out_->is_open()) {
			std::string words;
			if (const std::optional<bool> there = out_->paused_there(&words); there && stand_.going && *there != stand_.paused) {
				told_to_pause = *there;
				stands([&](Standing& s) { s.paused = told_to_pause; });
				if (!words.empty() && events_.on_notice) events_.on_notice(words);
				progress(true);
			}
		}
		std::vector<Asked> asked = take_requests();
		// What is asked refers to what is heard now: a track that became audible since the last
		// look is the one a "next", a seek or a "stop after this" is about. (Without this, a
		// request in the first moments of a track was carried out on the track before it, at a
		// place beyond its end.) A track of which nothing has gone out yet is not heard: its output
		// is open, and that is all.
		if (!asked.empty() && out_->is_open() && stream_has_audio) announce_due();
		if (!asked.empty()) note_place();
		for (Asked& r : asked) {
			// Where it leads, by the one account of that (standing.h); in one step with the request
			// going from the list, so that whoever asks meanwhile counts it once.
			const Standing was = stand_;
			{
				std::lock_guard lock(mutex_);
				under_way_.pop_front();
				stand_ = led(was, r, queue_);
				if (r.queue) std::swap(queue_, *r.queue);
			}
			if (leaves(was, r, stand_)) ++turns;
			// And the music after it.
			const auto follow = [&] {
				if (!was.going && !stand_.going) return;       // (the queue waits, now at another place)
				jump(stand_.going ? place_in(queue, stand_.entry, stand_.hint) : queue.size(), stand_.seconds);
				moved = true;
			};
			switch (r.what) {
			case Asked::TogglePause:
			case Asked::VolumeStep:
				break;                         // (settled when they were asked: Pause and Volume)
			case Asked::Pause:
				if (stand_.paused == was.paused) break;
				tell_pause();
				progress(true);
				break;
			case Asked::Jump:
			case Asked::Next:
			case Asked::Previous:
			case Asked::Play:
			case Asked::Wait:
				follow();
				break;
			case Asked::Go:
				if (!was.going) follow();
				break;
			case Asked::SeekBy:
			case Asked::SeekTo:
				if (can_seek(was, queue)) follow();
				break;
			case Asked::Edit: {
				// The entries in flight, in order: the one being heard (not one that has ended), those
				// queued behind it, the one being decoded.
				const bool ended = heard_out();
				std::vector<uint64_t> flying;
				if (have_current && !ended) flying.push_back(current.id);
				for (const Pending& p : pending) flying.push_back(p.np.id);
				if (src && (flying.empty() || flying.back() != decoding.id)) flying.push_back(decoding.id);
				// What has ended keeps its place, or is done with if it was taken out.
				if (ended) {
					if (const size_t at_now = place_in(queue, current.id, current.index); at_now < queue.size()) {
						current.index = at_now;
					} else {
						if (events_.on_left) events_.on_left(current, stream_left_at, true);
						have_current = false;
					}
				}
				if (!was.going || !stand_.going || stand_.entry != was.entry) {
					// Another entry comes, or none (or the queue only waits).
					if (was.going && stand_.going && flying.empty() && !have_current) {
						di = place_in(queue, stand_.entry, stand_.hint);     // (nothing was opened yet)
						start_at = stand_.seconds;
						soft_start = false;
					} else {
						follow();
					}
					break;
				}
				const size_t where = place_in(queue, stand_.entry, stand_.hint);
				if (flying.empty()) {
					di = where;
					break;
				}
				bool follows = where + flying.size() <= queue.size();
				for (size_t k = 0; follows && k < flying.size(); ++k) follows = queue[where + k].id == flying[k];
				// One more thing must hold for the music to go on untouched: the place the decoder
				// opens next is the place behind what is in flight.
				const size_t first = have_current && !ended ? current.index : !pending.empty() ? pending.front().np.index : di;
				if (follows && di >= first && di - first <= flying.size()) {
					const size_t shift_from = first;
					if (have_current && !ended) current.index = where + (current.index - shift_from);
					for (Pending& p : pending) p.np.index = where + (p.np.index - shift_from);
					decoding.index = where + (decoding.index - shift_from);
					di = where + (di - shift_from);
				} else {
					jump_anew(where, here_position());
					moved = true;
				}
				break;
			}
			case Asked::StopAfter: {
				if (was.going != stand_.going) {
					// It has ended, and the next one was only being opened: that is where it stops. Or
					// that was taken back in time.
					follow();
					stopped_here = !stand_.going;
					break;
				}
				// What is in flight: the track being heard and those queued behind it (the one
				// being decoded is among them). If that is more than the one being heard, the next
				// track's first samples are on their way already: everything is dropped, and the
				// rest of the track being heard is decoded once more, alone.
				const size_t flying = (have_current ? 1 : 0) + pending.size();
				if (stand_.stop_after && flying > 1) {
					jump_anew(here_index(), here_position());
					moved = true;
				}
				break;
			}
			case Asked::Repeats: {
				// What is in flight: the entry being heard and those queued behind it.
				std::vector<size_t> flying;
				if (have_current && !heard_out()) flying.push_back(current.index);
				for (const Pending& p : pending)
					if (!(p.goes_on && !flying.empty())) flying.push_back(p.np.index);
				if (flying.empty() || stand_.stop_after) break;
				const Repeat now = repeat_.load();
				// One of them that would not have come behind the one before it (the first behind the
				// last, the same again, or another where the same is wanted): what is queued is dropped,
				// and the rest of what is heard is decoded once more, as for "stop after this".
				bool otherwise = false;
				for (size_t i = 0; i + 1 < flying.size(); ++i) {
					const size_t a = flying[i], b = flying[i + 1];
					otherwise = otherwise || (now == Repeat::One ? b != a : now == Repeat::Off ? b <= a : b == a && queue.size() > 1);
				}
				if (otherwise) {
					jump_anew(here_index(), here_position());
					moved = true;
				} else if (!src && !continued) {
					// All of it is decoded: what comes behind it is settled here.
					const size_t last = flying.back();
					if (now == Repeat::One) di = last;
					else if (di <= last) di = last + 1;
					if (now == Repeat::All && di >= queue.size()) di = 0;
				}
				break;
			}
			case Asked::Level:
				// A station that is heard is never levelled (its loudness is not known before it
				// is heard): it plays on, and only what is said of it changes. Opened anew, it
				// would be connected to again: seconds of silence for nothing.
				if (have_current && pending.empty() && stream_uses.station && is_stream_url(current.ref.path)) {
					current.not_levelled_said = decoding.not_levelled_said = level_mode_.load() != LevelMode::Off ? fact(Phrase::LoudnessNotKnown) : Fact();
					current.not_levelled = decoding.not_levelled = current.not_levelled_said.words;
					progress(true);
					break;
				}
				// Another way of levelling: what plays is opened anew at the place it is at.
				if (have_current || !pending.empty() || src) {
					jump_anew(here_index(), here_position());
					moved = true;
				}
				break;
			case Asked::Settings:
				// Another setting: the same, if what plays is made otherwise with it; otherwise the
				// stream goes on as it was made.
				if ((have_current || !pending.empty() || src) && made_otherwise()) {
					jump_anew(here_index(), here_position());
					moved = true;
				}
				break;
			case Asked::Volume: {
				const double db = stand_.volume_db;
				if (db == was.volume_db) break;
				if (events_.on_volume) events_.on_volume(db);
				const auto reopen = [&] {
					const size_t here = here_index();
					const double from = here_position();
					cut_short = have_current && !stream_over();
					close_output();
					jump_anew(here, from);
					moved = true;
				};
				if (remade_gain && out_->is_open()) {
					// DSD made anew: its volume is a stage before the modulator. At full volume again,
					// DSD that was made anew for the volume alone goes out as it is.
					if (db == 0.0 && converted_for_volume) reopen();
					else remade_gain->store(gain_of(db));
				} else if (out_->is_open() && !out_->set_gain(gain_of(db))) {
					if (stream_coded || dsd_mode_ == DsdMode::Auto) {
						reopen();          // DSD is converted to PCM while the volume is down, a coded stream decoded here; both are said
					} else {
						volume_stays_full();
					}
				} else if (db == 0.0 && converted_for_volume && out_->is_open()) {
					reopen();              // full volume again: DSD can go out as DSD
				}
				if (!moved) progress(true);
				break;
			}
			}
		}
		if (!asked.empty()) {
			// (Set going again by going elsewhere, once there is nothing left in the output of what was heard before.)
			if (stand_.going) tell_pause();
			std::lock_guard lock(mutex_);
			carrying_out_ = false;
		}
		return moved;
	};
	// The output will not have the entry it is opened for, or failed in it, and playing stops there:
	// "play" tries it again. What was asked until then goes first. Where that leads elsewhere, what was
	// asked for is tried, whatever became of what was left (false).
	const auto stops_here = [&]() -> bool {
		const uint64_t before = turns;
		do {
			handle_requests();
			if (turns != before || !stand_.going) return false;
		} while (!comes_to_wait(stand_.entry, stand_.seconds, stand_.hint));
		return true;
	};
	// The output failed. If it says that opening it again may work, carry on where the listener is.
	// Three times in a row at most (recoveries.h), but for the forms an output has still to try.
	const auto recover = [&]() -> bool {
		if (!out_->can_retry()) return false;
		const std::string moved = out_->moved();
		note_played();
		if (moved.empty() && !out_->another_form() && !recoveries.again(out_->steady_after())) return false;
		if (events_.on_notice && !(moved.empty() && out_->same_again())) events_.on_notice(moved.empty() ? out_->last_error() + "; carrying on another way" : moved);
		if (moved.empty() && events_.on_interruption) events_.on_interruption({Interruption::CarriedOn, 0, 1, out_->last_error()});
		const size_t at = here_index();
		const double position = here_position();
		cut_short = have_current && !stream_over();
		close_output();
		jump_anew(at, position);
		return true;
	};
	// An output that failed and cannot be carried on another way. A player that stays stops at what
	// was being heard, as at an output that says no at open (`stops_here`: `on_stopped_after` names that
	// entry and the place it was heard at, then `on_idle`), and "play" tries it again there; one that
	// does not stay (the command line) ends. Returns whether the player goes on.
	const auto output_failed = [&]() -> bool {
		const std::string why = out_->last_error();
		// Where it was heard, in a track that has places (a station has none: it goes on live). With what
		// was heard over (it failed before anything of the next entry was heard), the next one waits.
		const bool hears = have_current && !stream_over();
		const double heard = hears ? std::max(0.0, audible_position()) : 0.0;
		if (hears) stands([&](Standing& s) { s.seconds = current.duration > 0 ? std::min(heard, current.duration) : 0.0; });
		error("output failed: " + why);
		if (events_.on_interruption) events_.on_interruption({Interruption::Failed, 0, 1, why});
		if (!stay_.load()) {
			stop_ = true;
			return false;
		}
		const bool stops = stops_here();
		// (What is left by that is left where it was heard. What had ended before, the jump speaks of.)
		if (stops && have_current && !stream_over()) {
			if (events_.on_left) events_.on_left(current, heard, false);
			have_current = false;
		}
		if (stops) jump(queue.size(), 0);
		close_output();
		if (stops) stopped_here = true;
		return true;
	};
	enum class Wait { Done, Moved, More, Stopped };
	// Write what does not come from the track being decoded: the end of a track that was held for a
	// crossfade, the last samples of the stages. It may be seconds, and the output takes it only as
	// it plays (during a pause: nothing), so it goes in pieces of a twentieth of a second, and what
	// the listener asks is carried out between them. Moved: playback goes on elsewhere, and the
	// rest is dropped.
	const auto let_out = [&](const std::vector<uint8_t>& audio) -> Wait {
		const size_t frame = std::max<size_t>(1, out_->format().frame_bytes());
		const size_t piece = std::max<size_t>(1, (size_t)(out_->bytes_per_second() * 0.05) / frame) * frame;
		for (size_t at = 0; at < audio.size();) {
			if (stop_) return Wait::Stopped;
			if (handle_requests()) return Wait::Moved;
			if (out_->failed()) {
				if (recover() || output_failed()) return Wait::Moved;
				return Wait::Stopped;
			}
			if (stand_.paused) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			} else {
				const size_t n = std::min(piece, audio.size() - at);
				if (out_->write(audio.data() + at, n, stop_)) at += n;
				else if (!out_->failed()) stop_ = true;
			}
			announce_due();
			progress(false);
		}
		return Wait::Done;
	};
	// Tell the output that this stream gets no more audio for now, once it has the last of it.
	const auto end_stream = [&]() -> Wait {
		if (stream_ended || !out_->is_open()) return Wait::Done;
		// The end of a track held back for a crossfade that does not come (or the rest of a fade
		// into a track that ended first) goes out as it is.
		if (!fader.idle()) {
			faded.clear();
			fader.release(faded);
			if (const Wait w = let_out(faded); w != Wait::Done) return w;
		}
		if (proc) {
			converted.clear();
			proc->finish(converted);
			report_track();
			if (const Wait w = let_out(converted); w != Wait::Done) return w;
		}
		out_->finish();
		stream_ended = true;
		return Wait::Done;
	};
	// Let the stream play out, still doing what the listener asks.
	// `at_end`: the queue has been decoded to its end; if it is given more meanwhile, back to decoding.
	// `holding`: playback is to stop here though the queue goes on (stop after this track); if
	// that is taken back meanwhile, back to decoding.
	const auto play_out = [&](bool at_end, bool holding = false) -> Wait {
		if (const Wait w = end_stream(); w != Wait::Done) return w;
		for (;;) {
			if (stop_) return Wait::Stopped;
			if (handle_requests()) return Wait::Moved;
			if (at_end && di < queue.size()) return Wait::More;
			if (holding && !stand_.stop_after) return Wait::More;
			announce_due();
			progress(false);
			if (out_->failed()) {
				if (recover() || output_failed()) return Wait::Moved;
				return Wait::Stopped;
			}
			if (out_->finished()) {
				// (One that fails in its last moments says that it has finished: see above.)
				if (out_->failed()) continue;
				// What was asked before the end was seen goes first: "stop after this" taken back
				// while the last samples played, between the look at the requests above and this
				// one, stopped all the same (seen on GitHub's runner, 2026-12-13).
				if (requests_waiting()) continue;
				announce_due();
				progress(true);
				return Wait::Done;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	};
	// Asking the output what it can do, and opening it, may wait long for something that does not
	// answer (an endpoint whose computer is off: three times ten seconds). Once the listener goes to
	// another entry, stops, or the player is to end, nothing more is waited for. That is no refusal:
	// nothing is said of it, and what was asked is carried out at the top of the loop.
	bool given_up = false;
	const auto ask_output = [&] {
		const net::GiveUp unless_wanted(leaving_);
		return out_->capabilities();
	};
	const auto open_output = [&](const AudioFormat& fmt, std::string* why) {
		const net::GiveUp unless_wanted(leaving_);
		if (!leaving_ && out_->open(fmt, why)) return true;
		given_up = leaving_;
		return false;
	};
	// Open a stream for a source format.
	//
	// The rule: change as little as possible, and whatever has to change, change here, with our own
	// stages, and say so. DSD goes out as DSD if the output takes it. Otherwise the stages are
	// planned from what the device can do (device_caps.h): DSD to PCM, a resampler if the device
	// cannot run at the rate, a bit reducer if it takes fewer bits. Then the stream is opened and
	// reality is checked: a sound system that runs at another rate after all (another program is
	// playing) or a device that was opened with fewer bits. If so, the stream is closed again,
	// before any audio was written, and opened with the stages that fit.
	const auto open_stream = [&](const AudioFormat& f, const TrackRef& ref, bool want_level, bool want_deemphasis, bool talk) -> bool {
		std::string why;
		output_refused = false;
		stream_in = f;
		proc.reset();
		stream_uses = {};
		stream_uses.audio = f;
		stream_streams = stream_mode_.load();
		stream_levelled = false;
		stream_rate_changed = false;
		stream_deemphasised = false;
		stream_dsd_native = false;
		stream_dsd_stays = false;
		stream_dsd_refused = false;
		remade_gain.reset();
		stream_coded = false;
		stream_talk = talk;
		stream_speed = {};
		stream_uses.station = is_stream_url(ref.path);
		// A coded stream for a receiver: nothing stands between the file and the output, and the
		// output's own volume is out of it. If the output will not have it after all, the caller
		// decodes the track instead.
		if (f.kind == SampleKind::Coded) {
			stream_processing.reset();
			stream_conversion = 0;
			converted_for_volume = false;
			out_->set_gain(1.0);
			if (!open_output(f, &why)) {
				if (!given_up && events_.on_notice) events_.on_notice("this output does not take the " + std::string(coding_name(f.coding)) + " stream as it is now (" + why + "); decoding it here instead");
				return false;
			}
			stream_coded = true;
			return true;
		}
		const std::shared_ptr<const Processing> wanted = [&] {
			std::lock_guard lock(mutex_);
			return processing_;
		}();
		stream_processing = wanted;
		const UpsampleTo upsample_to = [&] {
			std::lock_guard lock(mutex_);
			return upsample_to_;
		}();
		stream_upsample_to = upsample_to;
		const uint32_t to_dsd = to_dsd_rate_.load();
		const unsigned to_dsd_order = to_dsd_order_.load();
		const ResampleFilter filter = filter_.load();
		const bool upsampling = upsampling_.load();
		stream_conversion = ((uint64_t)to_dsd << 16) | ((uint64_t)to_dsd_order << 8) | ((uint64_t)filter << 1) | (upsampling ? 1 : 0);
		const auto notice = [&](const std::string& text) {
			if (events_.on_notice) events_.on_notice(text);
		};
		if (stream_uses.station && wanted->speed_for(talk).on() && speed_available()) notice(ref.label() + ": a station is heard as it comes, at its own speed and pitch");
		const auto khz = [](uint32_t rate) {
			char text[32];
			std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
			return std::string(text);
		};
		// Where the channels go on this device (see fit_layout): its own order and names, silent
		// channels beside ours, one channel on both loudspeakers. A stage does it if anything has to
		// be moved; a mere change of names (the device calls its surround pair differently) needs none.
		const DeviceCaps caps = ask_output();
		if (leaving_) {
			given_up = true;
			return false;
		}
		const LayoutPlan seats = fit_layout(f, caps);
		// No loudspeakers for some channel: mixed down here if that is wanted and the device names an
		// arrangement to mix to. What comes out of the mix is in that arrangement already.
		const DeviceLayout mix_to = seats.how == LayoutPlan::How::NoFit && downmix_mode_ == DownmixMode::Auto ? downmix_target(f, caps) : DeviceLayout{};
		const bool mixing = mix_to.channels != 0;
		// The audio as it is after any mixing down, and where that goes on the device: as a rule
		// it is in the device's arrangement already; on a device with plain outputs the mix is
		// left and right, which still have to be put on its first two.
		AudioFormat as_mixed = f;
		if (mixing) {
			as_mixed.channels = mix_to.channels;
			as_mixed.layout = mix_to.speakers;
		}
		// One channel heard from both loudspeakers, with a correction made for each of them: it is spread to the two
		// before the filter, which until then was left out.
		AudioFormat as_two = as_mixed;
		as_two.channels = 2;
		as_two.layout = {Channel::FL, Channel::FR};
		LayoutPlan two_seats;
		const bool spreading = as_mixed.channels == 1 && wanted->correction && wanted->correction->filters() == 2 && [&] {
			two_seats = fit_layout(as_two, caps);
			// (Only where the one channel does go to both.)
			return fit_layout(as_mixed, caps).how == LayoutPlan::How::MonoOnBoth && two_seats.how != LayoutPlan::How::NoFit;
		}();
		if (spreading) as_mixed = as_two;
		stream_uses.audio = as_mixed;
		const LayoutPlan mixed_seats = spreading ? two_seats : mixing ? fit_layout(as_mixed, caps) : seats;
		const auto seated = [&](std::unique_ptr<Processor>& chain, AudioFormat fmt) {
			const LayoutPlan& where = mixing || spreading ? mixed_seats : seats;
			if (auto stage = make_arranger(fmt, where)) {
				fmt = stage->output_format();
				chain = make_chain(std::move(chain), std::move(stage));
			} else if (where.how == LayoutPlan::How::Arranged) {
				fmt.layout = where.layout;
			}
			return fmt;
		};
		// What is switched on and would work on this audio (as it is after any mixing down).
		const std::vector<std::string> at_work = wanted->at_work_on(as_mixed, talk);
		if (seats.how == LayoutPlan::How::NoFit)
			notice((caps.channels_why.empty() ? "this output has no loudspeakers for all the channels of this audio (" + layout_name(f.speakers(), f.channels) + ")"
			                                  : caps.channels_why + ", and this audio is " + layout_name(f.speakers(), f.channels)) +
			       (mixing ? "; Arietta mixes it down to " + layout_name(mix_to.speakers, mix_to.channels) + " itself" +
			                 (f.kind == SampleKind::DSD ? ", for which the DSD is converted to PCM" : "")
			               : ""));

		out_->set_gain(gain_of(stand_.volume_db));       // kept by the output for the stream it opens next
		converted_for_volume = false;
		// DSD that is to stay DSD (set_dsd_stays) is made anew at its own rate where it has to become
		// PCM on the way; everything as DSD (set_dsd_output) at the rate asked for.
		const bool stays = dsd_stays_.load() && dsd_mode_ == DsdMode::Auto;
		stream_dsd_stays = stays;
		const uint32_t remake_to = to_dsd != 0 ? to_dsd : f.kind == SampleKind::DSD && stays ? f.rate : 0;
		// Whatever becomes PCM here is to leave as DSD (see set_dsd_output), unless the volume is
		// down and DSD is not to stay DSD (only then can the volume be a stage of its own).
		bool remake = remake_to != 0 && dsd_mode_ != DsdMode::Pcm && (stand_.volume_db >= 0.0 || stays);
		const std::string as_dsd = "DSD" + std::to_string(dsd_multiple(remake_to));
		if (f.kind == SampleKind::DSD && mixing && dsd_mode_ != DsdMode::Native) {
			// Channels can only be mixed as PCM: no attempt at DSD as DSD.
		} else if (f.kind == SampleKind::DSD && dsd_mode_ == DsdMode::Auto && stand_.volume_db < 0.0 && !caps.dsd_volume) {
			// DSD as DSD has no volume. The listener turned it down, so the DSD is converted (and
			// made into DSD again where it is to stay DSD).
			converted_for_volume = true;
			notice(remake ? "the volume is turned down, which DSD as DSD cannot follow: the DSD is converted to PCM for that and made into " + as_dsd + " again"
			              : "the volume is turned down, which DSD as DSD cannot follow: converting DSD to PCM meanwhile");
		} else if (f.kind == SampleKind::DSD && dsd_mode_ == DsdMode::Auto && !at_work.empty()) {
			// Filters work on PCM. The listener switched them on, so the DSD is converted.
			notice(named_with_verb(at_work, "is", "are") +
			       (remake ? " on: the DSD is converted to PCM for that and made into " + as_dsd + " again" : std::string(" on and ") + (at_work.size() > 1 ? "work" : "works") + " on PCM only: converting DSD to PCM meanwhile"));
		} else if (f.kind == SampleKind::DSD && dsd_mode_ == DsdMode::Auto && want_level && level_dsd_.load()) {
			// Levelling was asked for DSD too, and only PCM can be played at another level.
			notice(remake ? "playing DSD as loud as the rest: it is converted to PCM for that and made into " + as_dsd + " again" : "playing DSD as loud as the rest means converting it to PCM, as asked");
		} else if (f.kind == SampleKind::DSD && dsd_mode_ != DsdMode::Pcm) {
			std::unique_ptr<Processor> chain;
			const AudioFormat dsd = seated(chain, f);
			const bool opened = open_output(dsd, &why);
			if (given_up) return false;
			if (opened && stand_.volume_db < 0.0 && dsd_mode_ == DsdMode::Auto && !out_->set_gain(gain_of(stand_.volume_db))) {
				// The output said it lowers DSD itself (its device's own volume) and cannot now.
				out_->close();
				converted_for_volume = true;
				notice(remake ? "the volume is turned down, and the device's own volume cannot follow it now: the DSD is converted to PCM for that and made into " + as_dsd + " again"
				              : "the volume is turned down, and the device's own volume cannot follow it now: converting DSD to PCM meanwhile");
			} else if (opened) {
				proc = std::move(chain);
				stream_dsd_native = true;
				if (!at_work.empty()) notice(named_with_verb(at_work, "does", "do") + " not reach DSD that goes out as DSD");
				if (stand_.volume_db < 0.0 && !out_->set_gain(gain_of(stand_.volume_db))) {
					volume_stays_full();
				}
				return true;
			} else {
				if (dsd_mode_ == DsdMode::Native) {
					error(ref.label() + ": " + why);
					return false;
				}
				// DSD that was to stay DSD at its own rate: the output does not take that, so PCM.
				if (to_dsd == 0) remake = false;
				stream_dsd_refused = true;
				notice("this output does not take native DSD now (" + why + "); converting DSD to PCM instead" + (remake ? ", and that to " + as_dsd : ""));
			}
		}

		const bool may_resample = resample_mode_ != ResampleMode::Off;
		// (DSD that comes this far becomes PCM: that the device takes it as DSD does not count.)
		const auto plan_for = [&](DeviceCaps device) {
			device.dsd_rates.clear();
			return plan_playback(f, device);
		};
		PlaybackPlan plan = plan_for(caps);
		uint32_t rate = may_resample ? plan.rate : 0;                 // the PCM rate to send; 0: as it comes
		unsigned bits = output_bits_ > 0 ? (unsigned)output_bits_ : output_bits_ == 0 ? plan.bits : 0;
		enum class Why { Device, System, Asked } rate_why = Why::Device;
		// An explicit higher rate takes precedence over the fallback for a
		// device that cannot play the source rate. Other upsampling rules
		// apply only where the device would play the track as it came.
		const auto requested_rate = [&](const DeviceCaps& device, uint32_t fallback) -> uint32_t {
			if (!upsampling || !may_resample || f.kind != SampleKind::PCM || (fallback && !upsample_to.exactly_hz)) return 0;
			return upsample_target(f.rate, device.rates, upsample_to);
		};
		if (const uint32_t up = requested_rate(caps, rate)) {
			rate = up;
			rate_why = Why::Asked;
		} else if (upsampling && may_resample && f.kind == SampleKind::PCM && rate == 0 &&
		           upsample_to.exactly_hz > f.rate && !caps.rates.empty()) {
			notice("upsampling to " + khz(upsample_to.exactly_hz) + " was asked for, which this output does not take: " + khz(f.rate) + " goes out as it is");
		}
		AudioFormat before_rate, before_bits;                         // the audio as it is before those stages
		AudioFormat tried;                                            // what the output was last asked to open with
		bool resampling = false, reducing = false;
		std::string correction_left_out;                              // why, if a correction filter is set and not used here

		// The stages every stream of PCM has: DSD to PCM (at `dsd_pcm_rate`, 0 for the converter's
		// usual rate), the mix, the level, and what the listener switched on.
		// `rate_after`: a resampler to `rate` follows these stages, so the level's stage is there for
		// every track (room for its peaks between samples, with_room_for_peaks), and an album in the
		// stream stays one stream whether its tracks need that room or not. The same for lossy files.
		const auto common_stages = [&](AudioFormat& fmt, uint32_t dsd_pcm_rate, bool rate_after) -> bool {
			proc.reset();
			fmt = f;
			correction_left_out.clear();
			if (f.kind == SampleKind::DSD) {
				// The listener's filter and level; a levelled stream is converted at 0 dB, since
				// the leveller decides how loud it is (from numbers measured at 0 dB).
				DsdConversion conversion = wanted->dsd_to_pcm;
				stream_dsd_levelled = want_level;
				if (want_level) conversion.gain_db = 0;
				proc = make_dsd_to_pcm(f, dsd_pcm_rate, conversion);
				if (!proc) {
					why = "this DSD format cannot be converted to PCM";
					return false;
				}
				stream_uses.dsd_to_pcm = true;
				fmt = proc->output_format();
			}
			// Pre-emphasis is undone first: until then the samples are not yet the music.
			stream_deemphasised = false;
			if (want_deemphasis && f.kind == SampleKind::PCM)
				if (auto stage = make_deemphasis(fmt)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					stream_deemphasised = true;
				}
			if (mixing)
				if (auto stage = make_downmixer(fmt, mix_to, wanted->downmix)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					stream_uses.downmix = true;
				}
			// Mix before room correction so each loudspeaker keeps its own filter.
			if (auto stage = wanted->downmix.mono ? make_mono(fmt) : nullptr) {
				fmt = stage->output_format();
				proc = make_chain(std::move(proc), std::move(stage));
			}
			stream_levelled = false;
			if (want_level || stream_lossy || (rate_after && rate != 0 && rate != fmt.rate))
				if (auto stage = make_leveller(fmt)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					stream_levelled = true;
				}
			if (auto stage = make_equaliser(fmt, wanted->equaliser)) {
				fmt = stage->output_format();
				proc = make_chain(std::move(proc), std::move(stage));
			}
			if (spreading && fmt.channels == 1) {
				LayoutPlan both;
				both.how = LayoutPlan::How::MonoOnBoth;
				both.moves = true;
				both.source.fill(-1);
				both.channels = 2;
				both.layout = as_two.layout;
				both.source[0] = both.source[1] = 0;
				if (auto stage = make_arranger(fmt, both)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
				}
			}
			if (auto stage = make_corrector(fmt, wanted->correction)) {
				fmt = stage->output_format();
				proc = make_chain(std::move(proc), std::move(stage));
			} else if (wanted->correction) {
				correction_left_out = wanted->correction->fits(fmt.channels)
				                      ? "the correction filter cannot be brought to " + khz(fmt.rate) + ": this is played without it"
				                      : "the correction filter is made for " + std::to_string(wanted->correction->filters()) + " channels and this audio has " + std::to_string(fmt.channels) +
				                        ": it is played without it";
			}
			if (auto stage = make_crossfeed(fmt, wanted->crossfeed)) {
				fmt = stage->output_format();
				proc = make_chain(std::move(proc), std::move(stage));
			}
			// Another speed or pitch last of what changes the sound, so that the filters before it
			// work on the music as it was recorded; before the resampler, which then works at the
			// rate the stage puts out (its own). Never for a station: what is live is heard as it comes.
			stream_speed = {};
			if (const SpeedSetting want = wanted_speed(*wanted, talk, stream_uses.station); want.on())
				if (auto stage = make_speed(fmt, want)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					stream_speed = want;
				}
			return true;
		};

		// Everything as DSD: the same stages, a modulator behind them, and the output is asked for DSD.
		if (to_dsd != 0 && dsd_mode_ != DsdMode::Pcm && stand_.volume_db < 0.0 && !stays) {
			if (!converted_for_volume) notice("the volume is turned down, which DSD cannot follow: playing PCM meanwhile");
			converted_for_volume = true;
		} else if (remake) {
			AudioFormat fmt;
			if (common_stages(fmt, 0, false)) {
				// DSD made into PCM by Arietta's converter keeps the DSD reference level at half of
				// PCM full scale (at 0 dB), and the modulator puts PCM full scale at that level: made
				// anew, DSD is as loud as it was, so what the conversion left out is brought back
				// before the modulator (in float: nothing is cut there).
				double back = 1.0;
				if (f.kind == SampleKind::DSD) {
					const double used = want_level ? 0.0 : wanted->dsd_to_pcm.gain_db;
					back = used == 0 ? 2.0 : std::abs(used - kDsdReferenceGainDb) < 1e-6 ? 1.0 : 2.0 / std::pow(10.0, used / 20.0);
				}
				// The listener's volume, where it cannot be the output's: there too.
				if (stays) remade_gain = std::make_shared<std::atomic<double>>(gain_of(stand_.volume_db));
				if (stays || back != 1.0) {
					if (auto stage = make_live_gain(fmt, remade_gain ? remade_gain : std::make_shared<std::atomic<double>>(1.0), back)) {
						fmt = stage->output_format();
						proc = make_chain(std::move(proc), std::move(stage));
					}
				}
				if (auto stage = make_pcm_to_dsd(fmt, remake_to, to_dsd_order, filter)) {
					AudioFormat dsd = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					dsd = seated(proc, dsd);
					if (open_output(dsd, &why)) {
						if (!correction_left_out.empty()) notice(correction_left_out);
						stream_uses.rate_filter = true;
						stream_dsd_refused = false;
						return true;
					}
					if (given_up) {
						proc.reset();
						return false;
					}
					stream_dsd_refused = true;
					notice("this output does not take " + as_dsd + " now (" + why + "): playing PCM instead");
				} else {
					notice(khz(fmt.rate) + " PCM cannot be made into " + as_dsd + ": playing PCM instead");
				}
			}
			proc.reset();
			remade_gain.reset();
			stream_levelled = false;
			stream_rate_changed = false;
			stream_deemphasised = false;
			stream_speed = {};
		}

		// Builds the stages for these settings and opens the output with what comes out of them.
		const auto open_with = [&]() -> bool {
			AudioFormat fmt;
			// Straight to a rate the device has if the plan found one and nothing else is asked for.
			if (!common_stages(fmt, f.kind == SampleKind::DSD && may_resample && rate == 0 ? plan.dsd_pcm_rate : 0, true)) return false;
			before_rate = fmt;
			resampling = false;
			if (rate != 0 && rate != fmt.rate)
				if (auto stage = make_resampler(fmt, rate, filter)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					resampling = true;
				}
			before_bits = fmt;
			reducing = false;
			// On direct outputs, apply live gain before reducing floating
			// samples, even when the listener chose a particular bit depth.
			const bool reduce_at_output = floating_pcm(fmt.pcm) && out_->accepts_double_pcm();
			out_->set_float_bits(output_bits_);
			if (reduce_at_output) {
				reducing = bits > 0 && bits <= 24;
			} else if (bits != 0)
				if (auto stage = make_bit_reducer(fmt, bits)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					reducing = true;
				}
			// Keep the low bits until the output knows the device's sample format.
			if (proc && fmt.pcm == PcmFormat::F32 && proc->can_hand_on_doubles() && out_->accepts_double_pcm()) {
				proc->hand_on_doubles();
				fmt = proc->output_format();
			}
			// Last, so that channels that stay silent stay digital silence (no dither in them).
			fmt = seated(proc, fmt);
			tried = fmt;
			return open_output(fmt, &why);
		};

		// The openings tried: with a number of bits asked for (--bits) there may be no other way left
		// to try, and the same one would be refused, and said, again.
		std::vector<std::array<uint32_t, 3>> tried_so_far = {{rate, bits, plan.dsd_pcm_rate}};
		bool opened = open_with();
		// A device that lists a rate and refuses it when it is set (seen on USB interfaces): the
		// output takes it off its list, and the stream is planned again for the rates left, with
		// Arietta's resampler. Each round leaves one rate fewer. The same for a device that has the
		// rate, the bits and the channels, and not together (DeviceCaps::refusals).
		for (int tries = 0; !opened && !given_up && may_resample && f.kind != SampleKind::Coded && tries < 8; ++tries) {
			const DeviceCaps now = ask_output();
			const unsigned least = least_bits(tried, output_bits_ >= 0 && output_bits_ <= 16);
			const bool listed = std::find(now.rates.begin(), now.rates.end(), tried.rate) != now.rates.end();
			const DeviceCaps left = now.for_audio(least, tried.channels);
			if (left.rates.empty() || (listed && !now.refuses(least, tried.channels, tried.rate))) break;
			const PlaybackPlan next = plan_for(left);
			const uint32_t up = requested_rate(left, next.rate);
			const std::array<uint32_t, 3> to_try = {up ? up : next.rate, output_bits_ == 0 ? next.bits : bits, next.dsd_pcm_rate};
			if (std::find(tried_so_far.begin(), tried_so_far.end(), to_try) != tried_so_far.end()) break;
			tried_so_far.push_back(to_try);
			notice(why);
			plan = next;
			rate = to_try[0];
			rate_why = up ? Why::Asked : Why::Device;
			bits = to_try[1];
			opened = open_with();
		}
		if (!opened) {
			proc.reset();
			if (given_up) return false;
			output_refused = true;
			error(ref.label() + ": " + why);
			return false;
		}
		for (int round = 0; round < 2; ++round) {
			const OutputPath path = out_->path();
			uint32_t new_rate = rate;
			unsigned new_bits = bits;
			if (may_resample && path.resampled && path.system_rate != 0) new_rate = path.system_rate == before_rate.rate ? 0 : path.system_rate;
			if (output_bits_ == 0 && path.device_bits != 0 && path.device_bits < significant_bits(before_bits)) new_bits = path.device_bits;
			if (new_rate == rate && new_bits == bits) break;
			if (new_rate != rate) rate_why = Why::System;
			rate = new_rate;
			bits = new_bits;
			out_->close();
			if (!open_with()) {
				proc.reset();
				if (given_up) return false;
				output_refused = true;
				error(ref.label() + ": " + why);
				return false;
			}
		}
		if (!correction_left_out.empty()) notice(correction_left_out);
		stream_uses.rate_filter = resampling;
		stream_rate_changed = resampling;
		const auto now_lists = [&](uint32_t r) {
			const DeviceCaps now = out_->capabilities();
			return std::find(now.rates.begin(), now.rates.end(), r) != now.rates.end();
		};
		if (resampling && rate_why != Why::Asked)
			notice(rate_why == Why::System
			       ? "the sound system runs at " + khz(rate) + " and would resample this " + khz(before_rate.rate) + " audio; Arietta does it instead, with its own filter"
			       : (now_lists(before_rate.rate) ? "this output does not take this audio at " : "this output cannot run at ") + khz(before_rate.rate) +
			         "; Arietta resamples to " + khz(rate) + ", with its own filter");
		if (reducing)
			notice(output_bits_ > 0
			       ? "reducing the audio to " + std::to_string(bits) + " bits with dither, as asked"
			       : "the device takes " + std::to_string(bits) + " bits; Arietta reduces the audio to " + std::to_string(bits) +
			         " bits with dither, instead of letting the sound system round the rest away");
		return true;
	};

	// The album an entry belongs to: the library's, else its folder.
	const auto album_of = [&](size_t i) {
		if (!queue[i].loudness.album.empty()) return queue[i].loudness.album;
		const size_t slash = queue[i].ref.path.rfind('/');
		return "folder " + (slash == std::string::npos ? std::string() : queue[i].ref.path.substr(0, slash));
	};
	TrackRef came_before;                 // the entry whose audio went out last ...
	std::string came_before_album;        // ... and its album, as it is told from others here
	// Which entry comes behind one in the queue as it is; its size: none.
	const auto behind = [&](size_t i) -> size_t {
		const Repeat now = repeat_.load();
		if (now == Repeat::One) return i;
		return i + 1 < queue.size() ? i + 1 : now == Repeat::All ? 0 : queue.size();
	};
	// What an output that hands each track on by itself is told of this one before its audio comes (output.h).
	const auto coming = [&](size_t i, const Source& s, double offset, double speed) -> Output::Coming {
		Output::Coming c;
		c.entry = queue[i].id;
		c.path = queue[i].ref.path;
		const auto named = [&](size_t which, const TrackInfo& says) {
			TrackInfo names = events_.names_of ? events_.names_of(queue[which].id) : TrackInfo{};
			if (names.title.empty()) names.title = !says.title.empty() ? says.title : queue[which].ref.label();
			if (names.artist.empty()) names.artist = says.artist;
			if (names.album.empty()) names.album = says.album;
			return names;
		};
		const TrackInfo names = named(i, s.info());
		c.title = names.title;
		c.artist = names.artist;
		c.album = names.album;
		c.live = is_stream_url(queue[i].ref.path) && s.duration() <= 0;
		if (speed <= 0) speed = 1;
		c.seconds = std::max(0.0, s.duration() - offset) / speed;
		c.from = std::max(0.0, offset) / speed;
		c.guessed = !s.length_known();
		// (With a crossfade the tracks lie over one another: that is one stream, and nobody knows where it ends.)
		const bool fades = crossfade_seconds_.load() > 0;
		const Output::Tracks how = out_->tracks();
		if (how == Output::Tracks::InOneStream || (how == Output::Tracks::ByThemselves && !c.guessed && !fades) || c.live || c.seconds <= 0 || stand_.stop_after) return c;
		const clock::time_point until = clock::now() + std::chrono::milliseconds(1500);
		double seconds = c.seconds;
		std::vector<std::string> titles = {c.title};
		for (size_t from = i, next = behind(i), n = 0;; from = next, next = behind(next), ++n) {
			if (next >= queue.size()) break;
			const bool same_album = album_of(from) == album_of(next);
			if (fades && (crossfade_within_.load() || !same_album)) {
				seconds = -1;
				break;
			}
			if (!same_album && from != next) break;
			const RunsOn on = runs_on(queue[from].ref, queue[next].ref);
			if (!on.runs_on) break;
			// (Round and round, or more of it than there is time to look at now: how far it goes is not known.)
			if (next == i || from == next || n >= 100 || !on.seconds_known || clock::now() > until) {
				seconds = -1;
				break;
			}
			if (!s.format().same_stream_format(on.format)) break;
			// (Nor where one of them is played at another level and the other is left alone: that takes a stream of its own.)
			const auto levelled = [&](size_t which, const TrackInfo& says) {
				return choose_level(level_mode_.load(), queue[which].loudness.any() ? queue[which].loudness : says.loudness, true, level_target_.load()).applies;
			};
			if (!s.lossy() && levelled(i, s.info()) != levelled(next, on.info)) break;
			seconds += on.seconds / speed;
			titles.push_back(named(next, on.info).title);
		}
		if (titles.size() < 2 && seconds >= 0) return c;
		c.run_seconds = seconds;
		c.run_titles = std::move(titles);
		return c;
	};
	// Where in the `bytes` that came out of the stages for the `read` bytes just read the end of
	// the track being decoded begins that is held back for a crossfade into the next (`bytes`:
	// nowhere). Once begun, it goes on to the track's end.
	const auto hold_from = [&](size_t read, size_t bytes) -> size_t {
		if (fader.mixing()) return bytes;
		if (!fader.idle()) return 0;
		double seconds = crossfade_seconds_.load();
		if (seconds <= 0 || !src || !out_->is_open() || stream_coded || stream_dsd_native || stand_.stop_after) return bytes;
		// What is held stays in memory: at most 64 MiB of it (5 s of eight channels at 384 kHz in float).
		seconds = std::min(seconds, 64.0 * 1024 * 1024 / std::max(1.0, out_->bytes_per_second()));
		const AudioFormat sent = proc ? proc->output_format() : stream_in;
		if (!can_crossfade(sent)) return bytes;
		if (decoding.duration <= 0 || decoding.talk || is_cd_path(decoding.ref.path) || is_stream_url(decoding.ref.path)) return bytes;
		size_t next = repeat_.load() == Repeat::One ? di : di + 1;
		if (next >= queue.size()) {
			if (repeat_.load() != Repeat::All || queue.empty()) return bytes;
			next = 0;
		}
		// (Nor does a station or a disc take one, and either may be slow to open.)
		if (is_cd_path(queue[next].ref.path) || is_stream_url(queue[next].ref.path)) return bytes;
		if (!crossfade_within_.load() && album_of(next) == album_of(di)) return bytes;
		const double rate = source_bytes_per_second(src->format());
		const double speed = proc ? 1.0 / proc->time_ratio() : 1.0;
		if (rate <= 0 || speed <= 0) return bytes;
		// Where the fade begins, in the track's own seconds, and what this round read of it.
		const double begins = decoding.duration - seconds * speed;
		const double before = track_offset + (double)(track_bytes - (int64_t)read) / rate, after = track_offset + (double)track_bytes / rate;
		if (after <= begins) return bytes;
		size_t from = 0;
		if (before < begins) {
			const size_t frame = std::max<size_t>(1, sent.frame_bytes());
			from = (size_t)std::llround((begins - before) / (after - before) * (double)(bytes / frame)) * frame;
		}
		if (from >= bytes) return bytes;
		held_album = album_of(di);
		fade_wanted = seconds;
		const double bps = out_->bytes_per_second();
		queued_at_hold = bps > 0 ? (double)((int64_t)out_->written_bytes() - (int64_t)out_->played_bytes()) / bps : 0.0;
		return from;
	};

	// At rest, "stop after this track" is not taken back any more (unless that is asked already).
	const auto rests = [&] {
		std::lock_guard lock(mutex_);
		if (stand_.held_back && requests_.empty()) stand_ = waits_at(stand_, stand_.entry, stand_.seconds);
	};

	while (!stop_) {
		if (idle) {
			// Waiting to be told what to play. Whatever was asked, it is only music again if it
			// leads to a place in the queue.
			const bool went = handle_requests();
			idle = !stand_.going;
			if (idle) rests();
			if (idle && went && events_.on_idle) events_.on_idle();     // (set going and stopped again, or led to the queue's end, in one look)
			if (idle) std::this_thread::sleep_for(std::chrono::milliseconds(30));
			continue;
		}
		if (handle_requests()) continue;

		if (!src) {
			// Asked to stop after the track that is being heard, and that track is decoded to its
			// end: nothing more is opened. Nor where the queue only waits.
			const bool waits = !stand_.going;
			const bool hold = !waits && stand_.stop_after && stream_has_audio && (have_current || !pending.empty()) && !continued;   // (one going on is not at its end)
			if (waits || di >= queue.size() || hold) {
				// Round again, if that is wanted and at least something in the queue can be played.
				if (!waits && !hold && repeat_.load() == Repeat::All && !queue.empty() && di == queue.size() && failed_in_a_row < queue.size()) {
					di = 0;
					continue;
				}
				// Everything is decoded. Let the rest play; the listener can still go back. (Nothing
				// is left to play if the listener skipped past the last track.)
				if (out_->is_open() && stream_has_audio) {
					const Wait w = play_out(!hold || di >= queue.size(), hold);
					if (w == Wait::Moved || w == Wait::More) continue;
				}
				if (!waits && !stop_) {
					// The queue has ended, and waits at its first entry; or it stopped after a track, as
					// asked: what would have come next is where "play" goes on.
					const size_t next = !hold ? queue.size() : di < queue.size() ? di : repeat_.load() == Repeat::All ? 0 : queue.size();
					if (!comes_to_wait(next < queue.size() ? queue[next].id : 0, 0, next)) continue;
					stopped_here = hold;
				}
				if (stopped_here && !stop_) {
					stopped_here = false;
					if (events_.on_stopped_after) events_.on_stopped_after(stand_.entry, stand_.seconds);
				}
				if (stop_ || !stay_.load()) break;
				// A player that stays: close the output and wait for what comes next.
				if (have_current && events_.on_left) events_.on_left(current, current.duration > 0 ? current.duration : std::max(0.0, audible_position()), true);
				close_output();
				not_taken_up();
				pending.clear();
				retitles.clear();
				have_current = false;
				stream_ended = false;
				stream_has_audio = false;
				di = queue.size();
				idle = true;
				rests();
				last_of_disc.reset();              // (the drive is free)
				if (events_.on_idle) events_.on_idle();
				continue;
			}
			// Passed over, if it cannot be opened: what follows it comes then.
			const auto pass_over = [&] {
				if (!have_current || stream_over()) stands([&](Standing& s) { s.after = queue[di].id; });
				++di;
				++failed_in_a_row;
			};
			if ((!have_current || stream_over()) && stand_.entry != queue[di].id)
				stands([&](Standing& s) {
					s.entry = queue[di].id;
					s.seconds = start_at;
					s.length = 0;
					s.hint = di;
				});
			std::unique_ptr<Source> opened;
			// The track going on with another kind of audio is the same source, taken up where it is.
			const bool going_on = continued && continued_id == queue[di].id;
			if (going_on) {
				opened = std::move(continued);
				part_from = continued_part;
			} else {
				continued.reset();
				part_from = -1;
				try {
					// A station may take seconds to answer: what the listener asks meanwhile goes first.
					const OpeningWatch watch([this] { return moving_asked(); });
					opened = open_source(queue[di].ref);
				} catch (const OpeningGivenUp&) {
					continue;                          // the request is carried out at the top of the loop
				} catch (const std::exception& e) {
					error(e.what());
					pass_over();
					start_at = 0;
					continue;
				}
			}
			double offset = 0;
			if (going_on) {
				offset = continued_from;
				soft_start = offset > 0;               // it comes in in mid-music
			} else if (start_at > 0 && opened->seek(start_at)) {
				offset = start_at;
			}
			start_at = 0;
			// Talk (an audiobook, a podcast) has a speed of its own.
			const bool talk = is_talk(queue[di].ref.path, opened->info().genre);
			const std::shared_ptr<const Processing> processing_now = [&] {
				std::lock_guard lock(mutex_);
				return processing_;
			}();
			// Audio coded in a form a receiver decodes itself goes out as the file has it, undecoded,
			// where the output says its receiver takes it and nothing is to be done to the sound
			// here: the receiver then has all the file holds, also what no decoder here makes of it
			// (the objects of an Atmos mix). With the volume down or something switched on, it is
			// decoded here as ever, and that is said once.
			bool handed_over = false, decoded_for_volume = false;
			const bool coded_source = opened->coded_stream().coding != Coding::None;
			if (const CodedStream coded = opened->coded_stream(); !going_on && coded.coding != Coding::None && stream_mode_.load() == StreamMode::Auto) {
				const DeviceCaps caps = ask_output();
				if (leaving_) {
					start_at = offset;
					continue;
				}
				const Coding as = caps.hand_over_as(coded, stream_coded && out_->is_open() ? &stream_in : nullptr);
				if (as != Coding::None) {
					const std::vector<std::string> at_work = processing_now->at_work_on(opened->format(), talk);
					std::string why;
					if (stand_.volume_db < 0.0) why = "the volume is turned down, which a stream handed to the receiver as it is cannot follow";
					else if (!at_work.empty()) why = named_with_verb(at_work, "is", "are") + " on, which a stream handed to the receiver as it is would go past";
					if (why.empty()) {
						try {
							std::unique_ptr<Source> stream = open_bitstream(queue[di].ref, *opened, as);
							if (offset > 0 && !stream->seek(offset)) throw SourceError("no jump");
							opened = std::move(stream);
							handed_over = true;
							said_of_streams.clear();
							if (as != coded.coding) {
								// DTS-HD as the DTS it holds: said once for as long as it goes on so.
								const std::string core = "The receiver is given the DTS core of this DTS-HD track, without what DTS-HD adds to it" + std::string(coded.objects ? " (DTS:X among it)" : "") +
								                         ": it decodes DTS, and not DTS-HD over this output";
								if (core != said_of_core && events_.on_notice) events_.on_notice(core);
								said_of_core = core;
							} else {
								said_of_core.clear();
							}
						} catch (const std::exception&) {
							// Then it is decoded, like any file.
						}
					} else {
						decoded_for_volume = stand_.volume_db < 0.0;
						why += ": the " + std::string(coding_name(coded.coding)) + " stream is decoded here meanwhile" + (coded.objects ? std::string(", without ") + objects_name(coded.coding) : "");
						if (why != said_of_streams && events_.on_notice) events_.on_notice(why);
						said_of_streams = why;
					}
				}
			}
			AudioFormat f = opened->format();
			// The level it is played at, if everything is to be equally loud: from what the queue's
			// maker knows about its loudness, else from the file's tags.
			const bool among_its_album = (di > 0 && album_of(di - 1) == album_of(di)) || (di + 1 < queue.size() && album_of(di + 1) == album_of(di));
			const LoudnessValues known = queue[di].loudness.any() ? queue[di].loudness : opened->info().loudness;   // (a copy: `opened` may be replaced below)
			LevelChoice level = choose_level(level_mode_.load(), known, among_its_album, level_target_.load());
			// A stream stays in use for the next track only if it does to the level what this track
			// needs: a track that is to be left alone is not put through the stage, and DSD that
			// goes out as DSD cannot have one.
			// (A stream whose rate Arietta changes has the stage for every track, and one of lossy files:
			// room for their peaks. Lossless audio never goes on in a stream that has it for no need of its own.)
			const bool lossy = f.kind == SampleKind::PCM && opened->lossy();
			const bool level_fits = stream_coded ? true : stream_dsd_native ? !(level.applies && level_dsd_.load() && dsd_mode_ == DsdMode::Auto) : stream_levelled == (level.applies || lossy || (stream_rate_changed && stream_levelled));
			// DSD made into PCM for a levelled track is converted at 0 dB, for another at the listener's level.
			const bool conversion_fits = f.kind != SampleKind::DSD || stream_coded || stream_dsd_native || !stream_uses.dsd_to_pcm ||
			                             stream_dsd_levelled == level.applies || !stream_processing || stream_processing->dsd_to_pcm.gain_db == 0;
			// And the same for pre-emphasis: a stream undoes it for tracks mastered with it, and only for those.
			const bool deemphasis = processing_now->deemphasis && opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000;
			const bool deemphasis_fits = stream_coded || stream_dsd_native ? !deemphasis : stream_deemphasised == deemphasis;
			// The same for what is switched on to change the sound, "everything as DSD" and the filter:
			// a stream of PCM fits where it would be made as it was made, and DSD that goes out as
			// DSD only where none of it would be at work.
			const bool processing_fits = stream_coded ? true : stream_dsd_native ? !(dsd_mode_ == DsdMode::Auto && !processing_now->at_work_on(f, talk).empty()) : !pcm_made_otherwise(*processing_now);
			// The same for the speed: music and talk have each their own, and a station none.
			const bool speed_fits = stream_coded || stream_dsd_native || stream_speed == wanted_speed(*processing_now, talk, is_stream_url(queue[di].ref.path));
			// What was opened while the track before still had audio to go out, looked at once that is
			// done: whether it is still what comes next, and to go out as was settled then.
			const uint64_t opening = queue[di].id;
			const auto still_next = [&]() -> bool {
				// Asked to stop after the track that played out (one going on in another kind is not at
				// its end): what comes next is held, above.
				if (stand_.stop_after && !going_on) return false;
				// The queue changed meanwhile so that another entry (or none) stands where this one did
				// (play next, a move, a removal): what stands there now is what opens.
				if (di >= queue.size() || queue[di].id != opening) return false;
				// Handed over or decoded: that went by the volume of that moment.
				return !(handed_over && stand_.volume_db < 0.0) && !(decoded_for_volume && stand_.volume_db >= 0.0);
			};
			// (More than 24 bits in 32-bit samples want a way that keeps them, and dither where it does not; fewer want neither.)
			const bool depth_fits = f.kind != SampleKind::PCM || f.pcm != PcmFormat::S32 || (f.bits > 24) == (stream_in.bits > 24);
			bool kept = true;                  // the track goes on in the stream that is open
			if (!out_->is_open() || out_->failed() || !stream_in.same_stream_format(f) || !level_fits || !conversion_fits || !depth_fits || !deemphasis_fits || !processing_fits || !speed_fits ||
			    out_->needs_layout_update() || (stream_dsd_refused && out_->takes_dsd_again())) {
				kept = false;
				if (out_->is_open()) {
					// A different format: what is queued in the old stream plays out first. After a
					// jump nothing is queued, and the listener must not wait for an empty stream to
					// "play out" (during a pause that could take until the pause ends).
					if (stream_has_audio) {
						opening_next = true;
						const Wait w = play_out(false);
						opening_next = false;
						if (w == Wait::Stopped) break;
						if (w == Wait::Moved) continue;   // the listener went elsewhere; forget this track
						if (!still_next()) continue;
					}
					// What was heard has ended with its stream (or goes on in the next, as another kind of
					// audio), and this one is what comes: because it follows in the queue, if it does.
					if (have_current && !stream_over()) {
						current_goes_on = going_on;
						const double left_at = std::max(0.0, audible_position());
						stands([&](Standing& s) {
							s = goes_on_at(s, queue, di, offset);
							s.length = opened->duration();
							if (going_on) return;
							s.ended = current.id;
							s.ended_at = left_at;
							s.ended_length = current.duration;
							s.after = di > 0 && repeat_.load() != Repeat::One ? queue[di - 1].id : 0;
						});
					}
					close_output();
				}
				pending.clear();
				retitles.clear();
				stream_ended = false;
				stream_has_audio = false;
				given_up = false;
				stream_lossy = lossy;
				const double speed_now = f.kind == SampleKind::Coded ? 1.0 : wanted_speed(*processing_now, talk, is_stream_url(queue[di].ref.path)).speed;
				out_->comes_next(0, coming(di, *opened, offset, speed_now));
				bool open = open_stream(f, queue[di].ref, level.applies, deemphasis, talk);
				if (!open && handed_over && !given_up) {
					// The output would not have the stream after all: the track decoded, like any other.
					handed_over = false;
					try {
						opened = open_source(queue[di].ref);
						if (offset > 0 && !opened->seek(offset)) offset = 0;
						f = opened->format();
						stream_lossy = opened->lossy();
						open = open_stream(f, queue[di].ref, level.applies, processing_now->deemphasis && opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000, talk);
					} catch (const std::exception& e) {
						error(e.what());
					}
				}
				if (!open) {
					if (output_refused || given_up) {
						start_at = offset;
						// It stops at this entry and this place, or goes elsewhere.
						if (std::exchange(output_refused, false)) {
							stands([&](Standing& s) { s.seconds = offset; });
							if (stops_here()) {
								jump(queue.size(), 0);
								stopped_here = true;
							}
						}
						continue;
					}
					pass_over();
					continue;
				}
				told_to_pause = false;
				tell_pause();
			}
			// With the volume back at full, a stream decoded for its sake is handed over again (also
			// one that goes on in the stream of a track before it).
			if (decoded_for_volume) converted_for_volume = true;
			// The end of the track before may be held for a crossfade: this one is laid over it where
			// it goes on in the same stream, is long enough for a fade at each end that do not meet, and
			// is no disc, station or talk. Otherwise, and where the track before ended within its own
			// fade-in (it was shorter than it said), what is held goes out first, as it is.
			const AudioFormat sent = proc ? proc->output_format() : stream_in;
			double fade = 0;
			size_t fade_plain = 0;             // bytes the stages still hold that come before the fade
			bool fades = false;
			if (!fader.idle()) {
				const double bps = out_->bytes_per_second();
				const double speed = proc ? 1.0 / proc->time_ratio() : 1.0;
				const size_t in_stages = proc ? proc->held_frames() * sent.frame_bytes() : 0;
				fade = bps > 0 ? std::min((double)(fader.held_bytes() + in_stages) / bps, fade_wanted) : 0.0;
				fades = !fader.mixing() && kept && !going_on && !stream_coded && !stream_dsd_native && can_crossfade(sent) && fade > 0 && crossfade_seconds_.load() > 0 &&
				        (crossfade_within_.load() || album_of(di) != held_album) && opened->duration() / speed > 2 * fade + 0.25 && !talk &&
				        !is_cd_path(queue[di].ref.path) && !is_stream_url(queue[di].ref.path);
				if (!fades) {
					faded.clear();
					fader.release(faded);
					opening_next = true;
					const Wait w = let_out(faded);
					opening_next = false;
					if (w == Wait::Stopped) break;
					if (w == Wait::Moved || !still_next()) continue;
				} else {
					// What the stages hold is the track's end too: with it there may be more than the
					// fade asked for, and that goes out first, as it is.
					const size_t frame = std::max<size_t>(1, sent.frame_bytes());
					const size_t wanted = (size_t)std::llround(fade_wanted * bps / (double)frame) * frame;
					const size_t all = fader.held_bytes() + in_stages, over = all > wanted ? all - wanted : 0;
					const size_t of_held = std::min(over, fader.held_bytes());
					fade_plain = over - of_held;
					if (of_held > 0) {
						faded.clear();
						fader.give_up_front(of_held, frame, faded);
						opening_next = true;
						const Wait w = let_out(faded);
						opening_next = false;
						if (w == Wait::Stopped) break;
						if (w == Wait::Moved || !still_next()) continue;
					}
				}
			}
			// A stream that had been told it gets no more: its stages have given out their last
			// samples and begin anew with this track.
			report_track();
			if (stream_ended && proc) proc->reset();
			// Music that runs on from the track before (a stream with audio in it) glides to the
			// new level; a stream's first track has it from its first sample.
			if (stream_rate_changed || (stream_levelled && opened->lossy())) level = with_room_for_peaks(level, known, among_its_album, !stream_rate_changed);
			if (stream_levelled && proc) proc->set_level(level.linear(), stream_has_audio && !stream_ended);
			// What the stream holds now, for settings changed while it plays (made_otherwise).
			if (opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000) stream_uses.emphasised = true;
			if (coded_source && !stream_uses.coded) {
				stream_uses.coded = true;
				stream_streams = stream_mode_.load();   // what it went in under
			}
			src = std::move(opened);
			last_of_disc.reset();
			if (soft_start && offset > 0) out_->begin_softly();
			soft_start = false;
			decoding = NowPlaying{};
			decoding.index = di;
			decoding.ref = queue[di].ref;
			decoding.info = src->info();
			decoding.codec = src->codec();
			decoding.source_format = f;
			decoding.duration = src->duration();
			decoding.converted_from_dsd = src->converted_from_dsd() || (proc != nullptr && f.kind == SampleKind::DSD && proc->output_format().kind != SampleKind::DSD);
			decoding.id = queue[di].id;
			decoding.talk = talk;
			if (stand_.entry == decoding.id) stands([&](Standing& s) { s.length = decoding.duration; });
			if (stream_levelled && level.applies) {
				decoding.level_db = level.db;
				decoding.level_for_peaks = level.for_peaks;
				decoding.level_said = level.said();
				decoding.level = decoding.level_said.words;
			} else if (level_mode_.load() != LevelMode::Off && !stream_coded) {
				// Said, so that "everything equally loud" does not seem to do nothing (a disc in the
				// drive played with it on looked broken). A disc is not measured: that
				// would mean reading it through a second time while it plays.
				if (!known.any()) decoding.not_levelled_said = fact(is_cd_path(queue[di].ref.path) ? Phrase::NotMeasuredDisc : Phrase::LoudnessNotKnown);
				else if (stream_dsd_native && level.applies) decoding.not_levelled_said = fact(Phrase::DsdAsDsd);
				decoding.not_levelled = decoding.not_levelled_said.words;
			}
			// Where in the stream this track's first sample will be: behind what was written, and
			// behind what the stages still hold of the track before (a long filter holds a lot).
			const int64_t held = proc ? (int64_t)proc->held_frames() * (int64_t)proc->output_format().frame_bytes() : 0;
			int64_t begins = (int64_t)out_->written_bytes() + held;
			if (fades) {
				begins = (int64_t)(out_->written_bytes() + fade_plain);
				fade_from = begins;
				fade_to = begins + (int64_t)fader.begin(sent, (size_t)held - fade_plain, fade_plain);
				fade_seconds = fade;
				fade_into = queue[di].id;
			}
			pending.push_back({begins, offset, decoding, going_on, proc ? 1.0 / proc->time_ratio() : 1.0, stream_number});
			if (kept) {
				Output::Coming c = coming(di, *src, offset, pending.back().speed);
				c.follows_on = fades || going_on || (stream_has_audio && out_->tracks() == Output::Tracks::UnlessTheyRunOn && came_before_album == album_of(di) && runs_on(came_before, queue[di].ref).runs_on);
				out_->comes_next((uint64_t)std::max<int64_t>(begins, 0), c);
			}
			came_before = queue[di].ref;
			came_before_album = album_of(di);
			track_bytes = 0;
			over_full = 0;
			track_offset = offset;
			stream_ended = false;
			// About 50 ms per round, so that requests are picked up quickly at any bit rate.
			const size_t frame = std::max<size_t>(1, f.frame_bytes());
			chunk = std::clamp<size_t>((size_t)(source_bytes_per_second(f) * 0.05), 4096, buf.size());
			chunk -= chunk % frame;
			// Opening the entry and its output may have taken seconds: what was asked meanwhile (another
			// entry, silence) is carried out before anything of it is heard.
			if (!kept && requests_waiting()) continue;
		}

		if (stand_.paused) {
			// Nothing is decoded during a pause. If the listener went to another track or place
			// meanwhile, show it at once: that is where playback will continue. An output that
			// fails meanwhile (a DAC unplugged) is said now, not at "play".
			if (out_->is_open() && out_->failed()) {
				if (recover() || output_failed()) continue;
				break;
			}
			if (announce_due()) progress(true);
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			if (out_->is_open()) recoveries.went_on(0.03);
			continue;
		}

		// The stream can hold no more (output.h): it plays out, and the track goes on from here in a
		// new one. (Not while its end is held back for a crossfade, which would be cut short.)
		if (track_bytes > 0 && fader.idle() && out_->full()) {
			continued = std::move(src);
			continued_id = queue[di].id;
			continued_from = track_offset + (double)track_bytes / source_bytes_per_second(continued->format());
			continued_part = part_from;
			continue;
		}

		size_t n = 0;
		try {
			n = src->read(buf.data(), chunk);
		} catch (const std::exception& e) {
			error(queue[di].ref.label() + ": " + e.what());
			n = 0;
		}
		if (n == 0 && src->waiting()) {
			// Nothing yet, and more to come (a station that is slow to send): round again, so that
			// what the listener asks is carried out meanwhile. The output plays silence and does
			// not move on (it is starved, not ended).
			announce_due();
			progress(false);
			continue;
		}
		if (n == 0) {
			// The track is decoded to its end (it is still playing from the buffer).
			if (src->damaged_frames() > 0)
				error(queue[di].ref.label() + ": " + std::to_string(src->damaged_frames()) +
				      " piece(s) of audio are damaged or missing (skipped or played as silence)");
			if (proc) {
				report_for = queue[di].ref.label();
				report_over = over_full;
				report_album = album_of(di);
			}
			// Another kind of audio from here on: a recording that changes its rate goes on in a
			// stream of the new kind, at the same place; a station that came back with another kind
			// is opened again as it is now. Neither moves the queue on.
			bool again = src->again();
			if (again) {
				const AudioFormat was = src->format();
				double from = 0;
				bool goes_on = false;
				try {
					goes_on = src->go_on(from);
				} catch (const std::exception& e) {
					error(queue[di].ref.label() + ": " + e.what());
					again = false;
				}
				if (goes_on && part_from >= 0 && from - part_from < 1.0) {
					// A part of less than a second between two changes: no recording does that,
					// damaged data does (frames of recovered files that flip between mono and stereo).
					error(queue[di].ref.label() + ": its audio changes its kind again and again (" + was.describe() + ", " + src->format().describe() +
					      "), as damaged data does; it ends here");
					again = false;
				} else if (goes_on) {
					if (events_.on_notice)
						events_.on_notice(queue[di].ref.label() + ": the audio changes from " + was.describe() + " to " + src->format().describe() + " here; it plays on in a stream of that kind");
					continued = std::move(src);
					continued_id = queue[di].id;
					continued_from = continued_part = from;
				} else if (again && events_.on_notice) {
					events_.on_notice(queue[di].ref.label() + ": the station changed its kind of audio; it plays on as it sends it now");
				}
			}
			// One that opens and gives nothing from its beginning (a file cut off behind its header) is one
			// that cannot be played: repeated, it would be tried again without a pause for ever.
			const bool nothing = !again && track_bytes == 0 && track_offset <= 0;
			if (nothing) ++failed_in_a_row;
			let_go();
			if ((repeat_.load() != Repeat::One || nothing) && !again) ++di;      // the same track again, without a gap
			continue;
		}
		stream_has_audio = true;
		failed_in_a_row = 0;
		if (TrackInfo renamed; src->retitled(renamed)) {
			const int64_t held = proc ? (int64_t)proc->held_frames() * (int64_t)proc->output_format().frame_bytes() : 0;
			retitles.push_back({(int64_t)out_->written_bytes() + held, queue[di].id, std::move(renamed)});
		}
		track_bytes += (int64_t)n;
		const uint8_t* data = buf.data();
		size_t bytes = n;
		if (proc) {
			converted.clear();
			proc->process(buf.data(), n, converted);
			data = converted.data();
			bytes = converted.size();
			if (src->lossy()) over_full += above_full_scale(data, bytes, proc->output_format());
		}
		if (bytes > 0 && fader.mixing()) {
			faded.clear();
			fader.mix(data, bytes, faded);
			data = faded.data();
			bytes = faded.size();
		} else if (bytes > 0 && (!fader.idle() || crossfade_seconds_.load() > 0)) {
			if (const size_t from = hold_from(n, bytes); from < bytes) {
				faded.clear();
				faded.insert(faded.end(), data, data + from);    // what comes before the end, as it is
				fader.hold(data + from, bytes - from);
				// A track that goes on beyond the length it said: what is held stays as long as the fade.
				const size_t wanted = (size_t)(fade_wanted * out_->bytes_per_second());
				if (wanted > 0 && fader.held_bytes() > wanted)
					fader.give_up_front(fader.held_bytes() - wanted, (proc ? proc->output_format() : stream_in).frame_bytes(), faded);
				// A source slower than the music (or a long fade) would let the output run dry
				// meanwhile: what it needs is given up from the front, and the fade is that much
				// shorter. (Only where the output keeps audio queued at all.)
				const double bps = out_->bytes_per_second();
				if (bps > 0 && queued_at_hold >= 1.0) {
					const double queued = (double)((int64_t)out_->written_bytes() - (int64_t)out_->played_bytes()) / bps;
					if (queued < 0.5) fader.give_up_front((size_t)((0.75 - queued) * bps), (proc ? proc->output_format() : stream_in).frame_bytes(), faded);
				}
				data = faded.data();
				bytes = faded.size();
			}
		}
		if (bytes > 0 && !out_->write(data, bytes, stop_)) {
			if (out_->failed() && (recover() || output_failed())) continue;
			stop_ = true;
			break;
		}
		announce_due();
		progress(false);
	}
	// The end of the run: what was being heard is left where it is, or has played out.
	not_taken_up();
	if (have_current && events_.on_left) {
		const bool played_out = heard_out() || (!stop_ && out_->is_open() && out_->finished() && !out_->failed());
		events_.on_left(current, played_out && current.duration > 0 ? current.duration : std::max(0.0, audible_position()), played_out);
	}
	close_output();
}

}  // namespace arietta
