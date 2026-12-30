// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// PipeWire playback stream.
//  PCM: offered at the track's own rate and sample format, and the stream asks the graph to run
//       at that rate (node.rate), so with nothing else playing the DAC gets the samples untouched.
//  DSD: offered as audio/dsd; WirePlumber links it in passthrough mode to a DSD-capable device.
//       We repack our canonical DSD into the layout the device negotiated (e.g. DSD_U32_BE).
//  DoP: if native DSD is refused and DoP is allowed, the DSD goes out inside 24-bit PCM at the DSD
//       rate / 16. That only works if nothing touches the samples, so the stream first runs silent
//       until the path is verified (pw_graph.h, signal_path.h), and DoP stops the moment it no
//       longer is.
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>

#include "engine/audio_format.h"
#include "engine/default_device.h"
#include "engine/dsd_util.h"
#include "engine/output.h"
#include "engine/stall_watch.h"
#include "engine/volume.h"
#include "engine/signal_path.h"

struct pw_thread_loop;
struct pw_stream;
struct pw_time;
struct spa_pod;

struct spa_source;

namespace arietta {

class PwGraphWatch;

// Time to the device through the last audio frame of the buffer being filled.
int64_t pw_playback_delay_us(const pw_time& time, uint32_t stream_rate, bool native_dsd, uint32_t frames);

// Native DSD to "the default output" that leads nowhere: the default has become a device without DSD, and the
// sound system links such a stream to nothing else. Whether it has been so for long enough to give it up: half a second
// of playing, counted anew with every link (a move to another DAC takes a moment) and after a pause.
class LostLink {
public:
	bool given_up(bool linked, bool playing, int64_t now_ms) {
		if (linked || !playing) since_ = 0;
		else if (since_ == 0) since_ = now_ms;
		return since_ != 0 && now_ms - since_ >= 500;
	}
	void clear() { since_ = 0; }
private:
	int64_t since_ = 0;                 // 0: linked, or paused
};

class PwOutput final : public Output {
public:
	explicit PwOutput(std::string target_node = {});
	~PwOutput() override;
	// Allow DSD over PCM when the device does not take native DSD. Only for DACs that understand DoP:
	// any other DAC plays the carrier as noise. Without a target the stream goes to the system's default
	// output, which may become another device at any time: the word holds for one of them alone, the
	// one named in what set_default_device() was given, or else the one the first stream leads to.
	void set_allow_dop(bool allow) { allow_dop_ = allow; }
	// Without a target: where this output says which device its stream leads to (default_device.h).
	void set_default_device(std::shared_ptr<DefaultDevice> device) {
		if (device) where_ = std::move(device);
	}
	// Do not try native DSD at all: DSD goes out as DoP or not at all.
	void set_dop_only(bool only) { dop_only_ = only; }
	// For tests against a silent virtual sink: accept a target that is not a sound device for DoP.
	void set_dop_trust_virtual(bool trust) { dop_trust_virtual_ = trust; }
	// For tests: called where the path has been found clean and DoP has not begun.
	void set_before_dop(std::function<void()> what) { before_dop_ = std::move(what); }
	PwOutput(const PwOutput&) = delete;
	PwOutput& operator=(const PwOutput&) = delete;

	// Create a stream for `fmt` and wait until it is linked and the format negotiated.
	// On failure returns false and a human-readable reason (e.g. the DAC is busy).
	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override { return stream_ != nullptr; }
	const AudioFormat& format() const override { return fmt_; }

	// Queue audio in the source layout (PCM frames / canonical DSD). Blocks while the buffer is full.
	// Returns false if `abort` became true or the stream failed.
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void finish() override;
	bool finished() const override;
	// Throw away queued audio (seek, skip).
	void discard() override;
	void set_paused(bool paused) override;

	double bytes_per_second() const override;          // of the format given to open()
	bool set_gain(double linear) override;
	void begin_softly() override;
	uint64_t written_bytes() const override { return given(wpos_.load()); }
	uint64_t played_bytes() const override { return given(rpos_.load()); }
	uint32_t graph_rate() const { return graph_rate_.load(); }      // frames/s the PipeWire graph runs at
	uint64_t underruns() const { return underruns_.load(); }
	double starved_seconds() const override;
	bool take_route_change() override { return route_changed_.exchange(false); }
	bool needs_layout_update() const override;
	bool takes_dsd_again() const override;
	DeviceCaps capabilities() const override;
	bool failed() const override { return failed_.load(); }
	std::string last_error() const override;
	bool can_retry() const override { return dop_lost_.load() || relayout_.load(); }
	OutputPath path() const override;

private:
	friend struct PwCallbacks;
	enum class Transport { Pcm, NativeDsd, Dop };
	bool open_stream(Transport transport, std::string* error);
	void process();                                  // PipeWire real-time thread
	void param_changed(uint32_t id, const spa_pod* param);
	void state_changed(int state, const char* error);
	void io_changed(uint32_t id, const void* area, uint32_t size);   // loop thread
	void said_props_are_as_they_were();              // loop thread: see pw_output.cpp
	void graph_changed();                            // loop thread: the facts around our stream changed
	void pause_timer_fired();                        // loop thread
	void check_link();                               // the same
	void check_dop();                                // loop thread, or with the loop locked
	bool push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort);
	bool push_now(const uint8_t* data, size_t bytes);
	PathFacts facts() const;
	// Frames per second of what goes to PipeWire, each stride_ bytes: PCM frames, or for native DSD
	// the groups of the device layout.
	uint32_t carrier_rate_for_delay() const;
	void set_error(const std::string& text);

	std::function<void()> before_dop_;
	std::string target_;
	mutable DeviceCaps last_caps_;      // what capabilities() last found: the output a stream goes to, and what it takes
	mutable std::chrono::steady_clock::time_point caps_asked_{};   // ... and when it asked
	pw_thread_loop* loop_ = nullptr;
	pw_stream* stream_ = nullptr;
	AudioFormat fmt_;                   // what the player hands us
	AudioFormat carrier_;               // what PipeWire gets: the same, or for DoP the PCM that carries it
	Transport transport_ = Transport::Pcm;
	bool allow_dop_ = false, dop_only_ = false, dop_trust_virtual_ = false;
	std::unique_ptr<PwGraphWatch> watch_;
	uint32_t leader_ = UINT32_MAX;      // loop thread: whose clock the stream runs by (PwGraphWatch::set_leader)
	std::string leader_clock_;
	uint64_t last_sink_ = 0;   // PipeWire loop only while connected
	std::atomic<bool> route_changed_{false};
	std::atomic<bool> moved_{false};   // persists after the notice, including moves during pause
	DsdPacker packer_;
	DopPacker dop_packer_;
	size_t stride_ = 0;                 // bytes per output frame (device layout)
	// The counts the player sees are bytes of the format it gave to open() (16-bit audio goes into
	// the ring as S32); DSD and DoP keep the ring's, since the player neither fades nor holds those.
	// Both count whole frames, so the conversion is exact.
	uint64_t given(uint64_t ring) const {
		if (transport_ != Transport::Pcm || stride_ == 0 || fmt_.frame_bytes() == stride_) return ring;
		return ring / stride_ * fmt_.frame_bytes();
	}
	double ring_per_second() const;     // what goes into the ring per second
	uint8_t silence_ = 0;               // silence byte in device layout
	std::vector<uint8_t> carry_;        // canonical DSD bytes waiting to complete a packed group
	VolumeKernel volume_;                 // the listener's volume, applied by the real-time thread
	std::atomic<double> gain_{1.0};        // what it is set to; kept for the streams that follow
	std::vector<uint8_t> scratch_;

	// Single-producer / single-consumer ring buffer (player thread writes, PipeWire RT thread reads).
	std::vector<uint8_t> ring_;
	std::atomic<uint64_t> wpos_{0}, rpos_{0};
	std::atomic<bool> discard_req_{false};
	size_t fill_limit_ = 0;             // keep ~2 s queued so track changes show up on time

	std::atomic<bool> negotiated_{false}, failed_{false}, paused_{false};
	// Pause in two steps. At once: the real-time thread sends silence and leaves the queue alone
	// (hold_), so that the audio already on its way to the device still plays. Half a second later
	// the stream is switched off, which lets the device rest. Switching it off at once threw away
	// what was on its way: a few milliseconds of music at every pause.
	std::atomic<bool> hold_{false};
	// A pause of PCM that was playing: the real-time thread lets the audio that would come next be
	// heard once more as it fades out. The queue keeps it; it is played again, fading in, at the end
	// of the pause. pause_peek_ counts what was shown that way (real-time thread only).
	std::atomic<bool> pause_preview_{false};
	std::atomic<uint32_t> cycles_{0};                // how often the real-time thread has handed audio over
	size_t pause_peek_ = 0;
	bool soft_cut();                                 // fade out what plays now and wait for it; false if nothing plays
	bool stream_active_ = true;         // guarded by the loop lock
	spa_source* pause_timer_ = nullptr;
	std::atomic<uint32_t> graph_rate_{0};
	// Delay through the last frame taken from the ring, in microseconds (-1 if unknown).
	std::atomic<int64_t> device_delay_us_{-1};
	std::atomic<uint64_t> underruns_{0};     // cycles in which audio was missing
	std::atomic<uint64_t> starved_bytes_{0}; // how much silence that came to
	std::atomic<bool> started_{false}, draining_{false};
	// finished(): when the buffer was first seen empty after finish()
	mutable bool empty_seen_ = false;
	mutable StallWatch plays_out_;      // finished(), with audio left: whether the read position moves on
	mutable std::chrono::steady_clock::time_point empty_since_{};
	// DoP: words are only sent while dop_ok_; before the path is verified, while it is in doubt and
	// after it is lost the stream carries plain PCM silence and the queue is left alone.
	// check_dop() looks at the path whenever the graph changes and five times a second. Anything in
	// the way takes dop_ok_ away at once. The stream is only given up (dop_lost_) when the reason has
	// stood for half a second (three seconds while checks are still open), and never during a pause:
	// a paused stream decides when it is resumed. If the path is clean again first, the words resume.
	std::atomic<bool> dop_ok_{false}, dop_armed_{false}, dop_lost_{false};
	// Native DSD: the way the device takes it as negotiated (DsdPacker), and whether a later link
	// asked for another way (the stream is then given up, as for DoP).
	int32_t layout_interleave_ = 0;
	bool layout_lsb_ = false;
	std::atomic<bool> relayout_{false};
	bool dsd_linked_ = false;           // it was opened and led somewhere
	LostLink lost_link_;                // guarded by the loop lock
	int64_t dop_blocked_since_ms_ = 0;  // guarded by the loop lock; 0 = nothing in the way
	spa_source* dop_timer_ = nullptr;
	uint64_t dop_frames_ = 0;           // real-time thread: frames sent, for the alternating marker
	std::atomic<uint32_t> dop_lead_in_{0};   // frames of DSD silence still to send before the audio
	std::atomic<bool> closing_{false};
	std::shared_ptr<DefaultDevice> where_ = std::make_shared<DefaultDevice>();   // never null
	mutable std::mutex text_mutex_;     // guards error_, device_layout_ and what follows them here
	// The device that would not have DSD when it was last asked (its node's name): known from the
	// attempt at DoP, else the one the stream opened instead leads to first.
	std::string dsd_refused_by_;
	bool dsd_refused_ = false;
	std::string error_;
	std::string device_layout_;         // native DSD: the layout the device asked for
};

}  // namespace arietta
