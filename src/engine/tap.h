// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A copy of what is being heard, for whoever only wants to look at the sound: the pictures drawn
// to the music, a spectrum, level meters.
//
// The copy is taken where the player hands audio to its output (TapOutput wraps any Output and
// passes everything on as it came: the bytes for the device are read, never written). It is
// not the stream itself but a small picture of it: two channels of float at a rate between 32
// and 64 kHz, whatever the stream is. PCM at high rates is halved until it is there, more than
// two channels are mixed to left and right, and DSD is brought down by the same road in a
// cheap way that is good enough to look at (a filter over the bits to an eighth of the rate,
// then the halvings). Nobody hears this copy.
// Of a stream at 64 kHz and more, and of DSD, a second one is kept before the last halvings, which has what lies above 20 kHz
// as well (whole to 40 kHz from 88.2 kHz up): for the pictures that show the frequencies themselves.
// DSD is looked at 6 dB up, its reference level (half of what the bits can carry) at PCM full scale,
// as most players and DACs make it PCM: at 0 dB its pictures and meters were 6 dB fainter than
// the same music as PCM.
//
// Since the player decodes about two seconds ahead of what is heard, the copy knows the next two
// seconds too. A reader asks where the listener is (heard()) and may look at both sides of that
// moment: a spectrum can be centred on the instant being heard instead of trailing it by half
// its window, and a beat can be known before it sounds.
//
// While nobody wants the copy (want(false), the state it starts in) nothing is computed: only
// the bytes written lately are kept as they came (a plain copy, up to kRawBytes), so that
// whoever begins to look in the middle of a stream sees what is heard at once, and not only
// once the listener has got to what was written after they began to look (the whole queue
// of the output later: seconds).
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "engine/audio_format.h"
#include "engine/output.h"

namespace arietta {

// A low-pass that keeps every second sample: what is below `keep_hz` comes through as it was,
// and nothing folds down to below `keep_hz`. (What lies between there and half the new rate may
// hold folded sound; a later halving, or whoever looks, leaves it out.)
class Halver {
public:
	Halver(double rate_in, double keep_hz, double stop_db = 90.0);
	// Appends to `out`. Any number of samples at a time; what comes out does not depend on how
	// the input is cut up.
	void run(const float* in, size_t n, std::vector<float>& out);
	void reset();
	// How much later a sound is in what comes out than it was in what went in.
	double delay_seconds() const { return (double)(taps_ - 1) / 2.0 / rate_in_; }
	size_t taps() const { return taps_; }

private:
	double rate_in_;
	size_t taps_ = 0;
	float centre_ = 0;
	std::vector<float> side_;      // the taps at 1, 3, 5 ... from the centre (those at 2, 4 ... are zero)
	std::vector<float> line_;      // the last taps_ - 1 samples, then the new ones
	bool even_ = true;             // the next sample to come is an even one (those are kept)
};

// Any stream as two channels of float at a rate fit for looking at.
class TapFeed {
public:
	explicit TapFeed(const AudioFormat& fmt);
	// The rate of what comes out.
	double rate() const { return rate_; }
	// How much later a sound is in what comes out than in what went in.
	double delay_seconds() const { return delay_; }
	// The same of the second copy, the wide one. 0: there is none, the first has all there is.
	double wide_rate() const { return wide_rate_; }
	double wide_delay_seconds() const { return wide_delay_; }
	// `bytes` of the stream (whole frames). Appends as many samples to `left` as to `right`, and to the wide two.
	void run(const uint8_t* data, size_t bytes, std::vector<float>& left, std::vector<float>& right,
	         std::vector<float>* wide_left = nullptr, std::vector<float>* wide_right = nullptr);
	void reset();
	// The rate a stream of this format is looked at with, and that of its wide copy (0: none).
	static double rate_for(const AudioFormat& fmt);
	static double wide_rate_for(const AudioFormat& fmt);

private:
	AudioFormat fmt_;
	double rate_ = 0, delay_ = 0, wide_rate_ = 0, wide_delay_ = 0;
	size_t wide_after_ = 0;                     // how many halvings come before the wide copy
	std::vector<float> mix_;                    // [2 x channels]: what of each channel goes left, right
	std::vector<std::vector<Halver>> halvers_;  // [stage][left, right]
	std::vector<float> a_[2], b_[2];            // work
	// DSD: a filter over the bits that gives one sample for every byte.
	std::vector<float> table_;                  // [bytes of reach][256]
	size_t reach_ = 0;                          // how many bytes the filter spans
	std::vector<uint8_t> last_;                 // [channels][reach - 1]: the bytes before these
	std::vector<float> one_;                    // a channel after the bits' filter
};

// What a reader is told about the moment.
struct TapMoment {
	// Another number for every stretch of audio that is heard without a break: it changes when a
	// stream begins and when the listener jumps. Zero: nothing is there to look at.
	uint64_t stretch = 0;
	double rate = 0;         // samples a second of the copy
	double heard = 0;        // the sample of the stretch that is being heard now (it has a fraction)
	int64_t have = 0;        // how many samples of the stretch there are: up to here one can look
	double wide_rate = 0;    // the same of the copy that has what lies above 20 kHz too (the first one again where there is
	double wide_heard = 0;   // no other): Tap::read_wide()
	bool paused = false;
	bool dsd = false;        // the stream is DSD (the copy is a picture of it all the same)
};

class Tap {
public:
	// How long the copy is: enough for the two seconds the player is ahead, for a player on the
	// network that holds ten seconds more than it has played and may be slow to begin (see
	// upnp_output.cpp, kLead), and for looking back.
	static constexpr double kSeconds = 32.0;
	// The bytes kept while nobody looks; and how far behind what is heard a look begins.
	static constexpr size_t kRawBytes = 16u << 20;   // at most; a stream keeps kSeconds of itself below that
	static constexpr double kLookBack = 1.0;

	// Somebody looks, or nobody does. Off: what is there is forgotten.
	void want(bool wanted);
	bool wanted() const { return wanted_.load(std::memory_order_relaxed); }

	// Where the listener is, as well as can be said between two reports of the output. `now`:
	// the reader's clock (seconds, steady); it is what the place moves on with between reports.
	TapMoment moment(double now);
	// Samples `from` to `from + count` of the stretch. Where nothing is known (before the
	// stretch began, behind what there is, forgotten since) it is silence. False if the stretch
	// is not the one that is kept any more.
	bool read(uint64_t stretch, int64_t from, size_t count, float* left, float* right) const;
	bool read_wide(uint64_t stretch, int64_t from, size_t count, float* left, float* right) const;

	// The writer's side (TapOutput, in the player's thread). `who`: the writer; one tap may be
	// handed from an output to the next, and only the one whose stream began last is listened to
	// (an output that is closed after its successor opened must not end the successor's stream).
	// `played`: seconds of the stream the output says it has played since it was opened.
	void begin(const void* who, const AudioFormat& fmt, std::function<double()> played);
	// `at`: seconds of the stream written before this.
	void put(const void* who, const uint8_t* data, size_t bytes, double at);
	// What was written and not heard yet never will be; what is written next is heard next.
	void cut(const void* who);
	void pause(const void* who, bool paused);
	void end(const void* who);

private:
	void fresh_stretch(double at);              // with the mutex held
	void copy(const uint8_t* data, size_t bytes);   // into the rings; with the mutex held and started_
	void keep_raw(const uint8_t* data, size_t bytes, double at);  // with the mutex held
	double played_now() const;                  // with the mutex held

	std::atomic<bool> wanted_{false};
	mutable std::mutex mutex_;
	std::function<double()> played_;
	const void* who_ = nullptr;
	AudioFormat fmt_;
	bool open_ = false, paused_ = false;
	std::unique_ptr<TapFeed> feed_;
	struct Ring {
		std::vector<float> left, right, fresh[2];
		size_t size = 0;
		int64_t have = 0;                       // of the stretch
		void begin(size_t samples);
		void put();                             // takes in what is fresh
		void read(bool is, int64_t from, size_t count, float* l, float* r) const;
	};
	Ring copy_, wide_;                          // (wide: of no size where there is no such copy)
	std::unique_ptr<uint8_t[]> raw_;            // ring of the bytes written lately, whole frames
	size_t raw_size_ = 0;                       // a whole number of frames
	size_t raw_allocated_ = 0;                  // bytes behind raw_
	uint64_t raw_have_ = 0;                     // bytes written since the stream began or was cut
	double raw_at_ = 0;                         // second of the stream of the first of those
	uint64_t stretch_ = 0;
	static std::atomic<uint64_t> stretches_;
	bool started_ = false;                      // the stretch has its beginning
	double start_ = 0;                          // seconds of the stream at which the stretch begins
	// The place between reports: the output counts in steps (a device takes audio by the
	// buffer), so the furthest it has been ahead of the reader's clock lately is where it is.
	struct Seen {
		double now, ahead;
	};
	std::vector<Seen> seen_;
	double step_ = 0;                           // how much the output counts at a time, lately
	double last_at_ = 0;                        // the second of the stream that was said last
};

// An output that hands a copy of everything to a tap and is otherwise the output it wraps.
class TapOutput final : public Output {
public:
	TapOutput(std::unique_ptr<Output> inner, std::shared_ptr<Tap> tap);
	~TapOutput() override;
	Output* inner() { return inner_.get(); }

	bool open(const AudioFormat& fmt, std::string* error) override;
	bool accepts_double_pcm() const override { return inner_->accepts_double_pcm(); }
	void set_float_bits(int bits) override { inner_->set_float_bits(bits); }
	void close() override;
	bool is_open() const override { return inner_->is_open(); }
	const AudioFormat& format() const override { return inner_->format(); }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void asked(bool waiting) override { inner_->asked(waiting); }
	void finish() override { inner_->finish(); }
	bool finished() const override { return inner_->finished(); }
	void discard() override;
	void set_paused(bool paused) override;
	std::optional<bool> paused_there(std::string* words) override;
	double bytes_per_second() const override { return inner_->bytes_per_second(); }
	uint64_t written_bytes() const override { return inner_->written_bytes(); }
	uint64_t played_bytes() const override { return inner_->played_bytes(); }
	double starved_seconds() const override { return inner_->starved_seconds(); }
	uint64_t recovered_underruns() const override { return inner_->recovered_underruns(); }
	bool take_route_change() override { return inner_->take_route_change(); }
	bool needs_layout_update() const override { return inner_->needs_layout_update(); }
	bool takes_dsd_again() const override { return inner_->takes_dsd_again(); }
	bool full() const override { return inner_->full(); }
	std::string moved() const override { return inner_->moved(); }
	double steady_after() const override { return inner_->steady_after(); }
	void now_heard(const Heard& h) override { inner_->now_heard(h); }
	Tracks tracks() const override { return inner_->tracks(); }
	void comes_next(uint64_t at, const Coming& c) override { inner_->comes_next(at, c); }
	DeviceCaps capabilities() const override { return inner_->capabilities(); }
	bool failed() const override { return inner_->failed(); }
	std::string last_error() const override { return inner_->last_error(); }
	bool can_retry() const override { return inner_->can_retry(); }
	bool another_form() const override { return inner_->another_form(); }
	bool same_again() const override { return inner_->same_again(); }
	bool set_gain(double linear) override { return inner_->set_gain(linear); }
	void begin_softly() override { inner_->begin_softly(); }
	OutputPath path() const override { return inner_->path(); }

private:
	std::unique_ptr<Output> inner_;
	std::shared_ptr<Tap> tap_;
};

}  // namespace arietta
