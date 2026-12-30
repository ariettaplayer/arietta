// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plays through an ASIO® driver on Windows: the interface a sound device's maker gives programs
// to the device alone, past Windows' own sound system (ASIO is a registered trademark of
// Steinberg Media Technologies GmbH). Its interface is Steinberg's (third_party/asiosdk, under
// the GPL version 3); the driver is loaded by its entry in the registry
// (HKLM\SOFTWARE\ASIO\<name>: a COM class), nothing of the SDK's host code is used.
//
// What goes out: PCM at the stream's rate in the driver's own sample type (integers of 16, 24 or
// 32 bits in either byte order, or with fewer bits at the bottom of 32; float of 32 or 64 bits),
// so 16- and 24-bit audio reach the driver as they are; native DSD where the driver takes it
// (ASIO's DSD mode, one bit a sample, the first in the top or the bottom bit of each byte); DSD
// over PCM where the listener says the DAC understands it. Two channels, on the device's first
// two outputs: ASIO names no loudspeakers (surround is mixed to stereo by the player, as for any
// device that offers two).
//
// One thread of its own loads the driver (a COM object, made in a single-threaded apartment as
// drivers expect) and does everything with it but the audio; the driver calls back from a thread
// of its own for each half of its double buffer, and the audio is taken there from a ring the
// player fills, the listener's volume and the fades applied as it leaves, as in the other
// outputs. A driver is had by one output at a time in a program (its callbacks carry nothing that
// says whose they are).
//
// Counts: in DSD mode ASIO counts single bits (its "samples"), eight to a byte: a buffer of 2048
// samples is 256 bytes of each channel. Everything here counts frames as the rest of Arietta
// does (for DSD a byte of each channel).
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/asio_samples.h"
#include "engine/audio_format.h"
#include "engine/device_caps.h"
#include "engine/dither.h"
#include "engine/dsd_util.h"
#include "engine/output.h"
#include "engine/signal_path.h"
#include "engine/output_ring.h"

namespace arietta {

// The ASIO drivers Windows has registered, by the name each is listed under.
struct AsioDriver {
	std::string name;      // the registry key's name: what selects it (--asio NAME)
	std::string clsid;     // its COM class, "{...}"
	std::string description;
};
std::vector<AsioDriver> asio_drivers(std::string* why = nullptr);

class AsioOutput final : public Output {
public:
	// `driver`: the name the driver is registered under (asio_drivers()).
	explicit AsioOutput(std::string driver);
	~AsioOutput() override;

	// DSD over PCM, for a DAC that understands it. Only for DACs that do.
	void set_allow_dop(bool allow) { allow_dop_ = allow; }
	void set_dop_only(bool only) { dop_only_ = only; }
	void set_dop_trust_virtual(bool trust) { dop_trust_virtual_ = trust; }   // tests only
	// Silence before the first audio whenever the device starts (alsa_output.h has the reason).
	// Below zero: none.
	void set_lead_in(double seconds) { lead_in_ = seconds; }

	bool accepts_double_pcm() const override { return true; }
	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override { return thread_.joinable(); }
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void finish() override;
	bool finished() const override;
	void discard() override;
	void set_paused(bool paused) override;
	double bytes_per_second() const override { return (double)rate_ * (double)given_frame(); }
	uint64_t written_bytes() const override { return given(wpos_.load()); }
	uint64_t played_bytes() const override;
	double starved_seconds() const override;
	DeviceCaps capabilities() const override;
	bool failed() const override { return failed_.load(); }
	std::string last_error() const override;
	bool can_retry() const override { return retry_.load(); }
	bool set_gain(double linear) override;
	void begin_softly() override;
	OutputPath path() const override;

	// From the driver's callbacks (asio_output.cpp); not for anybody else.
	void on_buffer(long index);
	void on_rate(double rate);
	long on_message(long selector, long value);

private:
	enum class Transport { Pcm, NativeDsd, Dop };
	void run(std::shared_ptr<struct AsioOpenRequest> request);   // the driver's thread
	void convert(const uint8_t* in, size_t bytes);                // what the player gives -> the ring's form, into scratch_
	bool push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort);
	void fill_idle(uint8_t* out, size_t frames);                  // silence in the ring's form
	void stamp_markers(uint8_t* out, size_t frames);              // DoP: the alternating marker
	void produce(uint8_t* out, size_t frames);                    // the callback's part: frames in the ring's form
	void finish_discard();
	void fail(const std::string& text, bool retry = false);

	std::string driver_;
	bool allow_dop_ = false, dop_only_ = false, dop_trust_virtual_ = false;
	double lead_in_ = -1;

	AudioFormat fmt_;
	Transport transport_ = Transport::Pcm;
	uint32_t rate_ = 0;               // frames a second of the stream to the device (DSD: bytes of a channel)
	bool ring_float_ = false;         // the ring holds floats (a driver of 32-bit floats), else 32-bit integers or DSD bytes
	size_t sample_bytes_ = 0, stride_ = 0, in_group_ = 0;
	size_t given_frame() const { return transport_ == Transport::Pcm ? fmt_.frame_bytes() : stride_; }
	uint64_t given(uint64_t ring) const { return stride_ == 0 || given_frame() == stride_ ? ring : ring / stride_ * given_frame(); }
	DopPacker dop_packer_;
	std::vector<uint8_t> carry_, scratch_, packed_;

	// The driver's double buffer (set up on its thread before it starts; read by the callback).
	void* driver_object_ = nullptr;           // IASIO*
	std::vector<AsioSample> types_;           // per channel
	std::vector<void*> buffers_;              // per channel: [2 * c] half 0, [2 * c + 1] half 1
	size_t buffer_frames_ = 0;
	std::atomic<size_t> latency_frames_{0};  // output latency the driver gives, in frames
	bool post_output_ = false;                // the driver wants outputReady() after each buffer
	std::vector<uint8_t> block_;              // the callback's frames in the ring's form

	// Single-producer / single-consumer ring (player thread writes, the callback reads).
	OutputRing ring_;
	std::atomic<uint64_t> wpos_{0}, rpos_{0};
	size_t fill_limit_ = 0;

	// The callback's state (only the callback touches these while the driver runs).
	enum class Cut { None, Pause, Discard } cut_ = Cut::None;
	size_t lead_frames_ = 0, lead_left_ = 0, peeked_ = 0, fade_frames_ = 0, head_start_ = 0;
	bool primed_ = false, held_faded_ = false;
	uint64_t idle_run_ = 0, dop_frames_ = 0;
	// Shared with the driver's thread and the player.
	std::atomic<bool> held_{false};
	std::atomic<int64_t> held_since_{0};
	std::atomic<bool> quiet_{true};           // nothing of the audio is still in the driver's hands
	std::atomic<int64_t> last_call_ms_{0};
	// Where playing stands, written by the callback at each buffer (a sequence count makes a
	// reader see one buffer's numbers together).
	std::atomic<uint32_t> place_seq_{0};
	std::atomic<uint64_t> place_rpos_{0};
	std::atomic<int64_t> place_pending_{0}, place_us_{0};

	std::thread thread_;
	void* wake_ = nullptr;                     // an event that wakes the driver's thread
	std::atomic<bool> quit_{false}, failed_{false}, retry_{false}, paused_{false}, discard_req_{false};
	std::atomic<uint64_t> discard_to_{0};
	std::atomic<bool> started_{false}, draining_{false}, running_{false};
	// A write can race the previous finish(). Only the position actually
	// checked by the device thread is known to have played out.
	std::atomic<uint64_t> drained_to_{UINT64_MAX};
	std::atomic<bool> latencies_changed_{false};
	// One lock-free value carries the latest driver request and its reason.
	// Zero means no request, a positive value is the new sample rate.
	static_assert(std::atomic<double>::is_always_lock_free);
	static constexpr double kLostClock = -1.0, kResetRequest = -2.0;
	std::atomic<double> reset_reason_{0.0};
	std::atomic<uint64_t> starved_bytes_{0};
	std::atomic<int64_t> last_fed_ms_{0};
	mutable std::mutex text_mutex_;
	std::string error_;
	PathFacts facts_;
	mutable DeviceCaps caps_;
	mutable bool have_caps_ = false;
	std::atomic<bool> rate_refused_{false};   // the last opening failed at its rate, of PCM
	VolumeKernel volume_;
	std::atomic<double> gain_{1.0};
};

// The ASIO drivers, with what each takes where it is said without loading it (nothing: loading a
// driver may take its device from another program). `ask`: load each and ask (the command line's
// --outputs, at a listener's request).
std::vector<DeviceCaps> list_asio_outputs(bool ask, std::string* why = nullptr);
// For a report about an output (output_report.h): what the driver says of itself and its device.
// It loads the driver and only asks: no rate is set, no mode changed, nothing played.
std::string asio_report(const std::string& driver);

}  // namespace arietta
