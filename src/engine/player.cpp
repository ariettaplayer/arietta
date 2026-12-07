// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <deque>
#include <thread>

#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/cd_toc.h"
#include "engine/device_caps.h"
#include "engine/processor.h"
#include "engine/radio.h"

namespace arietta {

namespace {
double source_bytes_per_second(const AudioFormat& f) {
	return f.kind == SampleKind::DSD ? f.rate / 8.0 * f.channels : (double)f.rate * (double)f.frame_bytes();
}
}  // namespace

Player::Player(std::unique_ptr<Output> output) : out_(std::move(output)) {}

void Player::post(Request r) {
	std::lock_guard lock(mutex_);
	requests_.push_back(r);
}

bool Player::moving_asked() {
	if (stop_) return true;
	std::lock_guard lock(mutex_);
	for (const Request& r : requests_)
		if (r.what != Request::Volume && r.what != Request::VolumeStep && r.what != Request::Level && r.what != Request::Settings && r.what != Request::StopAfter) return true;
	return false;
}

std::vector<Player::Request> Player::take_requests() {
	std::lock_guard lock(mutex_);
	std::vector<Request> taken;
	taken.swap(requests_);
	return taken;
}

void Player::set_queue(std::vector<QueueEntry> queue, size_t if_gone) {
	std::lock_guard lock(mutex_);
	queue_changes_.push_back({std::move(queue), if_gone, false, 0});
	requests_.push_back({Request::Queue, 0});
}

void Player::play_queue(std::vector<QueueEntry> queue, size_t index, double seconds) {
	std::lock_guard lock(mutex_);
	queue_changes_.push_back({std::move(queue), index, true, seconds});
	requests_.push_back({Request::Queue, 0});
}

void Player::set_level(LevelMode mode, double target_lufs, bool also_dsd) {
	level_mode_ = mode;
	level_target_ = target_lufs;
	level_dsd_ = also_dsd;
	post({Request::Level, 0});
}

// Another set of what changes the sound: what plays is opened anew at the place it is at, if it
// is made otherwise with it (Request::Settings).
template <typename Change>
void Player::change_processing(Change change) {
	{
		std::lock_guard lock(mutex_);
		auto next = std::make_shared<Processing>(*processing_);
		change(*next);
		processing_ = std::move(next);
	}
	post({Request::Settings, 0});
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

void Player::set_dsd_to_pcm(const DsdConversion& choice) {
	change_processing([&](Processing& p) { p.dsd_to_pcm = choice; });
}

void Player::set_downmix_levels(const MixLevels& levels) {
	change_processing([&](Processing& p) { p.downmix = levels; });
}

void Player::set_dsd_output(uint32_t dsd_rate, unsigned order) {
	to_dsd_rate_ = dsd_rate;
	to_dsd_order_ = order;
	post({Request::Settings, 0});
}

void Player::set_resample_filter(ResampleFilter filter) {
	filter_ = filter;
	post({Request::Settings, 0});
}

void Player::set_upsampling(bool on) {
	upsampling_ = on;
	post({Request::Settings, 0});
}

void Player::set_stream_mode(StreamMode mode) {
	if (stream_mode_.exchange(mode) != mode) post({Request::Settings, 0});
}

void Player::run(const std::vector<TrackRef>& tracks) {
	std::vector<QueueEntry> entries;
	for (const TrackRef& t : tracks) entries.push_back({t, entries.size() + 1});
	run(std::move(entries), 0, 0);
}

void Player::run(std::vector<QueueEntry> queue, size_t start_index, double start_seconds) {
	using clock = std::chrono::steady_clock;
	std::vector<uint8_t> buf(64 * 1024), converted;

	// What is being decoded.
	size_t di = start_index;          // the track being decoded, or the next one to open
	double start_at = start_seconds;  // where in that track to start, in seconds
	bool idle = false;                // a player that stays: nothing plays, and nothing will until it is told what
	bool halted = false;              // told to stop (a jump to nowhere): the queue's end is its end, though it be repeated
	size_t failed_in_a_row = 0;       // tracks that could not be opened, one after the other
	std::unique_ptr<Source> src;
	NowPlaying decoding;
	size_t chunk = buf.size();        // bytes to read per round

	// The output stream in use.
	std::unique_ptr<Processor> proc;  // changes the samples between decoder and output, if anything does
	AudioFormat stream_in;            // the source format this stream takes (what goes into `proc`)
	bool stream_ended = false;        // finish() was called and nothing has been written since
	bool stream_has_audio = false;    // audio went into the stream (or its stages) since it was opened or emptied
	bool stream_levelled = false;     // the stream has the stage that plays each track at a level set for it
	bool stream_deemphasised = false; // the stream has the stage that undoes pre-emphasis (its tracks were mastered with it)
	bool stream_dsd_native = false;   // DSD goes out as DSD (nothing can be done to its level)
	bool stream_coded = false;        // a coded stream goes out as the file has it, for a receiver to decode (nothing can be done to it)
	std::string said_of_streams;      // the last notice about a coded stream that had to be decoded here (said once, not per track)
	std::string said_of_core;         // the same for the core of DTS-HD handed over instead of the whole
	std::shared_ptr<const Processing> stream_processing;   // what was switched on when the stream was opened (PCM streams)
	uint64_t stream_conversion = 0;   // "everything as DSD", the filter and upsampling as they were set when the stream was opened (conversion_key)
	StreamMode stream_streams = StreamMode::Auto;   // Dolby and DTS to a receiver or not, as it was set when the stream was opened
	// Which of the settings that may change while it plays the stream uses: another value of one
	// it does not use is taken on without opening it anew (made_otherwise).
	struct Uses {
		bool dsd_to_pcm = false;      // DSD is converted to PCM here, with the listener's filter and level
		bool downmix = false;         // channels are mixed down here, at the listener's levels
		bool rate_filter = false;     // a resampler, or the modulator of "everything as DSD", with the listener's filter
		bool emphasised = false;      // a track mastered with pre-emphasis went into it
		bool coded = false;           // a track of Dolby or DTS went into it (handed over, or decoded here)
		AudioFormat audio;            // the audio as the listener's stages get it (after any mixing down)
	} stream_uses;
	bool opening_next = false;        // a track waits for the stream before it to play out, opened with the settings of that moment
	bool soft_start = false;          // the audio that comes next starts in mid-music (after a seek): let it come up softly

	// What is audible. Tracks that are queued in the output but not heard yet wait in `pending`.
	struct Pending {
		int64_t start_byte;           // output position where the track's audio begins
		double offset;                // position within the track at that point, in seconds
		NowPlaying np;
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
	bool have_current = false;
	bool paused = false;
	bool stop_after = false;          // stop when the track being heard has ended (set_stop_after)
	auto last_progress = clock::now();

	const auto error = [&](const std::string& what) {
		if (events_.on_error) events_.on_error(what);
	};
	// The way of a track's samples to the device: what is done to them here, stage by stage, and
	// what the output says happens from there. Written into `np`; true if anything is new.
	const auto describe_path = [&](NowPlaying& np) -> bool {
		std::vector<std::string> stages;
		if (np.converted_from_dsd && np.source_format.kind == SampleKind::PCM) stages.push_back("DSD converted to PCM by FFmpeg");
		if (proc) proc->describe(stages);
		// The level a track is played at is this track's own matter: the stage leaves its place
		// in the list, and the words for this track go there.
		bool placed = false;
		for (auto stage = stages.begin(); stage != stages.end();) {
			if (*stage != kLevelStage) {
				++stage;
			} else if (np.level.empty()) {
				stage = stages.erase(stage);
			} else {
				*stage++ = np.level;
				placed = true;
			}
		}
		if (!placed && !np.level.empty()) stages.push_back(np.level);
		const OutputPath path = out_->path();
		std::string device = path.text;
		std::string text;
		for (const std::string& stage : stages) text += stage + "; ";
		if (!np.not_levelled.empty()) text += "not levelled (" + np.not_levelled + "); ";
		text += device;
		const bool exact = stages.empty() && path.exact;
		if (text == np.output_path && stages == np.stages && exact == np.exact) return false;
		np.output_path = std::move(text);
		np.stages = std::move(stages);
		np.device_path = std::move(device);
		np.exact = exact;
		return true;
	};
	// True if a track became audible.
	const auto announce_due = [&]() -> bool {
		bool announced = false;
		while (!pending.empty() && (int64_t)out_->played_bytes() >= pending.front().start_byte) {
			// What was being heard has played to the point where the next entry begins.
			if (have_current && events_.on_left) {
				const double bps = out_->bytes_per_second();
				events_.on_left(current, current_offset + (bps > 0 ? (double)(pending.front().start_byte - current_start) / bps : 0.0), true);
			}
			current = std::move(pending.front().np);
			current_start = pending.front().start_byte;
			current_offset = pending.front().offset;
			pending.pop_front();
			have_current = true;
			describe_path(current);
			if (events_.on_track) events_.on_track(current);
			announced = true;
		}
		while (!retitles.empty() && (int64_t)out_->played_bytes() >= retitles.front().start_byte) {
			if (have_current && current.id == retitles.front().id) {
				current.info = std::move(retitles.front().info);
				current.retitled = true;
				if (events_.on_track) events_.on_track(current);
				current.retitled = false;
			}
			retitles.pop_front();
		}
		return announced;
	};
	// Where the listener is: track and position.
	const auto audible_index = [&]() -> size_t { return have_current ? current.index : !pending.empty() ? pending.front().np.index : di; };
	const auto audible_position = [&]() -> double {
		if (have_current) {
			const double bps = out_->bytes_per_second();
			return current_offset + (bps > 0 ? (double)((int64_t)out_->played_bytes() - current_start) / bps : 0.0);
		}
		return !pending.empty() ? pending.front().offset : start_at;
	};
	const auto progress = [&](bool force) {
		if (!have_current) return;
		if (!force && clock::now() - last_progress < std::chrono::milliseconds(250)) return;
		last_progress = clock::now();
		// The output learns about its path as it goes (and the path can change): keep the text current.
		if (describe_path(current)) {
			if (events_.on_output_path) events_.on_output_path(current.output_path);
			if (events_.on_path_parts) events_.on_path_parts(current.stages, current.device_path, current.exact);
		}
		if (events_.on_progress) events_.on_progress(std::max(0.0, audible_position()), current.duration, paused);
	};
	// Drop everything that is queued and carry on with track `index` at `seconds`.
	const auto jump = [&](size_t index, double seconds) {
		halted = false;
		// Leaving what is being heard, unless this is a move within it.
		if (have_current && events_.on_left && !(index < queue.size() && queue[index].id == current.id))
			events_.on_left(current, std::max(0.0, audible_position()), false);
		if (out_->is_open()) out_->discard();
		if (proc) proc->reset();
		pending.clear();
		retitles.clear();
		have_current = false;
		src.reset();
		di = index;
		start_at = seconds;
		stream_ended = false;
		stream_has_audio = false;
		// A track played from its first sample starts as it was recorded; one entered in the middle
		// would start with a step.
		soft_start = seconds > 0;
	};
	// Before a stream is closed: say so if it had to send silence because the audio came too late.
	const auto close_output = [&] {
		if (out_->is_open()) {
			const double starved = out_->starved_seconds();
			if (starved > 0 && events_.on_notice) {
				char text[160];
				std::snprintf(text, sizeof text, "the output ran out of audio for %.2f s in total: the computer was too busy to decode in time", starved);
				events_.on_notice(text);
			}
		}
		out_->close();
	};
	// The volume: what is set, and whether the stream that is open carries DSD converted to PCM only
	// because the volume is down (at full volume it can be DSD again).
	double volume_db = volume_db_.load();
	bool converted_for_volume = false;
	const auto gain_of = [](double db) { return db <= -100.0 ? 0.0 : std::pow(10.0, db / 20.0); };
	const auto volume_is = [&](double db) {
		volume_db = db;
		volume_db_.store(db);
		if (events_.on_volume) events_.on_volume(db);
	};
	// Whether what plays would be made otherwise with the settings as they are now. A setting it
	// does not use (the filter for DSD while PCM plays, the levels of a mix while nothing is mixed,
	// pre-emphasis for music mastered without it, the receiver's streams for plain PCM, the
	// resampling filter where nothing is resampled) is no reason to break into the music: it
	// comes into force with the next stream that uses it.
	// For a stream of PCM: whether `now` would make it otherwise than it was made (also asked when
	// the next track is to go into it).
	const auto pcm_made_otherwise = [&](const Processing& now) -> bool {
		if (!stream_processing) return true;
		const Processing& was = *stream_processing;
		if (was.equaliser != now.equaliser || was.correction != now.correction) return true;
		if (!(was.crossfeed == now.crossfeed) && crossfeed_suits(stream_uses.audio)) return true;
		if (!(was.dsd_to_pcm == now.dsd_to_pcm) && stream_uses.dsd_to_pcm) return true;
		if (!(was.downmix == now.downmix) && stream_uses.downmix) return true;
		if (was.deemphasis != now.deemphasis && stream_uses.emphasised) return true;
		// "Everything as DSD" and upsampling are about every stream of PCM; the filter only where
		// the sample rate is changed.
		constexpr uint64_t filter_bits = 0xFEu;
		const uint64_t key = conversion_key();
		if ((key & ~filter_bits) != (stream_conversion & ~filter_bits)) return true;
		if ((key & filter_bits) != (stream_conversion & filter_bits) && stream_uses.rate_filter) return true;
		return false;
	};
	const auto made_otherwise = [&]() -> bool {
		if (!out_->is_open() || opening_next) return true;
		const std::shared_ptr<const Processing> now = [&] {
			std::lock_guard lock(mutex_);
			return processing_;
		}();
		if (stream_mode_.load() != stream_streams && stream_uses.coded) return true;
		if (stream_coded) return now->equaliser || now->correction || now->crossfeed.on();   // it would be decoded here for them
		if (stream_dsd_native) return dsd_mode_ == DsdMode::Auto && !now->at_work_on(stream_in).empty();
		return pcm_made_otherwise(*now);
	};

	// Carries out what the listener asked for. True if playback now continues somewhere else.
	const auto handle_requests = [&]() -> bool {
		bool moved = false;
		const std::vector<Request> asked = take_requests();
		// What is asked refers to what is heard now: a track that became audible since the last
		// look is the one a "next", a seek or a "stop after this" is about. (Without this, a
		// request in the first moments of a track was carried out on the track before it, at a
		// place beyond its end.)
		if (!asked.empty() && out_->is_open()) announce_due();
		for (const Request& r : asked) {
			const size_t at = audible_index();
			const double position = audible_position();
			switch (r.what) {
			case Request::TogglePause:
			case Request::Pause:
				if (r.what == Request::Pause && paused == (r.seconds != 0)) break;
				paused = !paused;
				if (out_->is_open()) out_->set_paused(paused);
				progress(true);
				break;
			case Request::Jump:
				jump(std::min(r.index, queue.size()), r.index < queue.size() ? std::max(0.0, r.seconds) : 0.0);
				// To no place in the queue: told to stop. (With the queue repeated, the end of the
				// queue is where it begins again; "stop" came out as "from the top" before this.)
				halted = r.index >= queue.size();
				moved = true;
				break;
			case Request::Queue: {
				QueueChange change;
				{
					// Each change in its turn, among the other requests as they came.
					std::lock_guard lock(mutex_);
					if (queue_changes_.empty()) break;
					change = std::move(queue_changes_.front());
					queue_changes_.pop_front();
				}
				std::vector<QueueEntry> fresh = std::move(change.queue);
				const size_t if_gone = change.if_gone;
				const bool jumps = change.jumps;
				const double from = change.seconds;
				if (jumps) {
					queue = std::move(fresh);
					jump(std::min(if_gone, queue.size()), if_gone < queue.size() ? std::max(0.0, from) : 0.0);
					moved = true;
					break;
				}
				// The entries in flight, in order: the one being heard, those queued behind it, the
				// one being decoded.
				std::vector<uint64_t> flying;
				if (have_current) flying.push_back(current.id);
				for (const Pending& p : pending) flying.push_back(p.np.id);
				if (src && (flying.empty() || flying.back() != decoding.id)) flying.push_back(decoding.id);
				if (flying.empty()) {
					// Nothing plays: the new queue is simply the queue. What was about to be opened
					// is opened from it: the same entry where it is still there (it may have been
					// jumped to just before, in this same look), else the same place; nothing, if
					// nothing was about to be.
					const uint64_t next = di < queue.size() ? queue[di].id : 0;
					queue = std::move(fresh);
					size_t found = queue.size();
					for (size_t i = 0; next != 0 && i < queue.size(); ++i)
						if (queue[i].id == next) {
							found = i;
							break;
						}
					if (found < queue.size()) di = found;
					else if (next == 0) di = queue.size();
					else di = std::min(di, queue.size());
					break;
				}
				size_t where = fresh.size();
				for (size_t i = 0; i < fresh.size(); ++i)
					if (fresh[i].id == flying[0]) {
						where = i;
						break;
					}
				if (where == fresh.size()) {
					// What is being heard is no longer in the queue.
					queue = std::move(fresh);
					jump(std::min(if_gone, queue.size()), 0);
					moved = true;
					break;
				}
				bool follows = where + flying.size() <= fresh.size();
				for (size_t k = 0; follows && k < flying.size(); ++k) follows = fresh[where + k].id == flying[k];
				// One more thing must hold for the music to go on untouched: the place the decoder
				// opens next is the place behind what is in flight.
				const size_t first = have_current ? current.index : !pending.empty() ? pending.front().np.index : di;
				if (follows && di >= first && di - first <= flying.size()) {
					const size_t shift_from = first;
					if (have_current) current.index = where + (current.index - shift_from);
					for (Pending& p : pending) p.np.index = where + (p.np.index - shift_from);
					decoding.index = where + (decoding.index - shift_from);
					di = where + (di - shift_from);
					queue = std::move(fresh);
				} else {
					queue = std::move(fresh);
					jump(where, std::max(0.0, position));
					moved = true;
				}
				break;
			}
			case Request::StopAfter: {
				stop_after = r.seconds != 0;
				// What is in flight: the track being heard and those queued behind it (the one
				// being decoded is among them). If that is more than the one being heard, the next
				// track's first samples are on their way already: everything is dropped, and the
				// rest of the track being heard is decoded once more, alone.
				const size_t flying = (have_current ? 1 : 0) + pending.size();
				if (stop_after && flying > 1) {
					jump(at, std::max(0.0, position));
					moved = true;
				}
				break;
			}
			case Request::Level:
				// Another way of levelling: what plays is opened anew at the place it is at.
				if (have_current || !pending.empty() || src) {
					jump(at, std::max(0.0, position));
					moved = true;
				}
				break;
			case Request::Settings:
				// Another setting: the same, if what plays is made otherwise with it; otherwise the
				// stream goes on as it was made.
				if ((have_current || !pending.empty() || src) && made_otherwise()) {
					jump(at, std::max(0.0, position));
					moved = true;
				}
				break;
			case Request::Next:
				jump(at + 1, 0);
				moved = true;
				break;
			case Request::Previous:
				jump(position > 3.0 || at == 0 ? at : at - 1, 0);
				moved = true;
				break;
			case Request::Volume:
			case Request::VolumeStep: {
				double db = r.what == Request::Volume ? r.seconds : volume_db + r.seconds;
				// Below -60 dB there is nothing worth having: the next step down is silence, the next up -60.
				if (db < -60.0) db = (r.what == Request::VolumeStep && r.seconds > 0) ? -60.0 : -100.0;
				db = std::min(db, 0.0);
				if (db == volume_db) break;
				volume_is(db);
				const auto reopen = [&] {
					const double here = std::max(0.0, position);
					close_output();
					jump(at, here);
					moved = true;
				};
				if (out_->is_open() && !out_->set_gain(gain_of(db))) {
					if (stream_coded || dsd_mode_ == DsdMode::Auto) {
						reopen();          // DSD is converted to PCM while the volume is down, a coded stream decoded here; both are said
					} else {
						if (events_.on_notice) events_.on_notice("native DSD has no volume in the player: the volume stays at full, the DAC's own applies");
						volume_is(0.0);
						out_->set_gain(1.0);
					}
				} else if (db == 0.0 && converted_for_volume && out_->is_open()) {
					reopen();              // full volume again: DSD can go out as DSD
				}
				if (!moved) progress(true);
				break;
			}
			case Request::Seek:
			case Request::SeekTo: {
				// A station is heard as it comes: there is nowhere to jump to.
				if (at < queue.size() && is_stream_url(queue[at].ref.path)) break;
				double target = std::max(0.0, r.what == Request::SeekTo ? r.seconds : position + r.seconds);
				const double duration = have_current && current.index == at ? current.duration : src && at == di ? decoding.duration : 0.0;
				if (duration > 1 && target > duration - 1) target = duration - 1;
				jump(at, target);
				moved = true;
				break;
			}
			}
		}
		return moved;
	};
	// The output failed. If it says that opening it again may work, carry on where the listener is.
	// Three times in a row at most: an output that keeps failing right after it was reopened is broken.
	int recoveries = 0;
	auto last_recovery = std::chrono::steady_clock::now();
	const auto recover = [&]() -> bool {
		if (!out_->can_retry()) return false;
		const auto now = std::chrono::steady_clock::now();
		if (now - last_recovery > std::chrono::seconds(10)) recoveries = 0;
		if (recoveries >= 3) return false;
		++recoveries;
		last_recovery = now;
		if (events_.on_notice) events_.on_notice(out_->last_error() + "; carrying on another way");
		const size_t at = audible_index();
		const double position = std::max(0.0, audible_position());
		close_output();
		jump(at, position);
		return true;
	};
	// Tell the output that this stream gets no more audio for now.
	const auto end_stream = [&] {
		if (stream_ended || !out_->is_open()) return;
		if (proc) {
			converted.clear();
			proc->finish(converted);
			if (!converted.empty()) out_->write(converted.data(), converted.size(), stop_);
		}
		out_->finish();
		stream_ended = true;
	};
	// Let the stream play out, still doing what the listener asks.
	// `at_end`: the queue has been decoded to its end; if it is given more meanwhile, back to decoding.
	enum class Wait { Done, Moved, More, Stopped };
	// `holding`: playback is to stop here though the queue goes on (stop after this track); if
	// that is taken back meanwhile, back to decoding.
	const auto play_out = [&](bool at_end, bool holding = false) -> Wait {
		end_stream();
		for (;;) {
			if (stop_) return Wait::Stopped;
			if (handle_requests()) return Wait::Moved;
			if (at_end && di < queue.size()) return Wait::More;
			if (holding && !stop_after) return Wait::More;
			announce_due();
			progress(false);
			if (out_->failed()) {
				if (recover()) return Wait::Moved;
				error("output failed: " + out_->last_error());
				stop_ = true;
				return Wait::Stopped;
			}
			if (out_->finished()) {
				announce_due();
				progress(true);
				return Wait::Done;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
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
	const auto open_stream = [&](const AudioFormat& f, const TrackRef& ref, bool want_level, bool want_deemphasis) -> bool {
		std::string why;
		stream_in = f;
		proc.reset();
		stream_uses = {};
		stream_uses.audio = f;
		stream_streams = stream_mode_.load();
		stream_levelled = false;
		stream_deemphasised = false;
		stream_dsd_native = false;
		stream_coded = false;
		// A coded stream for a receiver: nothing stands between the file and the output, and the
		// output's own volume is out of it. If the output will not have it after all, the caller
		// decodes the track instead.
		if (f.kind == SampleKind::Coded) {
			stream_processing.reset();
			stream_conversion = 0;
			converted_for_volume = false;
			out_->set_gain(1.0);
			if (!out_->open(f, &why)) {
				if (events_.on_notice) events_.on_notice("this output does not take the " + std::string(coding_name(f.coding)) + " stream as it is now (" + why + "); decoding it here instead");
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
		const uint32_t to_dsd = to_dsd_rate_.load();
		const unsigned to_dsd_order = to_dsd_order_.load();
		const ResampleFilter filter = filter_.load();
		const bool upsampling = upsampling_.load();
		stream_conversion = ((uint64_t)to_dsd << 16) | ((uint64_t)to_dsd_order << 8) | ((uint64_t)filter << 1) | (upsampling ? 1 : 0);
		const auto notice = [&](const std::string& text) {
			if (events_.on_notice) events_.on_notice(text);
		};
		const auto khz = [](uint32_t rate) {
			char text[32];
			std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
			return std::string(text);
		};
		// Where the channels go on this device (see fit_layout): its own order and names, silent
		// channels beside ours, one channel on both loudspeakers. A stage does it if anything has to
		// be moved; a mere change of names (the device calls its surround pair differently) needs none.
		const DeviceCaps caps = out_->capabilities();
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
		stream_uses.audio = as_mixed;
		const LayoutPlan mixed_seats = mixing ? fit_layout(as_mixed, caps) : seats;
		const auto seated = [&](std::unique_ptr<Processor>& chain, AudioFormat fmt) {
			const LayoutPlan& where = mixing ? mixed_seats : seats;
			if (auto stage = make_arranger(fmt, where)) {
				fmt = stage->output_format();
				chain = make_chain(std::move(chain), std::move(stage));
			} else if (where.how == LayoutPlan::How::Arranged) {
				fmt.layout = where.layout;
			}
			return fmt;
		};
		// What is switched on and would work on this audio (as it is after any mixing down).
		const std::vector<std::string> at_work = wanted->at_work_on(as_mixed);
		if (seats.how == LayoutPlan::How::NoFit)
			notice((caps.channels_why.empty() ? "this output has no loudspeakers for all the channels of this audio (" + layout_name(f.speakers(), f.channels) + ")"
			                                  : caps.channels_why + ", and this audio is " + layout_name(f.speakers(), f.channels)) +
			       (mixing ? "; Arietta mixes it down to " + layout_name(mix_to.speakers, mix_to.channels) + " itself" +
			                 (f.kind == SampleKind::DSD ? ", for which the DSD is converted to PCM" : "")
			               : ""));

		out_->set_gain(gain_of(volume_db));       // kept by the output for the stream it opens next
		converted_for_volume = false;
		// Whatever becomes PCM here is to leave as DSD (see set_dsd_output), unless the volume is down.
		const bool remake = to_dsd != 0 && dsd_mode_ != DsdMode::Pcm && volume_db >= 0.0;
		const std::string as_dsd = "DSD" + std::to_string(dsd_multiple(to_dsd));
		if (f.kind == SampleKind::DSD && mixing && dsd_mode_ != DsdMode::Native) {
			// Channels can only be mixed as PCM: no attempt at DSD as DSD.
		} else if (f.kind == SampleKind::DSD && dsd_mode_ == DsdMode::Auto && volume_db < 0.0) {
			// DSD as DSD has no volume. The listener turned it down, so the DSD is converted.
			converted_for_volume = true;
			notice("the volume is turned down, which DSD as DSD cannot follow: converting DSD to PCM meanwhile");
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
			if (out_->open(dsd, &why)) {
				proc = std::move(chain);
				stream_dsd_native = true;
				if (!at_work.empty()) notice(named_with_verb(at_work, "does", "do") + " not reach DSD that goes out as DSD");
				if (volume_db < 0.0 && !out_->set_gain(gain_of(volume_db))) {
					notice("native DSD has no volume in the player: the volume stays at full, the DAC's own applies");
					volume_is(0.0);
					out_->set_gain(1.0);
				}
				return true;
			}
			if (dsd_mode_ == DsdMode::Native) {
				error(ref.label() + ": " + why);
				return false;
			}
			notice("this output does not take native DSD now (" + why + "); converting DSD to PCM instead" + (remake ? ", and that to " + as_dsd : ""));
		}

		const bool may_resample = resample_mode_ != ResampleMode::Off;
		PlaybackPlan plan = plan_playback(f, caps);
		uint32_t rate = may_resample ? plan.rate : 0;                 // the PCM rate to send; 0: as it comes
		unsigned bits = output_bits_ > 0 ? (unsigned)output_bits_ : output_bits_ == 0 ? plan.bits : 0;
		enum class Why { Device, System, Asked } rate_why = Why::Device;
		// Upsampling asked for: PCM the device takes as it is goes out at the highest rate the
		// device has that is a power of two times its own.
		if (upsampling && may_resample && f.kind == SampleKind::PCM && rate == 0)
			if (const uint32_t up = upsample_target(f.rate, caps.rates)) {
				rate = up;
				rate_why = Why::Asked;
			}
		AudioFormat before_rate, before_bits;                         // the audio as it is before those stages
		uint32_t opened_rate = 0;                                     // the rate the output was last asked to open at
		bool resampling = false, reducing = false;
		std::string correction_left_out;                              // why, if a correction filter is set and not used here

		// The stages every stream of PCM has: DSD to PCM (at `dsd_pcm_rate`, 0 for the converter's
		// usual rate), the mix, the level, and what the listener switched on.
		const auto common_stages = [&](AudioFormat& fmt, uint32_t dsd_pcm_rate) -> bool {
			proc.reset();
			fmt = f;
			correction_left_out.clear();
			if (f.kind == SampleKind::DSD) {
				// The listener's filter and level; a levelled stream is converted at 0 dB, since
				// the leveller decides how loud it is (from numbers measured at 0 dB).
				DsdConversion conversion = wanted->dsd_to_pcm;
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
			stream_levelled = false;
			if (want_level)
				if (auto stage = make_leveller(fmt)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					stream_levelled = true;
				}
			if (auto stage = make_equaliser(fmt, wanted->equaliser)) {
				fmt = stage->output_format();
				proc = make_chain(std::move(proc), std::move(stage));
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
			return true;
		};

		// Everything as DSD: the same stages, a modulator behind them, and the output is asked for DSD.
		if (to_dsd != 0 && dsd_mode_ != DsdMode::Pcm && volume_db < 0.0) {
			if (!converted_for_volume) notice("the volume is turned down, which DSD cannot follow: playing PCM meanwhile");
			converted_for_volume = true;
		} else if (remake) {
			AudioFormat fmt;
			if (common_stages(fmt, 0)) {
				if (auto stage = make_pcm_to_dsd(fmt, to_dsd, to_dsd_order, filter)) {
					AudioFormat dsd = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					dsd = seated(proc, dsd);
					if (out_->open(dsd, &why)) {
						if (!correction_left_out.empty()) notice(correction_left_out);
						stream_uses.rate_filter = true;
						return true;
					}
					notice("this output does not take " + as_dsd + " now (" + why + "): playing PCM instead");
				} else {
					notice(khz(fmt.rate) + " PCM cannot be made into " + as_dsd + ": playing PCM instead");
				}
			}
			proc.reset();
			stream_levelled = false;
			stream_deemphasised = false;
		}

		// Builds the stages for these settings and opens the output with what comes out of them.
		const auto open_with = [&]() -> bool {
			AudioFormat fmt;
			// Straight to a rate the device has if the plan found one and nothing else is asked for.
			if (!common_stages(fmt, f.kind == SampleKind::DSD && may_resample && rate == 0 ? plan.dsd_pcm_rate : 0)) return false;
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
			if (bits != 0)
				if (auto stage = make_bit_reducer(fmt, bits)) {
					fmt = stage->output_format();
					proc = make_chain(std::move(proc), std::move(stage));
					reducing = true;
				}
			// Last, so that channels that stay silent stay digital silence (no dither in them).
			fmt = seated(proc, fmt);
			opened_rate = fmt.rate;
			return out_->open(fmt, &why);
		};

		bool opened = open_with();
		// A device that lists a rate and refuses it when it is set (seen on USB interfaces): the
		// output takes it off its list, and the stream is planned again for the rates left, with
		// Arietta's resampler. Each round leaves one rate fewer.
		for (int tries = 0; !opened && may_resample && f.kind != SampleKind::Coded && tries < 8; ++tries) {
			const DeviceCaps now = out_->capabilities();
			if (now.rates.empty() || std::find(now.rates.begin(), now.rates.end(), opened_rate) != now.rates.end()) break;
			notice(why);
			plan = plan_playback(f, now);
			rate = plan.rate;
			if (upsampling && f.kind == SampleKind::PCM && rate == 0)
				if (const uint32_t up = upsample_target(f.rate, now.rates)) rate = up;
			rate_why = rate != 0 && upsampling && f.kind == SampleKind::PCM && plan.rate == 0 ? Why::Asked : Why::Device;
			opened = open_with();
		}
		if (!opened) {
			proc.reset();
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
				error(ref.label() + ": " + why);
				return false;
			}
		}
		if (!correction_left_out.empty()) notice(correction_left_out);
		stream_uses.rate_filter = resampling;
		if (resampling && rate_why != Why::Asked)
			notice(rate_why == Why::System
			       ? "the sound system runs at " + khz(rate) + " and would resample this " + khz(before_rate.rate) + " audio; Arietta does it instead, with its own filter"
			       : "this output cannot run at " + khz(before_rate.rate) + "; Arietta resamples to " + khz(rate) + ", with its own filter");
		if (reducing)
			notice(output_bits_ > 0
			       ? "reducing the audio to " + std::to_string(bits) + " bits with dither, as asked"
			       : "the device takes " + std::to_string(bits) + " bits; Arietta reduces the audio to " + std::to_string(bits) +
			         " bits with dither, instead of letting the sound system round the rest away");
		return true;
	};

	while (!stop_) {
		if (idle) {
			// Waiting to be told what to play. Whatever was asked, it is only music again if it
			// leads to a place in the queue.
			handle_requests();
			idle = di >= queue.size();
			if (idle) std::this_thread::sleep_for(std::chrono::milliseconds(30));
			continue;
		}
		if (handle_requests()) continue;

		if (!src) {
			// Asked to stop after the track that is being heard, and that track is decoded to its
			// end: nothing more is opened.
			const bool hold = stop_after && stream_has_audio && (have_current || !pending.empty());
			if (di >= queue.size() || hold) {
				// Round again, if that is wanted and at least something in the queue can be played.
				if (!hold && !halted && repeat_.load() == Repeat::All && !queue.empty() && di == queue.size() && failed_in_a_row < queue.size()) {
					di = 0;
					continue;
				}
				// Everything is decoded. Let the rest play; the listener can still go back. (Nothing
				// is left to play if the listener skipped past the last track.)
				if (out_->is_open() && stream_has_audio) {
					const Wait w = play_out(!hold || di >= queue.size(), hold);
					if (w == Wait::Moved || w == Wait::More) continue;
				}
				if (hold && !stop_) {
					// Stopped as asked. What would have come next is where "play" goes on.
					stop_after = false;
					const size_t next = di < queue.size() ? di : repeat_.load() == Repeat::All ? 0 : queue.size();
					if (events_.on_stopped_after) events_.on_stopped_after(next < queue.size() ? queue[next].id : 0);
				}
				if (stop_ || !stay_.load()) break;
				// A player that stays: close the output and wait for what comes next.
				if (have_current && events_.on_left) events_.on_left(current, current.duration > 0 ? current.duration : std::max(0.0, audible_position()), true);
				close_output();
				pending.clear();
				retitles.clear();
				have_current = false;
				stream_ended = false;
				stream_has_audio = false;
				paused = false;
				stop_after = false;                // whatever it was about has ended
				halted = false;
				di = queue.size();
				idle = true;
				if (events_.on_idle) events_.on_idle();
				continue;
			}
			std::unique_ptr<Source> opened;
			try {
				// A station may take seconds to answer: what the listener asks meanwhile goes first.
				const OpeningWatch watch([this] { return moving_asked(); });
				opened = open_source(queue[di].ref);
				failed_in_a_row = 0;
			} catch (const OpeningGivenUp&) {
				continue;                          // the request is carried out at the top of the loop
			} catch (const std::exception& e) {
				error(e.what());
				++di;
				++failed_in_a_row;
				start_at = 0;
				continue;
			}
			double offset = 0;
			if (start_at > 0 && opened->seek(start_at)) offset = start_at;
			start_at = 0;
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
			if (const CodedStream coded = opened->coded_stream(); coded.coding != Coding::None && stream_mode_.load() == StreamMode::Auto) {
				const Coding as = out_->capabilities().hand_over_as(coded, stream_coded && out_->is_open() ? &stream_in : nullptr);
				if (as != Coding::None) {
					const std::vector<std::string> at_work = processing_now->at_work_on(opened->format());
					std::string why;
					if (volume_db < 0.0) why = "the volume is turned down, which a stream handed to the receiver as it is cannot follow";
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
						decoded_for_volume = volume_db < 0.0;
						why += ": the " + std::string(coding_name(coded.coding)) + " stream is decoded here meanwhile" + (coded.objects ? std::string(", without ") + objects_name(coded.coding) : "");
						if (why != said_of_streams && events_.on_notice) events_.on_notice(why);
						said_of_streams = why;
					}
				}
			}
			AudioFormat f = opened->format();
			// The level it is played at, if everything is to be equally loud: from what the queue's
			// maker knows about its loudness, else from the file's tags.
			const auto album_of = [&](size_t i) {
				if (!queue[i].loudness.album.empty()) return queue[i].loudness.album;
				const size_t slash = queue[i].ref.path.rfind('/');
				return "folder " + (slash == std::string::npos ? std::string() : queue[i].ref.path.substr(0, slash));
			};
			const bool among_its_album = (di > 0 && album_of(di - 1) == album_of(di)) || (di + 1 < queue.size() && album_of(di + 1) == album_of(di));
			const LoudnessValues known = queue[di].loudness.any() ? queue[di].loudness : opened->info().loudness;   // (a copy: `opened` may be replaced below)
			const LevelChoice level = choose_level(level_mode_.load(), known, among_its_album, level_target_.load());
			// A stream stays in use for the next track only if it does to the level what this track
			// needs: a track that is to be left alone is not put through the stage, and DSD that
			// goes out as DSD cannot have one.
			const bool level_fits = stream_coded ? true : stream_dsd_native ? !(level.applies && level_dsd_.load() && dsd_mode_ == DsdMode::Auto) : stream_levelled == level.applies;
			// And the same for pre-emphasis: a stream undoes it for tracks mastered with it, and only for those.
			const bool deemphasis = processing_now->deemphasis && opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000;
			const bool deemphasis_fits = stream_coded || stream_dsd_native ? !deemphasis : stream_deemphasised == deemphasis;
			// The same for what is switched on to change the sound, "everything as DSD" and the filter:
			// a stream of PCM fits where it would be made as it was made, and DSD that goes out as
			// DSD only where none of it would be at work.
			const bool processing_fits = stream_coded ? true : stream_dsd_native ? !(dsd_mode_ == DsdMode::Auto && !processing_now->at_work_on(f).empty()) : !pcm_made_otherwise(*processing_now);
			if (!out_->is_open() || !stream_in.same_stream_format(f) || !level_fits || !deemphasis_fits || !processing_fits) {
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
					}
					close_output();
				}
				pending.clear();
				retitles.clear();
				stream_ended = false;
				stream_has_audio = false;
				bool open = open_stream(f, queue[di].ref, level.applies, deemphasis);
				if (!open && handed_over) {
					// The output would not have the stream after all: the track decoded, like any other.
					handed_over = false;
					try {
						opened = open_source(queue[di].ref);
						if (offset > 0 && !opened->seek(offset)) offset = 0;
						f = opened->format();
						open = open_stream(f, queue[di].ref, level.applies, processing_now->deemphasis && opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000);
					} catch (const std::exception& e) {
						error(e.what());
					}
				}
				if (!open) {
					++di;
					++failed_in_a_row;
					continue;
				}
				// With the volume back at full, a stream decoded for its sake is handed over again.
				if (decoded_for_volume) converted_for_volume = true;
				if (paused) out_->set_paused(true);
			}
			// A stream that had been told it gets no more: its stages have given out their last
			// samples and begin anew with this track.
			if (stream_ended && proc) proc->reset();
			// Music that runs on from the track before (a stream with audio in it) glides to the
			// new level; a stream's first track has it from its first sample.
			if (stream_levelled && proc) proc->set_level(level.linear(), stream_has_audio && !stream_ended);
			// What the stream holds now, for settings changed while it plays (made_otherwise).
			if (opened->emphasised() && f.kind == SampleKind::PCM && f.rate >= 32000) stream_uses.emphasised = true;
			if (coded_source && !stream_uses.coded) {
				stream_uses.coded = true;
				stream_streams = stream_mode_.load();   // what it went in under
			}
			src = std::move(opened);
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
			if (stream_levelled) {
				decoding.level_db = level.db;
				decoding.level = level.text();
			} else if (level_mode_.load() != LevelMode::Off && !stream_coded) {
				// Said, so that "everything equally loud" does not seem to do nothing (a disc in the
				// drive played with it on looked broken). A disc is not measured: that
				// would mean reading it through a second time while it plays.
				if (!known.any()) decoding.not_levelled = is_cd_path(queue[di].ref.path) ? "a disc in the drive is not measured" : "its loudness is not known";
				else if (stream_dsd_native && level.applies) decoding.not_levelled = "DSD goes out as DSD";
			}
			// Where in the stream this track's first sample will be: behind what was written, and
			// behind what the stages still hold of the track before (a long filter holds a lot).
			const int64_t held = proc ? (int64_t)proc->held_frames() * (int64_t)proc->output_format().frame_bytes() : 0;
			pending.push_back({(int64_t)out_->written_bytes() + held, offset, decoding});
			stream_ended = false;
			// About 50 ms per round, so that requests are picked up quickly at any bit rate.
			const size_t frame = std::max<size_t>(1, f.frame_bytes());
			chunk = std::clamp<size_t>((size_t)(source_bytes_per_second(f) * 0.05), 4096, buf.size());
			chunk -= chunk % frame;
		}

		if (paused) {
			// Nothing is decoded during a pause. If the listener went to another track or place
			// meanwhile, show it at once: that is where playback will continue.
			if (announce_due()) progress(true);
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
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
				const std::string note = proc->report();
				if (!note.empty() && events_.on_notice) events_.on_notice(queue[di].ref.label() + ": " + note);
			}
			// A station that came back with another kind of audio is opened again as it is now
			// (a new stream, since the format is another), and does not move the queue on.
			const bool again = src->again();
			if (again && events_.on_notice) events_.on_notice(queue[di].ref.label() + ": the station changed its kind of audio; it plays on as it sends it now");
			src.reset();
			if (repeat_.load() != Repeat::One && !again) ++di;      // the same track again, without a gap
			continue;
		}
		stream_has_audio = true;
		if (TrackInfo renamed; src->retitled(renamed)) {
			const int64_t held = proc ? (int64_t)proc->held_frames() * (int64_t)proc->output_format().frame_bytes() : 0;
			retitles.push_back({(int64_t)out_->written_bytes() + held, queue[di].id, std::move(renamed)});
		}
		const uint8_t* data = buf.data();
		size_t bytes = n;
		if (proc) {
			converted.clear();
			proc->process(buf.data(), n, converted);
			data = converted.data();
			bytes = converted.size();
		}
		if (bytes > 0 && !out_->write(data, bytes, stop_)) {
			if (out_->failed() && recover()) continue;
			if (out_->failed()) error("output failed: " + out_->last_error());
			stop_ = true;
			break;
		}
		announce_due();
		progress(false);
	}
	// The end of the run: what was being heard is left where it is, or has played out.
	if (have_current && events_.on_left) {
		const bool played_out = !stop_ && out_->is_open() && out_->finished();
		events_.on_left(current, played_out && current.duration > 0 ? current.duration : std::max(0.0, audible_position()), played_out);
	}
	close_output();
}

}  // namespace arietta
