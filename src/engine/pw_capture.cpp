// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The monitor of a PipeWire sink, recorded (capture.h): what PipeWire hands the device, after
// whatever it mixes and converts and before the device's own volume. As 32-bit integers, which
// carry PipeWire's float mix of 24 bits exactly.
#include "engine/pw_capture.h"

#include <atomic>
#include <cerrno>
#include <ctime>
#include <mutex>

#include "engine/pw_channels.h"
#include "engine/pw_loop.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

namespace arietta {

// Until a time on the loop's own clock: pw_thread_loop_timed_wait counts whole seconds, and a
// round ends at every signal, so "thirty rounds" was thirty seconds where three were meant.
bool wait_on_loop(pw_thread_loop* loop, const std::function<bool()>& done, double seconds) {
	timespec until{};
	if (pw_thread_loop_get_time(loop, &until, (int64_t)(seconds * 1e9)) < 0) return done();
	while (!done())
		if (pw_thread_loop_timed_wait_full(loop, &until) == -ETIMEDOUT) return done();
	return true;
}

namespace {

void ensure_init() {
	static std::once_flag once;
	std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

}  // namespace

struct PwCapture::Inner {
	pw_thread_loop* loop = nullptr;
	pw_stream* stream = nullptr;
	spa_hook listener{};
	std::mutex mutex;
	Recording recording;
	size_t most = 0;                 // samples it may hold
	std::atomic<bool> streaming{false}, failed{false}, negotiated{false}, stopping{false};
	std::string error;

	static void on_state(void* data, pw_stream_state, pw_stream_state state, const char* error) {
		auto* in = static_cast<Inner*>(data);
		if (state == PW_STREAM_STATE_STREAMING) in->streaming = true;
		if (state == PW_STREAM_STATE_ERROR || (state == PW_STREAM_STATE_UNCONNECTED && !in->stopping)) {
			in->failed = true;
			std::lock_guard lock(in->mutex);
			if (in->error.empty()) in->error = error ? error : "PipeWire ended the recording";
		}
		pw_thread_loop_signal(in->loop, false);
	}
	static void on_param(void* data, uint32_t id, const spa_pod* param) {
		auto* in = static_cast<Inner*>(data);
		if (!param || id != SPA_PARAM_Format) return;
		spa_audio_info_raw info{};
		if (spa_format_audio_raw_parse(param, &info) < 0) return;
		std::lock_guard lock(in->mutex);
		if (info.format != SPA_AUDIO_FORMAT_S32_LE || info.rate != in->recording.rate || info.channels != in->recording.channels)
			in->error = "PipeWire gave the recording another format than it asked for";
		in->negotiated = true;
		pw_thread_loop_signal(in->loop, false);
	}
	static void on_process(void* data) {
		auto* in = static_cast<Inner*>(data);
		pw_buffer* b = pw_stream_dequeue_buffer(in->stream);
		if (!b) return;
		const spa_buffer* buf = b->buffer;
		if (buf->n_datas > 0 && buf->datas[0].data && buf->datas[0].chunk) {
			const spa_data& d = buf->datas[0];
			const uint32_t offset = std::min(d.chunk->offset, d.maxsize);
			const uint32_t size = std::min(d.chunk->size, d.maxsize - offset);
			const auto* from = reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(d.data) + offset);
			const size_t count = size / 4;
			std::lock_guard lock(in->mutex);
			const size_t room = in->most > in->recording.samples.size() ? in->most - in->recording.samples.size() : 0;
			const size_t n = std::min(count, room) / std::max<uint32_t>(in->recording.channels, 1) * std::max<uint32_t>(in->recording.channels, 1);
			// SPA_CHUNK_FLAG_CORRUPTED: what PipeWire could not fill is lost to the recording.
			in->recording.samples.insert(in->recording.samples.end(), from, from + n);
			if (n < count) in->recording.cut = true;
		}
		pw_stream_queue_buffer(in->stream, b);
	}
	static const pw_stream_events& events() {
		static const pw_stream_events ev = [] {
			pw_stream_events e{};
			e.version = PW_VERSION_STREAM_EVENTS;
			e.state_changed = &Inner::on_state;
			e.param_changed = &Inner::on_param;
			e.process = &Inner::on_process;
			return e;
		}();
		return ev;
	}
};

PwCapture::PwCapture(std::string sink, std::string name) : sink_(std::move(sink)), name_(std::move(name)), in_(std::make_unique<Inner>()) {
	ensure_init();
	in_->loop = new_thread_loop("arietta-capture");
	start_thread_loop(in_->loop);
}

PwCapture::~PwCapture() {
	stop();
	pw_thread_loop_stop(in_->loop);
	pw_thread_loop_destroy(in_->loop);
}

std::string PwCapture::name() const { return name_; }

bool PwCapture::start(uint32_t rate, uint32_t channels, const ChannelLayout& layout, double longest, std::string* error) {
	stop();
	{
		std::lock_guard lock(in_->mutex);
		in_->recording = {};
		in_->recording.rate = rate;
		in_->recording.channels = channels;
		in_->recording.layout = layout;
		in_->most = size_t(longest * rate) * channels;
		in_->recording.samples.reserve(std::min<size_t>(in_->most, size_t(rate) * channels * 6));
		in_->error.clear();
	}
	in_->streaming = in_->failed = in_->negotiated = in_->stopping = false;
	pw_thread_loop_lock(in_->loop);
	pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Production",
	                                         PW_KEY_APP_NAME, "Arietta", PW_KEY_NODE_NAME, "arietta-self-test", PW_KEY_NODE_DESCRIPTION,
	                                         "Arietta's self-test", PW_KEY_STREAM_CAPTURE_SINK, "true", nullptr);
	if (!sink_.empty()) {
		// The very output played to, and no other: never the default instead (see PwOutput).
		pw_properties_set(props, PW_KEY_TARGET_OBJECT, sink_.c_str());
		pw_properties_set(props, "node.dont-fallback", "true");
		pw_properties_set(props, "node.dont-move", "true");
	}
	// The same buffer size as the output asks for, so that the recording changes nothing of the
	// graph's timing; and it asks for no rate of its own.
	pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%u/%u", rate / 20, rate);
	in_->stream = pw_stream_new_simple(pw_thread_loop_get_loop(in_->loop), "Arietta self-test", props, &Inner::events(), in_.get());
	if (!in_->stream) {
		pw_thread_loop_unlock(in_->loop);
		if (error) *error = "cannot make a PipeWire stream to record with";
		return false;
	}
	uint8_t pod_buf[1024];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof pod_buf);
	spa_audio_info_raw info{};
	info.format = SPA_AUDIO_FORMAT_S32_LE;
	info.rate = rate;
	info.channels = channels;
	to_spa_positions(layout[0] == Channel::Unknown ? default_layout(channels) : layout, channels, info.position);
	const spa_pod* params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
	const auto flags = (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS);
	const int r = pw_stream_connect(in_->stream, PW_DIRECTION_INPUT, PW_ID_ANY, flags, params, 1);
	bool ok = r >= 0;
	std::string why = ok ? std::string() : std::string("cannot connect to PipeWire: ") + spa_strerror(r);
	// Until it records (it is linked to the monitor and audio flows), three seconds at most.
	if (ok) wait_on_loop(in_->loop, [this] { return in_->streaming || in_->failed; }, 3.0);
	pw_thread_loop_unlock(in_->loop);
	if (ok && !in_->streaming) {
		std::lock_guard lock(in_->mutex);
		why = in_->error.empty() ? "PipeWire did not begin to record " + name_ : in_->error;
		ok = false;
	}
	if (!ok) {
		stop();
		if (error) *error = why;
		return false;
	}
	return true;
}

Recording PwCapture::stop() {
	if (in_->stream) {
		pw_thread_loop_lock(in_->loop);
		in_->stopping = true;
		pw_stream_destroy(in_->stream);
		in_->stream = nullptr;
		pw_thread_loop_unlock(in_->loop);
	}
	std::lock_guard lock(in_->mutex);
	Recording out = std::move(in_->recording);
	if (!in_->error.empty() && out.error.empty()) out.error = in_->error;
	in_->recording = {};
	return out;
}

}  // namespace arietta
