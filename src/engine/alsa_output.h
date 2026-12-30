// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plays straight to an ALSA device, with nothing in between.
//
// Opened on a hardware device ("hw:1,0", "hw:CARD=Name") this is exclusive: no sound server, no
// mixer, no other program on the device while we have it. The device is set to the stream's own rate
// and to a sample format that carries every bit, or the stream is refused; nothing is converted
// behind our back. That makes the signal path a fact instead of something to verify.
//
//  PCM:  16-bit goes out as 16, 24 or 32 bits with zeros added; 24-bit as 32 or 24; float is turned
//        into 32-bit integers (or 24 with dither) because devices do not take float.
//  DSD:  native, in whichever DSD layout the device has (DSD_U32_BE, ...), or as DSD over PCM if
//        native is not possible and DoP is allowed.
//
// A thread of its own with real-time priority feeds the device from a buffer, as in the PipeWire
// output. Only that thread talks to the device once it is open.
#include <atomic>
#include <memory>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/audio_format.h"
#include "engine/dither.h"
#include "engine/dsd_util.h"
#include "engine/alsa_reserve.h"
#include "engine/default_device.h"
#include "engine/output.h"
#include "engine/output_ring.h"

typedef struct _snd_pcm snd_pcm_t;
typedef struct _snd_ctl snd_ctl_t;

namespace arietta {

struct PathFacts;

// How a digital output was told that it carries data and not sound (alsa_output.cpp), so that
// it can be told back.
struct AlsaDataMark {
	int card = -1;
	unsigned numid = 0;
	unsigned char was[4] = {0, 0, 0, 0};
	bool set = false;
};

class AlsaOutput final : public Output {
public:
	explicit AlsaOutput(std::string device);
	~AlsaOutput() override;
	// Allow DSD over PCM when the device does not take native DSD. Only for DACs that understand DoP.
	void set_allow_dop(bool allow) { allow_dop_ = allow; }
	// Arietta's volume for DSD with the card's own volume control, where it is certain which that
	// is (own_volume_control): lowered from where it stands by as much as asked, never raised, and
	// put back as it was when the stream ends (unless it was changed meanwhile). Whether the DAC
	// lowers DSD with it is the DAC's matter. Off unless asked; never for PCM.
	void set_card_volume_for_dsd(bool on) { card_volume_dsd_ = on; }
	// Do not try native DSD at all.
	void set_dop_only(bool only) { dop_only_ = only; }
	// Opened as "the system's default output" (where there is no PipeWire): DSD over PCM is allowed
	// for one device alone, the one named there, or else the first this leads to (default_device.h).
	// One that was named by another sound system is never taken for this one.
	void set_default_device(std::shared_ptr<DefaultDevice> device) { where_ = std::move(device); }
	// For tests against ALSA's file plugin: treat a device that is not hardware as if it were.
	void set_trust_plugins(bool trust) { trust_plugins_ = trust; }
	// Silence before the first audio, whenever the device starts (a stream, a jump, the end of a
	// pause): a receiver or screen behind HDMI or DisplayPort mutes until it has found the
	// signal, and what comes meanwhile is not heard. Seconds; below zero: kLeadInHdmi for an
	// output of a graphics card with something connected, nothing for any other. The player's
	// place is not moved by it.
	void set_lead_in(double seconds) { lead_in_ = seconds; }
	// For tests through a sound server's ALSA device (PipeWire's), which runs on a clock as a
	// sound card does: treated as hardware in everything to do with time (soft cuts, rewinding,
	// a receiver's signal kept), though not for what may be sent through it.
	// How long a rate refused in passing stays off the list (tests).
	void set_refusal_lasts(int ms) { refusal_lasts_ms_ = ms; }
	void set_trust_clock(bool trust) { trust_clock_ = trust; }
	static constexpr double kLeadInHdmi = 1.0;
	double lead_in_seconds() const { return device_rate_ ? (double)lead_frames_ / device_rate_ : 0.0; }

	bool accepts_double_pcm() const override { return true; }
	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override { return pcm_ != nullptr; }
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void finish() override;
	bool finished() const override;
	void discard() override;
	void set_paused(bool paused) override;
	double bytes_per_second() const override { return (double)device_rate_ * (double)given_frame(); }
	bool set_gain(double linear) override;
	void begin_softly() override;
	uint64_t written_bytes() const override { return given(wpos_.load()); }
	uint64_t played_bytes() const override;
	double starved_seconds() const override;
	uint64_t recovered_underruns() const override { return recovered_underruns_.load(); }
	DeviceCaps capabilities() const override;
	bool failed() const override { return failed_.load(); }
	std::string last_error() const override;
	OutputPath path() const override;

private:
	enum class Transport { Pcm, NativeDsd, Dop, Coded };
	bool open_device(Transport transport, std::string* error);
	void begin_stream(snd_pcm_t* pcm, bool running);
	// Whether the open device feeds a receiver whose signal is kept through pauses and jumps.
	bool keeps_signal() const { return is_hardware_ && lead_frames_ > 0 && transport_ == Transport::Pcm; }
	// Between two streams such a device runs on with silence for a while (keeper_): a stream that
	// goes to the device in the same format goes on there, and the receiver never loses the signal.
	static constexpr int64_t kKeepMs = 10'000;
	void keep_running();                 // keeper_'s thread
	void stop_keeper();                  // the device stays with kept_, holding a little silence
	void let_go();                       // ... and is closed
	bool go_on_with_kept();              // the new stream (fmt_) takes it up, where it can
	void run();                                        // the feeding thread
	bool push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort);
	void convert(const uint8_t* in, size_t bytes);     // source bytes -> device layout, into scratch_
	void fill_idle(uint8_t* out, size_t frames);       // silence in the device layout (pause bursts for a coded stream)
	// Frames of silence rounded up to whole pause bursts (a coded stream), else as they are.
	size_t whole_pauses(size_t frames) const { return pause_frames_ > 1 ? (frames + pause_frames_ - 1) / pause_frames_ * pause_frames_ : frames; }
	// Feeder: whether a burst of the coded stream begins at this place in the ring (bytes).
	bool burst_at(uint64_t pos) const;
	void stamp_markers(uint8_t* out, size_t frames);   // DoP: the alternating marker
	void to_device_order(uint8_t* data, size_t frames) const;   // a big-endian device: each sample's bytes turned round
	void fail(const std::string& text);

	std::shared_ptr<DefaultDevice> where_;   // the default output only
	std::string device_;               // as it was named: a device, or an output by what is connected to it
	// The device to open now: the one named, or the one that carries what the output is known by.
	// Empty with the reason if that is not connected.
	std::string device_now(std::string* why) const;
	std::string name_for_people(snd_pcm_t* pcm, const std::string& device) const;
	bool allow_dop_ = false, dop_only_ = false, trust_plugins_ = false;
	double lead_in_ = -1;
	bool trust_clock_ = false;
	size_t lead_frames_ = 0;             // of the stream that is open
	void whisper(uint8_t* out, size_t frames);
	size_t pause_frames_ = 1;            // a coded stream: frames from one pause burst to the next
	std::vector<uint8_t> pause_words_;   // feeder: pause bursts in 16-bit words, before they are laid out
	snd_pcm_t* pcm_ = nullptr;
	snd_pcm_t* kept_ = nullptr;          // the device between two streams
	std::string opened_device_;          // which it is
	uint32_t opened_channels_ = 0;
	std::thread keeper_;
	std::atomic<bool> keeper_quit_{false};
	bool goes_on_ = false;               // this stream took up a running device
	AudioFormat fmt_;                    // what the player hands us
	Transport transport_ = Transport::Pcm;
	// The counts the player sees are bytes of the format it gave to open() (16-bit audio goes into
	// the ring as S32, 24-bit perhaps as three bytes); DSD and DoP keep the ring's, since the player
	// neither fades nor holds those. Both count whole frames, so the conversion is exact.
	size_t given_frame() const {
		return transport_ == Transport::Pcm || transport_ == Transport::Coded ? fmt_.frame_bytes() : stride_;
	}
	uint64_t given(uint64_t ring) const { return stride_ == 0 || given_frame() == stride_ ? ring : ring / stride_ * given_frame(); }
	double ring_per_second() const { return (double)device_rate_ * (double)stride_; }
	int device_format_ = -1;             // snd_pcm_format_t
	int ring_format_ = -1;               // the same in little-endian order: what our ring holds
	bool dop_low_ = false;               // DoP in S24_LE: the word in the low three bytes of four
	unsigned turn_bytes_ = 0;            // bytes of a sample to turn round as it leaves (a big-endian device), or 0
	std::string device_format_name_, device_name_;
	bool is_hardware_ = false, can_pause_ = false;
	// A device that is no card (ALSA's default on a system without PipeWire): what on its way may
	// change the samples unseen (alsa_way), and whether it ends in Bluetooth.
	std::vector<Fact> way_unchecked_;
	bool way_bluetooth_ = false, way_to_device_ = false;   // it ends in a sound server or a card
	uint32_t device_rate_ = 0;           // frames per second at the device
	// The card's own volume control, where it is certain which one it is (own_volume_control),
	// read whenever the path is asked for; the card's controls stay open while the stream does.
	mutable snd_ctl_t* card_ctl_ = nullptr;
	unsigned own_volume_numid_ = 0, own_switch_numid_ = 0;
	void find_own_volume(snd_pcm_t* pcm);
	void read_own_volume(PathFacts& f) const;
	bool card_volume_dsd_ = false;
	// What the card's control was found at and set to while Arietta lowers DSD with it.
	bool card_lowered_ = false;
	std::vector<long> card_found_, card_set_;
	bool lower_card(double gain);        // true where the card's own control now does it
	void put_card_back();
	size_t stride_ = 0;                  // bytes per device frame
	size_t sample_bytes_ = 0;            // bytes per sample at the device
	size_t in_group_ = 0;                // source bytes that make one device frame
	unsigned long period_frames_ = 0, buffer_frames_ = 0;
	DsdPacker packer_;
	DopPacker dop_packer_;
	std::vector<uint8_t> carry_, scratch_, packed_;

	// Single-producer / single-consumer ring of device frames (player thread writes, feeder reads).
	OutputRing ring_;
	std::atomic<uint64_t> wpos_{0}, rpos_{0};
	size_t fill_limit_ = 0;

	std::thread feeder_;
	std::atomic<bool> quit_{false}, failed_{false}, paused_{false}, discard_req_{false};
	std::atomic<uint64_t> discard_to_{0};   // where the ring stood when the jump was asked for: the new place begins there
	std::atomic<bool> started_{false}, draining_{false};
	// A delay query can return after another write and finish(). Its answer
	// only covers the ring position at which the feeder made the query.
	std::atomic<uint64_t> drained_to_{UINT64_MAX};
	std::atomic<int64_t> delay_frames_{0};          // what the device still holds, as last measured
	std::atomic<uint64_t> starved_bytes_{0};
	std::atomic<uint64_t> recovered_underruns_{0};
	std::atomic<int64_t> last_fed_ms_{0};
	uint64_t dop_frames_ = 0;                        // feeder: frames sent, for the marker
	mutable std::mutex text_mutex_;
	std::string error_;
	mutable DeviceCaps caps_;                        // remembered once probed
	// The rates taken off its list because the device refused them when they were set. Where that was for want of a
	// clock, or because the device was in use at another, it may be over by the next stream: they are listed again.
	struct StruckRate {
		uint32_t rate;
		int64_t when_ms;
	};
	mutable std::vector<StruckRate> struck_;
	int refusal_lasts_ms_ = 10000;
	ChannelLayout device_layout_{};                  // the device's channel map as far as it tells
	// A coded stream for a receiver: while it goes out, the output says of itself that it carries
	// data and not sound (alsa_output.cpp: DataMark), and says "sound" again when the stream ends.
	AlsaDataMark mark_;
	// The card is asked for before the device is opened, and kept until this output goes (between
	// two tracks of different formats the device is closed for a moment: nobody must step in then).
	void reserve_card() const;
	mutable CardClaim claim_;
	VolumeKernel volume_;                            // the listener's volume, applied by the feeder thread
	std::atomic<double> gain_{1.0};                  // what it is set to; kept for the streams that follow
	mutable bool have_caps_ = false;
};

// The ALSA hardware playback devices of this machine, with what each can do. A device that is in use
// (by the sound system or another program) is listed with nothing known about it.
std::vector<DeviceCaps> list_alsa_outputs();
// The card a device name speaks of ("hw:CARD=Audio,DEV=0", "hw:1,0"), or -1 for a device that is
// not simply a card's.
int alsa_card_of(const std::string& device);
// ALSA's library keeps its complaints to itself from now on (we say what matters).
void alsa_quiet();
// Whether a device that is not simply a card's leads to PipeWire by ALSA's own plugin for it, as
// ALSA's configuration has it ("default" on most systems of today); nothing is opened.
bool alsa_leads_to_pipewire(const std::string& device);
// snd_pcm_open(), but for a device that leads to PipeWire while PipeWire is not there: -EHOSTDOWN at
// once. PipeWire's plugin gives up there too, and before PipeWire 1.6.12 now and then waited for
// ever for its own thread instead (pw_loop.h), and Arietta with it when it was closed.
int alsa_open(snd_pcm_t** pcm, const std::string& device, int mode, bool capture = false);

// A control of a card as alsa-lib lists it, for own_volume_control().
struct CardControl {
	std::string name;                  // "PCM Playback Volume"
	bool mixer = true;                 // of the interface MIXER
	unsigned index = 0;
};
struct OwnVolume {
	int volume = -1, onoff = -1;       // places in the list given; -1: none
};
// Which of a card's controls are the volume (and its switch) of its playback device, where that
// is certain: a card with one playback device and one "... Playback Volume" (a USB DAC with a
// volume of its own). An onboard card names many (Master, PCM, Headphone, Speaker...), and
// which of them a device goes through is not said anywhere: none then.
OwnVolume own_volume_control(const std::vector<CardControl>& controls, unsigned playback_devices);

// The values of a card's volume control that lower it by `gain` (0 to 1) from the values found
// (one a channel), by its dB scale (`tlv` as the card gives it; `min` and `max` its range): as
// near as its steps allow, never above what was found and never below its lowest value; a gain
// of 0 is its lowest value. Empty where the scale says nothing in dB.
std::vector<long> card_values_lowered(const std::vector<unsigned>& tlv, long min, long max, const std::vector<long>& found, double gain);

// --- A device that is no card: ALSA's plugins on the way --------------------------------------
//
// A name such as "default" leads through ALSA's plugins to wherever the system sends sound: a
// sound server (PulseAudio, PipeWire, JACK, Bluetooth through BlueALSA), ALSA's own mixer
// (dmix) in front of a card, a software volume, or anything a configuration file puts there.
// Each plugin describes itself (snd_pcm_dump), and from that the way is known as far as it can
// be: where it ends, and what on it may change the samples without anybody here seeing it.
// Arietta opens every device with ALSA's automatic conversions switched off, so the rate and the
// format are those of what lies behind (dmix's own, say): if anything converts, it is Arietta,
// and it says so.
struct AlsaWay {
	std::vector<std::string> chain;      // each plugin's own words, outermost first
	std::string server;                  // the sound server the samples go to ("PulseAudio"), or ""
	bool mixes = false;                  // ALSA's mixer (dmix): other programs' sound may be added
	bool bluetooth = false;
	int card = -1;                       // the card at the end of the way, where there is one
	unsigned device = 0;
	std::string card_name;               // as the card calls itself
	std::vector<Fact> unchecked;         // what may change the samples and cannot be seen from here
	// For people, where the way leads: "PulseAudio", "HDA Intel PCH through ALSA's mixer (dmix)";
	// empty where it says nothing more than the device's own name would.
	std::string words() const;
};
// Pure logic, on the text snd_pcm_dump writes for a device.
AlsaWay read_alsa_way(const std::string& dump);
// The way of a device by its name (opened without blocking and closed again, never set up);
// nothing in it if it cannot be opened, and why.
AlsaWay alsa_way_of(const std::string& device, std::string* why = nullptr);
// ALSA's default device as an output: its id is "default", its name says where it leads. For
// systems without PipeWire (system_audio_linux.cpp), where that is the shared way. Nothing
// known, and why, if it cannot be opened.
DeviceCaps alsa_default_output(std::string* why = nullptr);

// --- An output of a graphics card is known by what is connected to it -----------------------------
//
// The HDMI and DisplayPort outputs of a graphics card are sound devices only while something
// is connected, and the driver deals the device numbers out as monitors and receivers come:
// "hw:CARD=X,DEV=7" is a receiver today and, after a restart or after it was switched off and
// on, a monitor. (Seen on 2026-12-04: a receiver on device 7 before a restart and on device 3
// after it, the monitor the other way round, while the listener's choice said "device 7".) So
// such an output is listed and kept under the name of what is connected,
//     monitor:CARD=<the card's id>,NAME=<what is connected calls itself>
// and whoever opens it looks for the device that carries that name at that moment. If nothing
// does, the output is not there, and it says so: it never plays to whatever else has the number.
// Two outputs of a card with the same name connected cannot be told apart this way: they stay
// under their device numbers.
struct MonitorPlace {
	unsigned device = 0;
	std::string monitor;      // what is connected to the device now; empty: nothing
};
std::string monitor_output_id(const std::string& card, const std::string& monitor);
bool monitor_output(const std::string& id, std::string& card, std::string& monitor);
// The device that carries the monitor: -1 if none does, -2 if several do.
int device_of_monitor(const std::vector<MonitorPlace>& places, const std::string& monitor);
// The id under which an output is known now that was kept as "hw:CARD=<card>,DEV=<n>" under a
// name (the card's name, a comma, what the device was called then). Pure logic: `places` is
// what the card's devices carry now. `id` itself wherever the name says nothing of a monitor.
std::string followed_output_id(const std::string& id, const std::string& kept_name, const std::string& card_name, const std::vector<MonitorPlace>& places);
// The same, asking the card.
std::string alsa_output_id_now(const std::string& id, const std::string& kept_name);
// The ALSA device an output id means at this moment: the id itself, or for an output known by
// what is connected to it the device that carries that now; empty, and why, if none does.
std::string alsa_device_now(const std::string& id, std::string* why = nullptr);

// For a report about an output (output_report.h): what ALSA and the kernel say of the device, its
// card and what is connected to it. Opens the device only to ask what it takes (never plays, and
// a device in use is left alone and described from what the kernel shows of it).
std::string alsa_report(const std::string& id);
// For the silent check (device_check.h): the card's device behind an output ("hw:1,0"), or ""
// for what is no card (a plugin, a file); and the kernel's hw_params of such a device now.
std::string alsa_kernel_device(const std::string& id);
std::string alsa_params_now(const std::string& device);
// For that report: which of the card's controls Arietta takes for this output's channel status
// and for its ELD (the mark that says "data, not sound" is set there), in words.
std::string alsa_mark_report(int card, unsigned device);

}  // namespace arietta
