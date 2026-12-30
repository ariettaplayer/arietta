// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plays through Windows' own sound layer, WASAPI, in either of its two ways:
//
//   Shared:    through Windows' audio engine, together with other programs. The engine runs at
//              the rate set for the device in Windows' sound settings and mixes in float, so the
//              stream is float (exact for 16- and 24-bit audio) at the stream's rate; where that is
//              not the engine's, Windows would resample, the path says so, and the player reopens
//              at the engine's rate behind its own resampler. Windows' volume and sound effects can
//              change the samples, and so can the engine's own limiter: the path line names what it
//              finds and what it cannot check, so "bit-perfect" never appears here.
//   Exclusive: the device alone (WASAPI's exclusive mode: no engine, no mixing, no volume of
//              Windows' own in software). The device is set to the stream's rate and to a sample
//              format that carries every bit, or the stream is refused. DSD goes as DSD over PCM
//              where the listener says the DAC takes it; Windows has no native DSD.
//
// One thread of its own does everything with the device (the COM objects stay on the thread that
// made them): it opens it, is woken by it for every buffer at MMCSS "Pro Audio" priority, takes
// the audio from a ring the player fills, and applies the listener's volume as the samples leave.
// Pauses, jumps and the end of a stream fade (PCM), as in the other outputs; the device runs on
// with silence across jumps, and through pauses for half a second (ten minutes for DoP and for
// an output to a screen or a receiver, which must not lose the signal).
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/audio_format.h"
#include "engine/channel_mask.h"
#include "engine/device_caps.h"
#include "engine/dither.h"
#include "engine/dsd_util.h"
#include "engine/output.h"
#include "engine/signal_path.h"
#include "engine/output_ring.h"

namespace arietta {

class WasapiOutput final : public Output {
public:
	// `id`: an endpoint id as list_wasapi_outputs() gives it; empty for the system's default.
	WasapiOutput(std::string id, bool exclusive);
	~WasapiOutput() override;

	// DSD over PCM where the device takes the carrier (exclusive only). Only for DACs that understand DoP.
	void set_allow_dop(bool allow) { allow_dop_ = allow; }
	void set_dop_only(bool only) { dop_only_ = only; }
	void set_dop_trust_virtual(bool trust) { dop_trust_virtual_ = trust; }   // tests only: DoP to what is no sound device
	// Silence before the first audio whenever the device starts (alsa_output.h has the reason).
	// Below zero: kLeadInDisplay for an output to a screen or a receiver (HDMI, DisplayPort),
	// nothing for any other.
	void set_lead_in(double seconds) { lead_in_ = seconds; }
	static constexpr double kLeadInDisplay = 1.0;

	bool accepts_double_pcm() const override { return exclusive_; }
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
	std::string moved() const override;
	bool set_gain(double linear) override;
	void begin_softly() override;
	OutputPath path() const override;

	// How a sample lies in the device's buffer.
	enum class Sample { S16, S24_3, S32_24, S32, F32 };
	struct Opened;     // what the device thread reports back when it has opened the device

private:
	enum class Transport { Pcm, Dop };
	void run(std::shared_ptr<struct OpenRequest> request);   // the device thread
	bool push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort);
	void convert(const uint8_t* in, size_t bytes);           // what the player gives -> device samples, into scratch_
	void fill_idle(uint8_t* out, size_t frames);             // silence in the device's form
	void stamp_markers(uint8_t* out, size_t frames);         // DoP: the alternating marker
	void fail(const std::string& text, bool retry = false);

	std::string id_;
	bool exclusive_ = false;
	bool allow_dop_ = false, dop_only_ = false, dop_trust_virtual_ = false;
	double lead_in_ = -1;

	AudioFormat fmt_;
	Transport transport_ = Transport::Pcm;
	Sample sample_ = Sample::S32;
	uint32_t mask_taken_ = 0;                // exclusive: the channel mask the device took (0: it names no loudspeakers)
	uint32_t rate_ = 0;                  // frames per second of the stream to the device
	size_t sample_bytes_ = 0, stride_ = 0, in_group_ = 0;
	// The counts the player sees are bytes of the format it gave to open() (16-bit audio goes into
	// the ring as 32-bit samples); DoP keeps the ring's, since the player neither fades nor holds it.
	// Both count whole frames, so the conversion is exact.
	size_t given_frame() const { return transport_ == Transport::Pcm ? fmt_.frame_bytes() : stride_; }
	uint64_t given(uint64_t ring) const { return stride_ == 0 || given_frame() == stride_ ? ring : ring / stride_ * given_frame(); }
	size_t lead_frames_ = 0;
	bool hold_signal_ = false;           // a screen or a receiver: keep the signal through pauses
	DopPacker dop_packer_;
	std::vector<uint8_t> carry_, scratch_, packed_;

	// Single-producer / single-consumer ring of device frames (player thread writes, device thread reads).
	OutputRing ring_;
	std::atomic<uint64_t> wpos_{0}, rpos_{0};
	size_t fill_limit_ = 0;

	std::thread thread_;
	void* wake_ = nullptr;               // an event that wakes the device thread at once (close)
	std::atomic<bool> quit_{false}, failed_{false}, retry_{false}, paused_{false}, discard_req_{false};
	std::atomic<uint64_t> discard_to_{0};   // where the ring stood when the jump was asked for: the new place begins there
	std::atomic<bool> started_{false}, draining_{false};
	// A write can race the previous finish(). Only the position actually
	// checked by the device thread is known to have played out.
	std::atomic<uint64_t> drained_to_{UINT64_MAX};
	std::atomic<int64_t> delay_frames_{0};          // audio the device still holds, as last measured
	std::atomic<uint64_t> starved_bytes_{0};
	std::atomic<int64_t> last_fed_ms_{0};
	uint64_t dop_frames_ = 0;
	mutable std::mutex text_mutex_;
	std::string error_;
	std::string moved_;                              // under text_mutex_: Windows' default output moved (Output::moved())
	PathFacts facts_;                                // under text_mutex_; kept up to date by the device thread
	mutable DeviceCaps caps_;
	mutable bool have_caps_ = false;
	std::atomic<bool> form_refused_{false};   // the last opening failed because no form of that audio is taken
	VolumeKernel volume_;
	std::atomic<double> gain_{1.0};
};

// The playback devices Windows knows, with what each can do in the given way. Empty, with the
// reason, where WASAPI cannot be asked.
std::vector<DeviceCaps> list_wasapi_outputs(bool exclusive, std::string* why = nullptr);
// For a report about an output (output_report.h): what Windows says of the device `id` (empty:
// the default): its kind, its bus, whether its sound effects are off, the formats its engine
// runs and mixes in.
std::string wasapi_report(const std::string& id);

}  // namespace arietta
