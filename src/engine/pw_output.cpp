// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/pw_output.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include "engine/pw_channels.h"
#include "engine/pw_devices.h"
#include "engine/pw_graph.h"
#include "engine/pw_loop.h"

#include <pipewire/pipewire.h>
#include <spa/node/io.h>
#include <spa/param/audio/dsd-utils.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/param/buffers.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

namespace arietta {

namespace {

constexpr size_t kRingBytes = 8u << 20;   // ~11 s of DSD64 stereo, ~10 s of 32-bit/96k stereo

void ensure_pw_init() {
	static std::once_flag once;
	std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

spa_audio_format raw_format(PcmFormat f) {
	switch (f) {
	case PcmFormat::S16: return SPA_AUDIO_FORMAT_S16_LE;
	case PcmFormat::S32: return SPA_AUDIO_FORMAT_S32_LE;
	case PcmFormat::F32: return SPA_AUDIO_FORMAT_F32_LE;
	case PcmFormat::F64: break;   // never given to an output: only between two of Arietta's own stages
	}
	return SPA_AUDIO_FORMAT_S16_LE;
}

std::string dsd_layout_name(int interleave, bool lsb) {
	std::string n;
	switch (std::abs(interleave)) {
	case 1: n = "DSD_U8"; break;
	case 2: n = interleave > 0 ? "DSD_U16_BE" : "DSD_U16_LE"; break;
	case 4: n = interleave > 0 ? "DSD_U32_BE" : "DSD_U32_LE"; break;
	default: n = "DSD interleave " + std::to_string(interleave);
	}
	return n + (lsb ? ", LSB first" : "");
}

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// C callbacks -> member functions.
struct PwCallbacks {
	static void process(void* d) { static_cast<PwOutput*>(d)->process(); }
	static void param_changed(void* d, uint32_t id, const spa_pod* p) { static_cast<PwOutput*>(d)->param_changed(id, p); }
	static void state_changed(void* d, pw_stream_state, pw_stream_state s, const char* e) {
		static_cast<PwOutput*>(d)->state_changed((int)s, e);
	}
	static void io_changed(void* d, uint32_t id, void* area, uint32_t size) { static_cast<PwOutput*>(d)->io_changed(id, area, size); }
	static const pw_stream_events& events() {
		static const pw_stream_events ev = [] {
			pw_stream_events e{};
			e.version = PW_VERSION_STREAM_EVENTS;
			e.state_changed = &PwCallbacks::state_changed;
			e.param_changed = &PwCallbacks::param_changed;
			e.io_changed = &PwCallbacks::io_changed;
			e.process = &PwCallbacks::process;
			return e;
		}();
		return ev;
	}
};

PwOutput::PwOutput(std::string target_node) : target_(std::move(target_node)) {
	ensure_pw_init();
	loop_ = new_thread_loop("arietta-pw");
	pause_timer_ = pw_loop_add_timer(pw_thread_loop_get_loop(loop_),
		[](void* self, uint64_t) { static_cast<PwOutput*>(self)->pause_timer_fired(); }, this);
	dop_timer_ = pw_loop_add_timer(pw_thread_loop_get_loop(loop_),
		[](void* self, uint64_t) { static_cast<PwOutput*>(self)->check_link(); }, this);
	start_thread_loop(loop_);
	ring_.resize(kRingBytes);
}

PwOutput::~PwOutput() {
	close();
	pw_thread_loop_stop(loop_);
	if (pause_timer_) pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), pause_timer_);
	if (dop_timer_) pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), dop_timer_);
	pw_thread_loop_destroy(loop_);
}

std::string PwOutput::last_error() const {
	std::lock_guard lock(text_mutex_);
	return error_;
}

void PwOutput::set_error(const std::string& text) {
	std::lock_guard lock(text_mutex_);
	error_ = text;
}

double PwOutput::bytes_per_second() const {
	if (transport_ == Transport::Pcm) return (double)fmt_.rate * fmt_.frame_bytes();
	return ring_per_second();
}

double PwOutput::ring_per_second() const {
	if (transport_ == Transport::Dop) return (double)carrier_.rate * 4.0 * carrier_.channels;
	if (fmt_.kind == SampleKind::DSD) return fmt_.rate / 8.0 * fmt_.channels;
	return (double)carrier_.rate * carrier_.frame_bytes();
}

bool PwOutput::open(const AudioFormat& fmt, std::string* error) {
	close();
	fmt_ = fmt;
	// A coded stream for a receiver (bitstream.h) needs an output that is marked as carrying
	// data and that nothing else plays into: not through the sound system, for now.
	if (fmt.kind == SampleKind::Coded) {
		if (error) *error = "a coded stream is handed to a receiver only directly, not through the sound system";
		return false;
	}
	if (fmt.kind != SampleKind::DSD) return open_stream(Transport::Pcm, error);
	{
		std::lock_guard lock(text_mutex_);
		dsd_refused_ = true;              // until a stream of it is open
		dsd_refused_by_.clear();
	}
	const auto opened = [this] {
		std::lock_guard lock(text_mutex_);
		dsd_refused_ = false;
		return true;
	};
	const bool dop_possible = (allow_dop_ || dop_only_) && fmt.rate % 16 == 0;
	std::string native_error;
	if (!dop_only_) {
		if (open_stream(Transport::NativeDsd, &native_error)) return opened();
		if (!dop_possible) {
			if (error) *error = native_error;
			return false;
		}
	} else if (!dop_possible) {
		if (error) *error = "this DSD rate cannot be sent as DSD over PCM";
		return false;
	}
	std::string dop_error;
	if (open_stream(Transport::Dop, &dop_error)) return opened();
	if (error) *error = dop_only_ ? "DSD over PCM is not possible: " + dop_error : native_error + "; DSD over PCM is not possible either: " + dop_error;
	return false;
}

bool PwOutput::open_stream(Transport transport, std::string* error) {
	const AudioFormat fmt = fmt_;
	transport_ = transport;
	carrier_ = fmt;
	// 16-bit audio travels in 32-bit samples, at the top and exact: the volume stage then has the
	// device's full word to work in when the listener turns the volume down.
	if (transport == Transport::Pcm && carrier_.pcm == PcmFormat::S16) carrier_.pcm = PcmFormat::S32;
	if (transport == Transport::Pcm)
		volume_.configure(carrier_.channels, carrier_.rate, carrier_.pcm == PcmFormat::F32 ? VolumeKernel::Container::F32 : VolumeKernel::Container::S32,
		                  fmt.bits);
	volume_.set_gain(transport == Transport::Pcm ? gain_.load() : 1.0);
	volume_.settle();                     // a stream starts at the volume that is set, without a glide
	volume_.set_carry_bits(24);           // PipeWire's float mixer carries 24 bits exactly
	volume_.set_device_bits(0);           // the device's own: not known until its format is
	if (transport == Transport::Dop) {
		// 16 DSD bits per channel in each 24-bit sample: the PCM rate is the DSD rate / 16.
		carrier_ = AudioFormat{};
		carrier_.kind = SampleKind::PCM;
		carrier_.rate = fmt.rate / 16;
		carrier_.channels = fmt.channels;
		carrier_.pcm = PcmFormat::S32;
		carrier_.bits = 24;
		dop_packer_ = DopPacker(fmt.channels);
	}
	negotiated_ = failed_ = paused_ = started_ = draining_ = false;
	last_sink_ = 0;
	moved_ = false;
	route_changed_ = false;
	hold_ = false;
	stream_active_ = true;
	dop_ok_ = dop_armed_ = dop_lost_ = false;
	relayout_ = false;
	dsd_linked_ = false;
	lost_link_.clear();
	layout_interleave_ = 0;
	layout_lsb_ = false;
	closing_ = false;
	dop_frames_ = 0;
	discard_req_ = false;
	wpos_ = rpos_ = 0;
	underruns_ = 0;
	starved_bytes_ = 0;
	graph_rate_ = 0;
	device_delay_us_ = -1;
	carry_.clear();
	{
		std::lock_guard lock(text_mutex_);
		error_.clear();
		device_layout_.clear();
	}

	pw_thread_loop_lock(loop_);
	leader_ = SPA_ID_INVALID;
	leader_clock_.clear();
	pw_properties* props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Music",
		PW_KEY_APP_NAME, "Arietta", PW_KEY_APP_ICON_NAME, "audio-x-generic",
		PW_KEY_NODE_NAME, "arietta", PW_KEY_NODE_DESCRIPTION, "Arietta", nullptr);
	if (!target_.empty()) {
		pw_properties_set(props, PW_KEY_TARGET_OBJECT, target_.c_str());
		// An explicitly chosen output must not silently fall back to another one (e.g. the DAC).
		pw_properties_set(props, "node.dont-fallback", "true");   // honoured by WirePlumber
		// And it must not be moved either. This is needed for more than tidiness: when the chosen
		// output happens to be the default one, WirePlumber notes "this stream follows the default"
		// as a target of -1 in its metadata, reads that back as "target not found" and, because of
		// dont-fallback, destroys the stream a moment after it started. dont-move makes it ignore
		// the metadata and keep to the target given here.
		pw_properties_set(props, "node.dont-move", "true");
	}
	if (transport != Transport::NativeDsd) {
		// Ask the graph to run at the track's rate (honoured if it is in clock.allowed-rates and
		// nothing else is playing), and use a relaxed buffer size: this is a music player.
		pw_properties_setf(props, PW_KEY_NODE_RATE, "1/%u", carrier_.rate);
		pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%u/%u", carrier_.rate / 20, carrier_.rate);
	}
	stream_ = pw_stream_new_simple(pw_thread_loop_get_loop(loop_), "Arietta playback", props, &PwCallbacks::events(), this);
	if (!stream_) {
		pw_thread_loop_unlock(loop_);
		if (error) *error = "cannot create a PipeWire stream";
		return false;
	}

	uint8_t pod_buf[1024];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof pod_buf);
	const spa_pod* params[1];
	if (transport == Transport::NativeDsd) {
		spa_audio_info_dsd info{};
		info.rate = fmt.rate / 8;          // PipeWire counts DSD in bytes per second per channel
		info.channels = fmt.channels;
		to_spa_positions(fmt.speakers(), fmt.channels, info.position);
		params[0] = spa_format_audio_dsd_build(&b, SPA_PARAM_EnumFormat, &info);
	} else {
		spa_audio_info_raw info{};
		info.format = raw_format(carrier_.pcm);
		info.rate = carrier_.rate;
		info.channels = carrier_.channels;
		to_spa_positions(fmt.speakers(), carrier_.channels, info.position);
		params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
	}
	const auto flags = (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS);
	int r = pw_stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, params, 1);
	if (r < 0) {
		set_error(std::string("cannot connect to PipeWire: ") + spa_strerror(r));
		failed_ = true;
	} else {
		// Watch the graph around the stream: where it is linked, volumes, who else plays there.
		watch_ = std::make_unique<PwGraphWatch>(pw_stream_get_core(stream_), [this] { graph_changed(); });
		watch_->set_own_node(pw_stream_get_node_id(stream_));
		watch_->set_leader(leader_, leader_clock_);
	}
	while (!negotiated_ && !failed_) {
		if (pw_thread_loop_timed_wait(loop_, 5) != 0) {
			set_error("timed out waiting for PipeWire to accept the stream");
			failed_ = true;
		}
	}
	pw_thread_loop_unlock(loop_);

	fill_limit_ = std::min(ring_.size(), (size_t)(ring_per_second() * 2.0));
	if (stride_) fill_limit_ -= fill_limit_ % stride_;

	if (!failed_ && transport == Transport::Pcm) {
		// The stream is running and carries silence. Wait until the sound system has said at which
		// rate it runs it, so that the player can decide, before any audio is written, whether to
		// resample itself. A rate that differs gets a moment more: the switch may be under way.
		for (int i = 0; i < 60 && !failed_ && graph_rate_.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
		for (int i = 0; i < 30 && !failed_ && graph_rate_.load() != 0 && graph_rate_.load() != carrier_.rate; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	if (!failed_ && transport != Transport::Dop) {
		// And until nothing about the path is unknown any more (the device's format, the volumes), so
		// that the first signal path shown is the settled one and the player knows the device's bits.
		for (int i = 0; i < 30 && !failed_ && !examine_path(facts()).unknown.empty(); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}

	if (!failed_ && transport == Transport::Dop) {
		// The stream is running and carries PCM silence. DoP words may only follow once everything on
		// the way to the device is known to leave the samples alone.
		// Checks that are still open get three seconds. A reason that is certain only has to hold for
		// half a second (a sound system that is switching rates looks wrong for a moment).
		std::string blocker = "the path to the device could not be checked";
		int certain_for = 0;
		for (int i = 0; i < 60 && !failed_; ++i) {
			bool certain = false;
			PathFacts now = facts();
			blocker = dop_blocker(now, dop_trust_virtual_, &certain);
			{
				std::lock_guard lock(text_mutex_);
				dsd_refused_by_ = now.target_id;
			}
			if (blocker.empty()) {
				// Once more, with the loop held: what was so a moment ago may be otherwise, and
				// check_dop() watches only from here on.
				if (before_dop_) before_dop_();
				pw_thread_loop_lock(loop_);
				now = facts();
				blocker = dop_blocker(now, dop_trust_virtual_, &certain);
				if (blocker.empty() && !failed_) {
					dop_blocked_since_ms_ = 0;
					dop_lead_in_ = carrier_.rate / 4;
					dop_armed_ = true;
					dop_ok_ = true;
					const timespec every{0, 200'000'000};
					pw_loop_update_timer(pw_thread_loop_get_loop(loop_), dop_timer_, const_cast<timespec*>(&every), const_cast<timespec*>(&every), false);
				}
				pw_thread_loop_unlock(loop_);
				if (blocker.empty()) break;
			}
			if (dop_for_another(now)) break;
			certain_for = certain ? certain_for + 1 : 0;
			if (certain_for >= 10) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		if (failed_) blocker = last_error();
		if (!blocker.empty()) {
			if (error) *error = blocker;
			close();
			return false;
		}
	}
	if (transport == Transport::NativeDsd && !failed_) {
		// And check_link() over where it leads.
		pw_thread_loop_lock(loop_);
		dsd_linked_ = true;
		const timespec every{0, 200'000'000};
		pw_loop_update_timer(pw_thread_loop_get_loop(loop_), dop_timer_, const_cast<timespec*>(&every), const_cast<timespec*>(&every), false);
		pw_thread_loop_unlock(loop_);
	}
	if (failed_) {
		std::string msg = last_error();
		if (transport == Transport::NativeDsd && msg.find("target") != std::string::npos) {
			// Say what stands in the way if it can be told: an output that has no DSD (at this rate),
			// or another program on an output that has. DSD needs the output to itself.
			const DeviceCaps& out = last_caps_;
			const std::string name = !out.name.empty() ? out.name : !target_.empty() ? target_ : "the output";
			std::vector<std::string> users;
			if (watch_ && !out.id.empty()) {
				pw_thread_loop_lock(loop_);
				users = watch_->users_of(out.id);
				pw_thread_loop_unlock(loop_);
			}
			const bool takes_it = std::find(out.dsd_rates.begin(), out.dsd_rates.end(), fmt.rate) != out.dsd_rates.end();
			if (!out.id.empty() && !out.rates.empty() && !takes_it) {
				msg = name + " does not take DSD" + std::to_string(dsd_multiple(fmt.rate)) + " as DSD";
			} else if (!users.empty()) {
				std::string who;
				for (size_t i = 0; i < users.size(); ++i) who += (i == 0 ? "" : i + 1 == users.size() ? " and " : ", ") + users[i];
				msg = "native DSD needs " + name + " to itself, and " + who + (users.size() == 1 ? " has" : " have") + " a stream open on it";
			} else if (!target_.empty()) {
				msg += " — the chosen output (" + target_ + ") cannot take native DSD right now";
			} else {
				msg += " — no free native-DSD output. Something else is connected to the DAC (another app "
				       "playing or holding a stream open, an EQ filter), or the output does not support DSD";
			}
		}
		if (error) *error = msg;
		close();
		return false;
	}
	return true;
}

// PCM that is playing right now is faded out (15 ms) before it is cut; the wait covers the fade and
// the cycle or two it takes to get its turn. False if there is nothing to fade.
bool PwOutput::soft_cut() {
	if (!stream_ || transport_ != Transport::Pcm || failed_.load() || paused_ || !started_.load() || rpos_.load() >= wpos_.load()) return false;
	volume_.fade_out();
	for (int i = 0; i < 50 && !volume_.silent(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	// The buffer with the fade in it is handed to the sound system in pieces. When we are asked for
	// the next one, all of it has gone: only then may the stream be cut.
	const uint32_t seen = cycles_.load();
	for (int i = 0; i < 60 && cycles_.load() == seen; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	return true;
}

void PwOutput::begin_softly() {
	if (stream_ && transport_ == Transport::Pcm) volume_.fade_in();
}

void PwOutput::close() {
	if (!stream_) return;
	soft_cut();          // the listener stopped or went elsewhere in mid-music: no click
	closing_ = true;
	dop_ok_ = false;
	pw_thread_loop_lock(loop_);
	if (pause_timer_) pw_loop_update_timer(pw_thread_loop_get_loop(loop_), pause_timer_, nullptr, nullptr, false);
	if (dop_timer_) pw_loop_update_timer(pw_thread_loop_get_loop(loop_), dop_timer_, nullptr, nullptr, false);
	watch_.reset();   // its proxies belong to the stream's connection: they go first
	pw_stream_destroy(stream_);
	stream_ = nullptr;
	pw_thread_loop_unlock(loop_);
	where_->left();
}

// The converter PipeWire puts into a stream notes "my properties changed" when it starts (it has
// set its volumes, to what they were) and says so only with the next thing it has to say. Left
// alone, that is when the output goes: its clock changes, and the note goes out while the session
// manager fits the stream's ports to the output that takes its place. WirePlumber takes any such
// note in that moment for "the ports are there", links the ports of before, which are about to
// go, and tries no more: a stream that moved to an output of another channel count was linked to
// nothing, and "the output stopped taking audio" after eight seconds (seen with WirePlumber
// 0.5.13, every time; pw-play sets its volume as it starts, which sends the note then). So the
// note is sent at once, by properties with nothing in them: no volume is touched.
void PwOutput::said_props_are_as_they_were() {
	uint8_t pod_buf[64];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof pod_buf);
	spa_pod_frame frame;
	spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	pw_stream_set_param(stream_, SPA_PARAM_Props, static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame)));
}

void PwOutput::state_changed(int state, const char* error) {
	if (state == PW_STREAM_STATE_ERROR) {
		std::string text = error ? error : "stream error";
		// The session manager's words for "the output this stream was tied to has gone".
		if (negotiated_ && !target_.empty() && text.find("target not found") != std::string::npos)
			text = "the chosen output (" + target_ + ") is no longer there (unplugged or switched off?)";
		set_error(text);
		failed_ = true;
	} else if (state == PW_STREAM_STATE_UNCONNECTED && negotiated_ && !closing_) {
		if (!failed_) set_error("the connection to the sound system was lost");   // keep an error that came first
		failed_ = true;
	} else if ((state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) && watch_ && stream_) {
		watch_->set_own_node(pw_stream_get_node_id(stream_));
		if (state == PW_STREAM_STATE_STREAMING && transport_ != Transport::NativeDsd) said_props_are_as_they_were();
	}
	pw_thread_loop_signal(loop_, false);
}

// The stream is given the clock it runs by as soon as another node takes the lead, also when that
// happens in mid-music at one and the same rate, of which the nodes' properties say nothing. The
// memory is the stream's until it is given another (on this thread), and a node keeps its number
// and the name of its clock for as long as it leads.
void PwOutput::io_changed(uint32_t id, const void* area, uint32_t size) {
	if (id != SPA_IO_Position || !stream_) return;
	const auto* position = static_cast<const spa_io_position*>(area);
	const bool given = position && size >= sizeof(spa_io_position);
	leader_ = given ? position->clock.id : SPA_ID_INVALID;
	leader_clock_ = given ? std::string(position->clock.name, strnlen(position->clock.name, sizeof position->clock.name)) : std::string();
	if (!watch_) return;
	watch_->set_own_node(pw_stream_get_node_id(stream_));
	watch_->set_leader(leader_, leader_clock_);
}

void PwOutput::graph_changed() {
	// A default stream can move without failing. Node ids can be reused and
	// descriptions can match. Keep the last known serial across a missing link.
	if (watch_ && target_.empty() && transport_ == Transport::Pcm) {
		if (const uint64_t sink = watch_->sink_serial()) {
			if (last_sink_ && sink != last_sink_) {
				moved_ = true;
				if (started_.load() && !paused_.load() && rpos_.load() > 0) route_changed_ = true;
			}
			last_sink_ = sink;
		}
	}
	// Which device "the default output" is; and DSD over PCM is allowed for this one, if none was named.
	if (watch_ && target_.empty() && watch_->sink_serial()) {
		const std::string sink = watch_->sink_name();
		where_->leads_to({sink, watch_->sink_description()}, allow_dop_ || dop_only_);
		std::lock_guard lock(text_mutex_);
		if (transport_ == Transport::Pcm && dsd_refused_ && dsd_refused_by_.empty()) dsd_refused_by_ = sink;
	}
	// The volume stage brings the samples to the bits the device takes; the sound system itself
	// carries 24 exactly, so more than that is of no use here.
	if (transport_ == Transport::Pcm) {
		const PathFacts f = facts();
		// A device that takes float makes nothing to reduce (its grid while the stage works is the carry).
		volume_.set_device_bits(f.have_device_format && !f.device_is_dsd && !f.device_format.starts_with("F") && f.device_bits ? f.device_bits : 0u);
	}
	check_link();
}

// Native DSD to the default output whose link has gone for good is given up, and the player opens it again at the place
// heard: as DSD where the new default takes it, else as PCM.
void PwOutput::check_link() {
	if (transport_ == Transport::NativeDsd && target_.empty() && watch_ && dsd_linked_ && !relayout_.load() && !failed_ &&
	    lost_link_.given_up(watch_->linked(), !paused_.load() && stream_active_, now_ms())) {
		set_error("the default output is another one now, which does not take this DSD");
		moved_ = true;                                     // what the output before could do says nothing of this one
		relayout_ = true;
		failed_ = true;
		pw_thread_loop_signal(loop_, false);
	}
	check_dop();
}

// While DoP is in service: may the words go out? Anything that would touch the samples stops them at
// once (the real-time thread then sends plain silence and leaves the queue alone). What follows
// depends on how long the reason stands; see the notes at dop_ok_ in the header.
void PwOutput::check_dop() {
	if (transport_ != Transport::Dop || !dop_armed_.load() || dop_lost_.load()) return;
	bool final_answer = false;
	const PathFacts path = facts();
	const std::string blocker = dop_blocker(path, dop_trust_virtual_, &final_answer);
	if (blocker.empty()) {
		dop_blocked_since_ms_ = 0;
		if (!dop_ok_.load()) {
			dop_lead_in_ = carrier_.rate / 4;          // the DAC has seen plain silence meanwhile
			dop_ok_ = true;
		}
		return;
	}
	dop_ok_ = false;
	if (paused_) {
		// Nothing is playing. A device that was closed because of the pause has no format to check,
		// and another program may come and go: what counts is the path when playback resumes.
		dop_blocked_since_ms_ = 0;
		return;
	}
	const int64_t now = now_ms();
	if (dop_blocked_since_ms_ == 0) dop_blocked_since_ms_ = now;
	if (!dop_for_another(path) && now - dop_blocked_since_ms_ < (final_answer ? 500 : 3000)) return;
	// Give the stream up; the player reopens the output and the audio goes out another way.
	set_error("DSD over PCM had to stop: " + blocker);
	if (dop_for_another(path)) moved_ = true;   // what the output before could do says nothing of this one
	dop_lost_ = true;
	failed_ = true;
}

PathFacts PwOutput::facts() const {
	PathFacts f;
	f.stream = carrier_;
	f.transport = transport_ == Transport::NativeDsd ? PathFacts::Transport::NativeDsd
	            : transport_ == Transport::Dop ? PathFacts::Transport::Dop : PathFacts::Transport::Pcm;
	{
		std::lock_guard lock(text_mutex_);
		f.dsd_layout = device_layout_;
	}
	f.graph_rate = graph_rate_.load();
	if (watch_) watch_->fill(f);
	if (transport_ == Transport::Dop) {
		f.dop_tied = true;
		f.dop_for = target_.empty() ? where_->dop_for().id : f.target_serial && target_ == std::to_string(f.target_serial) ? f.target_id : target_;
	}
	if (transport_ == Transport::Pcm) {
		f.own_gain = volume_.gain();
		f.own_bits = volume_.working_bits();
		f.own_shaped = volume_.working_shaped();
		f.own_reduces = volume_.reducing();
	}
	return f;
}

bool PwOutput::set_gain(double linear) {
	gain_ = linear;
	if (!stream_) return true;                         // it is there for the stream to come
	if (transport_ != Transport::Pcm) return linear == 1.0;
	volume_.set_gain(linear);
	return true;
}

void PwOutput::param_changed(uint32_t id, const spa_pod* param) {
	if (!param || id != SPA_PARAM_Format) return;
	uint32_t mtype = 0, msub = 0;
	if (spa_format_parse(param, &mtype, &msub) < 0 || mtype != SPA_MEDIA_TYPE_audio) return;
	if (msub == SPA_MEDIA_SUBTYPE_dsd) {
		spa_audio_info_dsd info{};
		spa_format_audio_dsd_parse(param, &info);
		const bool lsb = info.bitorder == SPA_PARAM_BITORDER_lsb;
		if (negotiated_.load() && dsd_layout_differs(layout_interleave_, layout_lsb_, info.interleave, lsb)) {
			// Linked anew to a device that takes DSD another way (the default output moved to
			// another DAC): what waits in the buffer was packed for the one before and would be
			// noise there. Silence goes out, and the player opens the stream again at the place
			// heard.
			set_error("the output now takes DSD another way (" + dsd_layout_name(layout_interleave_ ? layout_interleave_ : 1, layout_lsb_) + " before, " +
			          dsd_layout_name(info.interleave ? info.interleave : 1, lsb) + " now)");
			relayout_ = true;
			failed_ = true;
			pw_thread_loop_signal(loop_, false);
			return;
		}
		layout_interleave_ = info.interleave;
		layout_lsb_ = lsb;
		packer_.configure(fmt_.channels, info.interleave, lsb);
		stride_ = packer_.stride();
		silence_ = lsb ? kBitReverse[0x69] : 0x69;
		std::lock_guard lock(text_mutex_);
		device_layout_ = dsd_layout_name(info.interleave ? info.interleave : 1, lsb);
	} else {
		stride_ = carrier_.frame_bytes();   // for DoP: one 32-bit word per channel
		silence_ = 0;
	}
	uint8_t pod_buf[512];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof pod_buf);
	const int stride = (int)stride_;
	const spa_pod* params[1];
	params[0] = (const spa_pod*)spa_pod_builder_add_object(&b,
		SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
		SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 64),
		SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
		SPA_PARAM_BUFFERS_size, SPA_POD_CHOICE_RANGE_Int(stride * 4096, stride * 64, INT32_MAX),
		SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride));
	pw_stream_update_params(stream_, params, 1);
	negotiated_ = true;
	pw_thread_loop_signal(loop_, false);
}

int64_t pw_playback_delay_us(const pw_time& t, uint32_t stream_rate, bool native_dsd, uint32_t frames) {
	// The path delay uses graph ticks. The queue and the raw audio
	// converter use stream frames, even when the graph runs at another rate.
	double delay = t.rate.denom ? (double)std::max<int64_t>(t.delay, 0) * t.rate.num / t.rate.denom : 0;
	if (stream_rate) {
		delay += ((double)t.queued + frames) / stream_rate;
		if (!native_dsd) delay += (double)t.buffered / stream_rate;
	}
	return (int64_t)(delay * 1e6);
}

void PwOutput::process() {
	pw_buffer* b = pw_stream_dequeue_buffer(stream_);
	if (!b) return;
	spa_data& d = b->buffer->datas[0];
	auto* dst = static_cast<uint8_t*>(d.data);
	if (!dst || stride_ == 0) {
		b->size = 0;
		pw_stream_queue_buffer(stream_, b);
		return;
	}
	if (discard_req_.load(std::memory_order_acquire)) {
		rpos_.store(wpos_.load(std::memory_order_acquire), std::memory_order_release);
		discard_req_.store(false, std::memory_order_release);
	}
	size_t want = d.maxsize - d.maxsize % stride_;
	if (b->requested) want = std::min<size_t>(want, (size_t)b->requested * stride_);
	// The rate the graph runs at in this cycle.
	uint32_t graph_rate = 0;
	pw_time t{};
	if (pw_stream_get_time_n(stream_, &t, sizeof t) == 0 && t.rate.denom) {
		graph_rate = t.rate.denom;
		graph_rate_.store(graph_rate, std::memory_order_relaxed);
	}
	const bool dop = transport_ == Transport::Dop;
	// DoP cannot survive resampling: no words in a cycle that does not run at the carrier's rate,
	// whatever check_dop() has seen so far.
	const bool dop_ok = dop && dop_ok_.load(std::memory_order_acquire) && graph_rate == carrier_.rate;
	// Paused: silence goes out and the queue stays as it is.
	const bool hold = hold_.load(std::memory_order_acquire);
	// DoP starts (and resumes) with a quarter of a second of DSD silence: a DAC needs a moment to see
	// the markers and switch to DSD, and the music must not be what it switches on.
	size_t lead = 0;
	if (dop_ok && !hold) {
		const uint32_t left = dop_lead_in_.load(std::memory_order_relaxed);
		if (left) {
			const uint32_t frames = (uint32_t)std::min<size_t>(left, want / stride_);
			dop_lead_in_.fetch_sub(frames, std::memory_order_relaxed);
			lead = (size_t)frames * stride_;
		}
	}
	const uint64_t r = rpos_.load(std::memory_order_relaxed);
	const uint64_t w = wpos_.load(std::memory_order_acquire);
	// DoP that may not be sent leaves the queue alone as well: the player then carries on, in
	// another form, exactly where the DoP words stopped.
	const bool can_read = !hold && (!dop || dop_ok) && !relayout_.load(std::memory_order_acquire);
	size_t take = can_read ? std::min<size_t>((size_t)(w - r), want - lead) : 0;
	take -= take % stride_;
	if (take > 0) {
		const size_t at = (size_t)(r % ring_.size());
		const size_t first = std::min(take, ring_.size() - at);
		std::memcpy(dst + lead, ring_.data() + at, first);
		std::memcpy(dst + lead + first, ring_.data(), take - first);
		// pw_time describes the start of this buffer. Count through the last
		// audio frame, excluding trailing silence. Publish before the ring can
		// appear empty and keep this delay across subsequent silent cycles.
		if (graph_rate) {
			const auto frames = (uint32_t)((lead + take) / stride_);
			const auto delay = pw_playback_delay_us(t, carrier_rate_for_delay(), transport_ == Transport::NativeDsd, frames);
			device_delay_us_.store(delay, std::memory_order_relaxed);
		}
		rpos_.store(r + take, std::memory_order_release);
	}
	// The listener's volume, on what leaves now (PCM only; DSD has none). At full volume this does nothing.
	if (take > 0 && transport_ == Transport::Pcm) volume_.process(dst, take / stride_);
	// Paused in mid-music: what would come next is heard once more as it fades out. The read position
	// stays, so the same audio is played again, fading in, when the pause ends.
	if (!hold) pause_peek_ = 0;
	if (hold && transport_ == Transport::Pcm && pause_preview_.load(std::memory_order_relaxed) && !volume_.silent()) {
		const size_t waiting = (size_t)(w - r);
		size_t preview = std::min(waiting > pause_peek_ ? waiting - pause_peek_ : 0, want);
		preview -= preview % stride_;
		if (preview > 0) {
			const size_t at = (size_t)((r + pause_peek_) % ring_.size());
			const size_t first = std::min(preview, ring_.size() - at);
			std::memcpy(dst, ring_.data() + at, first);
			std::memcpy(dst + first, ring_.data(), preview - first);
			pause_peek_ += preview;
			volume_.process(dst, preview / stride_);
			take = preview;      // for the filling with silence below; nothing was taken from the queue
		}
	}
	// Silence while waiting for a new DSD layout is deliberate, just like a pause.
	if (can_read && lead + take < want && started_.load(std::memory_order_relaxed) &&
	    !draining_.load(std::memory_order_relaxed)) {
		underruns_.fetch_add(1, std::memory_order_relaxed);
		starved_bytes_.fetch_add(want - lead - take, std::memory_order_relaxed);
	}
	if (dop) {
		if (!dop_ok) {
			// The path is not (or no longer) verified: plain PCM silence, no DoP words.
			std::memset(dst, 0, want);
		} else {
			// Where there is no audio (the lead-in, an empty buffer), DSD silence in DoP form keeps
			// the DAC in DSD mode.
			for (size_t i = 0; i < want; i += 4) {
				if (i == lead && take > 0) {
					i += take - 4;
					continue;
				}
				dst[i] = 0;
				dst[i + 1] = 0x69;
				dst[i + 2] = 0x69;
			}
			// The marker alternates from frame to frame without a break, whatever was sent before.
			const size_t words = stride_ / 4;
			for (size_t f = 0; f < want / stride_; ++f) {
				const uint8_t marker = (dop_frames_++ & 1) ? 0xFA : 0x05;
				uint8_t* frame = dst + f * stride_;
				for (size_t c = 0; c < words; ++c) frame[c * 4 + 3] = marker;
			}
		}
	} else if (take < want) {
		std::memset(dst + take, silence_, want - take);   // lead is 0 here
	}
	d.chunk->offset = 0;
	d.chunk->stride = (int32_t)stride_;
	d.chunk->size = (uint32_t)want;
	b->size = want / stride_;   // pw_time.queued sums this field across pending buffers
	pw_stream_queue_buffer(stream_, b);

	cycles_.fetch_add(1, std::memory_order_relaxed);
}

bool PwOutput::push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	StallWatch runs;               // whether audio goes on being taken while we wait here
	while (bytes > 0) {
		if (abort.load() || failed_.load()) return false;
		const uint64_t w = wpos_.load(std::memory_order_relaxed);
		const uint64_t r = rpos_.load(std::memory_order_acquire);
		const size_t filled = (size_t)(w - r);
		size_t space = filled >= fill_limit_ ? 0 : fill_limit_ - filled;
		space -= space % stride_;
		if (space == 0) {
			// The buffer is full and nothing of it has been taken for eight seconds: the device is gone, the
			// stream was unlinked, or it is asked for audio and may send none of it (DSD over PCM on a way that is
			// broken and mended again and again). Say so instead of waiting for ever.
			if (runs.stalled(!paused_, r, now_ms(), 8000)) {
				set_error("the output stopped taking audio (was the device unplugged or switched off?)");
				failed_ = true;
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		const size_t n = std::min(space, bytes);
		const size_t at = (size_t)(w % ring_.size());
		const size_t first = std::min(n, ring_.size() - at);
		std::memcpy(ring_.data() + at, data, first);
		std::memcpy(ring_.data(), data + first, n - first);
		wpos_.store(w + n, std::memory_order_release);
		data += n;
		bytes -= n;
		started_.store(true, std::memory_order_relaxed);
	}
	return true;
}

// Puts audio into the ring without waiting, if it fits.
bool PwOutput::push_now(const uint8_t* data, size_t n) {
	const uint64_t w = wpos_.load(std::memory_order_relaxed);
	const uint64_t r = rpos_.load(std::memory_order_acquire);
	if (ring_.size() - (size_t)(w - r) < n) return false;
	const size_t at = (size_t)(w % ring_.size());
	const size_t first = std::min(n, ring_.size() - at);
	std::memcpy(ring_.data() + at, data, first);
	std::memcpy(ring_.data(), data + first, n - first);
	wpos_.store(w + n, std::memory_order_release);
	return true;
}

bool PwOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	if (!stream_ || failed_) return false;
	draining_ = false;
	if (transport_ == Transport::Pcm) {
		if (fmt_.pcm != PcmFormat::S16) return push(data, bytes, abort);
		// 16 bits into the top of 32-bit samples; half a sample waits in carry_.
		carry_.insert(carry_.end(), data, data + bytes);
		const size_t whole = carry_.size() - carry_.size() % 2;
		if (whole == 0) return true;
		scratch_.resize(whole * 2);
		for (size_t i = 0; i < whole; i += 2) {
			scratch_[i * 2] = 0;
			scratch_[i * 2 + 1] = 0;
			scratch_[i * 2 + 2] = carry_[i];
			scratch_[i * 2 + 3] = carry_[i + 1];
		}
		carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
		return push(scratch_.data(), whole * 2, abort);
	}
	if (transport_ == Transport::Dop) {
		// Two DSD bytes per channel make one DoP word; a partial pair waits in carry_. The marker
		// bytes are set when the words go out (see process()).
		const size_t pair = 2 * (size_t)fmt_.channels;
		carry_.insert(carry_.end(), data, data + bytes);
		const size_t whole = carry_.size() - carry_.size() % pair;
		if (whole == 0) return true;
		scratch_.resize(whole * 2);
		dop_packer_.pack(carry_.data(), scratch_.data(), whole);
		carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
		return push(scratch_.data(), whole * 2, abort);
	}
	// DSD: complete groups are packed into the device layout; a partial group waits in carry_.
	const size_t stride = packer_.stride();
	carry_.insert(carry_.end(), data, data + bytes);
	const size_t whole = carry_.size() - carry_.size() % stride;
	if (whole == 0) return true;
	scratch_.resize(whole);
	packer_.pack(carry_.data(), scratch_.data(), whole);
	carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
	return push(scratch_.data(), whole, abort);
}

void PwOutput::finish() {
	if (!stream_) return;
	if (transport_ != Transport::Pcm && !carry_.empty()) {
		// Complete the last group for the device with DSD silence. This must not wait (the stream may
		// be paused with a full buffer), so it goes straight into the ring if there is room, and is
		// dropped otherwise: it is less than one group, a few microseconds.
		const size_t group = transport_ == Transport::Dop ? 2 * (size_t)fmt_.channels : packer_.stride();
		carry_.resize(carry_.size() + (group - carry_.size() % group) % group, fmt_.silence_byte());
		if (transport_ == Transport::Dop) {
			scratch_.resize(carry_.size() * 2);
			dop_packer_.pack(carry_.data(), scratch_.data(), carry_.size());
		} else {
			scratch_.resize(carry_.size());
			packer_.pack(carry_.data(), scratch_.data(), carry_.size());
		}
		carry_.clear();
		push_now(scratch_.data(), scratch_.size());
	}
	draining_ = true;
	empty_seen_ = false;
	plays_out_.begin_again();
}

bool PwOutput::finished() const {
	if (!stream_ || failed_.load()) return true;
	// A write cancels the previous drain. A whole short block can leave the
	// ring between polls, so an empty ring alone cannot identify that end.
	if (!draining_.load()) return false;
	const uint64_t r = rpos_.load();
	if (r < wpos_.load()) {
		empty_seen_ = false;
		// What is left plays out, and the sound system takes nothing of it for eight seconds while
		// nothing is paused: the device is gone or the stream was unlinked, as push() says of a
		// full buffer. At the end of a stream nothing else would notice.
		if (plays_out_.stalled(!paused_.load(), r, now_ms(), 8000)) {
			auto* self = const_cast<PwOutput*>(this);
			self->set_error("the output stopped taking audio (was the device unplugged or switched off?)");
			self->failed_ = true;
			return true;
		}
		return false;
	}
	// Our buffer is empty: the last sample has left. The device plays it after the delay the sound
	// system reports for this path (the cycle in progress and the device's own buffer). Wait that
	// long and a little more, and never less than 150 ms (a USB DAC reports 4 to 8 ms here; a
	// Bluetooth or network device far more).
	const auto now = std::chrono::steady_clock::now();
	if (!empty_seen_) {
		empty_seen_ = true;
		empty_since_ = now;
	}
	const int64_t delay_us = device_delay_us_.load(std::memory_order_relaxed);
	const int64_t wait_us = std::clamp<int64_t>(delay_us + 50'000, 150'000, 3'000'000);
	return now - empty_since_ >= std::chrono::microseconds(wait_us);
}

OutputPath PwOutput::path() const { return describe_path(facts()); }

bool PwOutput::needs_layout_update() const {
	if (!moved_) return false;
	const PathFacts f = facts();
	if (!f.have_device_format || !f.device_channels || f.device_channels > kMaxChannels) return false;
	if (f.device_channels != carrier_.channels) return true;
	// Unnamed ports alone are no reason to interrupt gapless playback.
	const auto speakers = carrier_.speakers();
	for (uint32_t i = 0; i < f.device_channels; ++i)
		if (speakers[i] == Channel::Unknown || f.device_layout[i] == Channel::Unknown) return false;
	return !same_speakers(speakers, f.device_layout, f.device_channels);
}

bool PwOutput::takes_dsd_again() const {
	const std::string now = where_->now().id;
	std::lock_guard lock(text_mutex_);
	return dsd_refused_ && !dsd_refused_by_.empty() && !now.empty() && now != dsd_refused_by_;
}

DeviceCaps PwOutput::capabilities() const {
	// Asked at every stream the player opens, and more than once for one. Each asking is a
	// PipeWire client of its own (a few hundredths of a second, three seconds where the sound
	// system does not answer). A move can invalidate even a recent answer.
	const auto now = std::chrono::steady_clock::now();
	if (!moved_ && caps_asked_ != std::chrono::steady_clock::time_point{} && now - caps_asked_ < std::chrono::seconds(2)) return last_caps_;
	last_caps_ = find_pipewire_output(target_);
	caps_asked_ = now;
	return last_caps_;
}

uint32_t PwOutput::carrier_rate_for_delay() const {
	if (transport_ != Transport::NativeDsd) return carrier_.rate;
	return stride_ ? (uint32_t)(ring_per_second() / (double)stride_) : 0;
}

double PwOutput::starved_seconds() const {
	// Counted in what the device gets: stride_ bytes per frame.
	const double per_second = transport_ == Transport::NativeDsd ? ring_per_second() : (double)carrier_.rate * (double)stride_;
	return per_second > 0 ? (double)starved_bytes_.load() / per_second : 0.0;
}

void PwOutput::discard() {
	carry_.clear();
	if (!stream_) return;
	soft_cut();         // what plays now ends with a fade, not a step
	pause_preview_ = false;
	started_ = false;   // the empty queue that follows is the listener's doing, not a starved output
	volume_.settle();
	// While the stream runs, the real-time thread owns the read position and has to move it itself.
	pw_thread_loop_lock(loop_);
	const bool running = stream_active_;
	pw_thread_loop_unlock(loop_);
	if (!running) {
		rpos_.store(wpos_.load());
	} else {
		discard_req_.store(true, std::memory_order_release);
		for (int i = 0; i < 40 && discard_req_.load(std::memory_order_acquire); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		if (discard_req_.exchange(false)) rpos_.store(wpos_.load());
	}
	pw_thread_loop_lock(loop_);
	pw_stream_flush(stream_, false);
	pw_thread_loop_unlock(loop_);
	volume_.fade_reset();   // what is written next starts at full level, unless begin_softly() follows
}

void PwOutput::set_paused(bool paused) {
	if (!stream_) return;
	paused_ = paused;
	pw_loop* loop = pw_thread_loop_get_loop(loop_);
	pw_thread_loop_lock(loop_);
	if (paused) {
		// PCM in mid-flow fades out (see process()); everything else stops as it is.
		if (transport_ == Transport::Pcm && started_.load() && rpos_.load() < wpos_.load()) {
			volume_.fade_out();
			pause_preview_ = true;
		}
		hold_ = true;
		// PCM and native DSD: the stream is switched off after half a second, which lets the device
		// rest. DoP keeps running for ten minutes and sends DSD silence in DoP form: a DAC that stops
		// seeing the markers switches back to PCM, which can click and delays the resume.
		const timespec off_after{transport_ == Transport::Dop ? 600 : 0, transport_ == Transport::Dop ? 0 : 500'000'000};
		pw_loop_update_timer(loop, pause_timer_, const_cast<timespec*>(&off_after), nullptr, false);
	} else {
		pw_loop_update_timer(loop, pause_timer_, nullptr, nullptr, false);
		volume_.settle();                              // a volume set during the pause is there at once
		if (pause_preview_.exchange(false)) volume_.fade_in();   // what faded out comes back the same way
		if (!stream_active_) {
			dop_lead_in_ = carrier_.rate / 4;          // the DAC has seen plain silence meanwhile
			pw_stream_set_active(stream_, true);
			stream_active_ = true;
		}
		hold_ = false;
		check_dop();                                   // what came up during the pause counts from now
	}
	pw_thread_loop_unlock(loop_);
}

// Some time into a pause: what was on its way to the device has long played. Switch the stream off.
void PwOutput::pause_timer_fired() {
	if (!stream_ || !paused_ || !stream_active_) return;
	pw_stream_set_active(stream_, false);
	stream_active_ = false;
}

}  // namespace arietta
