// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An Output for tests. It records what would be heard, per stream, and lets a test decide when
// audio is "played", so the player's behaviour can be checked without a sound system.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "engine/net.h"
#include "engine/output.h"

namespace fake {

// Shared between the output (owned by the player) and the test.
struct State {
	struct Stream {
		arietta::AudioFormat format;
		std::vector<uint8_t> heard;    // what was played, in order
		double gain = 1.0;             // the volume it was opened at
	};
	mutable std::mutex mutex;
	std::vector<Stream> streams;
	std::vector<uint8_t> queued;       // written, not played yet
	// Settings a test makes before playback starts.
	bool manual = false;               // false: everything written is heard at once
	size_t capacity = SIZE_MAX;        // manual: how much the buffer holds before write() waits
	bool refuse_dsd = false;           // open() fails for DSD formats
	int refuse_dsd_first = 0;          // open() fails for DSD so many times, and takes it from then on
	bool dsd_again = false;            // what takes_dsd_again() says
	uint32_t refuse_dsd_above = 0;     // if set: open() fails for DSD of a higher rate
	std::atomic<int> opening_takes{0};   // open() takes this long (ms), as a player on the network or a receiver does
	uint32_t refuse_rate_slowly = 0;   // open() of this rate fails after 0.3 s
	std::atomic<int> refusing{0};      // how often it has begun to
	bool refuse_all = false;           // open() fails for everything (a device busy, a receiver that says no)
	std::vector<arietta::Output::Heard> shown;   // what the player said is heard now, in order
	arietta::Output::Tracks tracks = arietta::Output::Tracks::InOneStream;       // how it wants the tracks
	struct Next {
		uint64_t at;
		arietta::Output::Coming what;
		int stream;                    // the streams there had been
	};
	std::vector<Next> coming;          // what it was told comes next, in order
	// What it plays to is off, or takes the connection and says nothing: open() and capabilities()
	// wait for an answer this long (ms) and get none, unless whoever asks gives up (net::GiveUp).
	std::atomic<int> unanswered{0};
	bool answered() const {
		if (unanswered == 0) return true;
		for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(unanswered); std::chrono::steady_clock::now() < until && !arietta::net::given_up();)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		return false;
	}
	bool gone = false;                 // fail_for_good(): open() fails until come_back()
	double starved = 0;                // what starved_seconds() reports
	uint64_t recovered = 0;            // what recovered_underruns() reports
	uint32_t system_rate = 0;          // if set: the "sound system" runs at this rate and resamples other PCM
	unsigned device_bits = 0;          // if set: what path() reports as the device's bits per sample
	bool exact = false;                // what path() says about whether the device gets the stream's own samples
	arietta::DeviceCaps caps;          // what capabilities() reports
	// What happened.
	bool open = false, paused = false, finishing = false, failed = false, retry = false;
	std::string moved;                 // what moved() says after move_to()
	double steady = 10;                // seconds of sound after which its next failure is a new one (Output::steady_after)
	uint64_t written = 0, played = 0;
	unsigned counts_dsd = 1;           // counts so many bytes for each of DSD (2: DSD over PCM, which goes out in 32-bit words)
	int opens = 0, dsd_open_attempts = 0, discards = 0;
	bool refuse_coded = false;         // open() turns a coded stream away though capabilities() offered it
	double gain = 1.0;                 // what set_gain() was last given
	// Lowers DSD as a DAC's own volume control does (capabilities say so); `dsd_gain_fails` makes
	// set_gain refuse all the same (the control gone).
	bool dsd_volume = false, dsd_gain_fails = false;
	int soft_starts = 0;               // how often begin_softly() was called
	// Takes nothing of what is left at a stream's end, and says so in finished(), as PipeWire's output does.
	bool stuck_at_the_end = false;

	// Test side: play up to `bytes` of what is queued. Returns how much was played.
	size_t play(size_t bytes) {
		std::lock_guard lock(mutex);
		if (paused || !open) return 0;
		const size_t n = std::min(bytes, queued.size());
		streams.back().heard.insert(streams.back().heard.end(), queued.begin(), queued.begin() + (long)n);
		queued.erase(queued.begin(), queued.begin() + (long)n);
		played += n;
		return n;
	}
	size_t queued_bytes() const {
		std::lock_guard lock(mutex);
		return queued.size();
	}
	uint64_t played_bytes() const {
		std::lock_guard lock(mutex);
		return played;
	}
	bool is_finishing() const {        // the player has said the stream ends here (and waits for it to play out)
		std::lock_guard lock(mutex);
		return finishing;
	}
	bool snapshot_open() const {
		std::lock_guard lock(mutex);
		return open;
	}
	uint64_t written_bytes() const {
		std::lock_guard lock(mutex);
		return written;
	}
	bool is_paused() const {
		std::lock_guard lock(mutex);
		return paused;
	}
	double gain_now() const {
		std::lock_guard lock(mutex);
		return gain;
	}
	int discard_count() const {
		std::lock_guard lock(mutex);
		return discards;
	}
	int open_count() const {
		std::lock_guard lock(mutex);
		return opens;
	}
	void fail() {
		std::lock_guard lock(mutex);
		failed = true;
	}
	// Fail as a device that is unplugged: and every open after it fails too, until come_back().
	// (fail() is got over by the next open, which no unplugged device is.)
	void fail_for_good() {
		std::lock_guard lock(mutex);
		failed = true;
		gone = true;
	}
	void come_back() {
		std::lock_guard lock(mutex);
		gone = false;
	}
	// Fail in a way that opening the output again gets over.
	void fail_for_now() {
		std::lock_guard lock(mutex);
		failed = true;
		retry = true;
	}
	// Given up because the system's default output is another one now (Output::moved()).
	void move_to(const std::string& where) {
		std::lock_guard lock(mutex);
		failed = true;
		retry = true;
		moved = "the default output is now " + where;
	}
	std::vector<Stream> snapshot() const {
		std::lock_guard lock(mutex);
		return streams;
	}
};

class Output final : public arietta::Output {
public:
	explicit Output(std::shared_ptr<State> state) : s_(std::move(state)) {}

	bool open(const arietta::AudioFormat& fmt, std::string* error) override {
		const bool answered = s_->answered();
		if (s_->opening_takes > 0) std::this_thread::sleep_for(std::chrono::milliseconds(s_->opening_takes));
		std::unique_lock lock(s_->mutex);
		++s_->opens;
		if (!answered) {
			if (error) *error = "the test output did not answer";
			return false;
		}
		if (s_->refuse_rate_slowly != 0 && fmt.rate == s_->refuse_rate_slowly) {
			lock.unlock();                     // (whoever asks for something meanwhile is not held up)
			++s_->refusing;
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			if (error) *error = "the test output says no, after a while";
			return false;
		}
		if (s_->refuse_all) {
			if (error) *error = "the test output says no";
			return false;
		}
		if (s_->gone) {
			if (error) *error = "the test output is gone";
			return false;
		}
		if (fmt.kind == arietta::SampleKind::DSD) {
			++s_->dsd_open_attempts;
			if (s_->refuse_dsd || s_->dsd_open_attempts <= s_->refuse_dsd_first) {
				if (error) *error = "the test output takes no DSD";
				return false;
			}
			if (s_->refuse_dsd_above != 0 && fmt.rate > s_->refuse_dsd_above) {
				if (error) *error = "the test output takes DSD to DSD" + std::to_string(arietta::dsd_multiple(s_->refuse_dsd_above)) + " only";
				return false;
			}
		}
		if (fmt.kind == arietta::SampleKind::Coded && s_->refuse_coded) {
			if (error) *error = "the test output takes no coded stream";
			return false;
		}
		fmt_ = fmt;
		s_->streams.push_back({fmt, {}, s_->gain});
		s_->queued.clear();
		s_->open = true;
		s_->paused = false;                // a new stream plays, as every output's does (the player pauses it where it is paused)
		s_->finishing = false;
		s_->failed = s_->retry = false;
		s_->moved.clear();
		s_->written = s_->played = 0;
		return true;
	}
	void close() override {
		std::lock_guard lock(s_->mutex);
		s_->open = false;
		s_->queued.clear();
	}
	bool is_open() const override {
		std::lock_guard lock(s_->mutex);
		return s_->open;
	}
	const arietta::AudioFormat& format() const override { return fmt_; }

	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override {
		while (bytes > 0) {
			if (abort.load()) return false;
			{
				std::lock_guard lock(s_->mutex);
				if (s_->failed || !s_->open) return false;
				s_->finishing = false;
				if (!s_->manual) {
					auto& heard = s_->streams.back().heard;
					heard.insert(heard.end(), data, data + bytes);
					s_->written += bytes;
					s_->played = s_->written;
					return true;
				}
				const size_t room = s_->queued.size() >= s_->capacity ? 0 : s_->capacity - s_->queued.size();
				const size_t n = std::min(room, bytes);
				if (n > 0) {
					s_->queued.insert(s_->queued.end(), data, data + n);
					s_->written += n;
					data += n;
					bytes -= n;
					continue;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return true;
	}
	void finish() override {
		std::lock_guard lock(s_->mutex);
		s_->finishing = true;
	}
	// The strictest output there can be: while paused it never reports that it has played out, not
	// even when it is empty. The player must not depend on that (a real output once did not either).
	bool finished() const override {
		std::lock_guard lock(s_->mutex);
		if (s_->finishing && s_->stuck_at_the_end && !s_->queued.empty()) s_->failed = true;
		return s_->failed || !s_->open || (s_->finishing && s_->queued.empty() && !s_->paused);
	}
	void discard() override {
		std::lock_guard lock(s_->mutex);
		s_->queued.clear();
		s_->played = s_->written;
		++s_->discards;
	}
	void set_paused(bool paused) override {
		std::lock_guard lock(s_->mutex);
		s_->paused = paused;
	}
	// Like a real output: DSD that goes out as DSD has no volume.
	Tracks tracks() const override {
		std::lock_guard lock(s_->mutex);
		return s_->tracks;
	}
	void comes_next(uint64_t at, const Coming& c) override {
		std::lock_guard lock(s_->mutex);
		s_->coming.push_back({at, c, s_->opens});
	}
	void now_heard(const Heard& h) override {
		std::lock_guard lock(s_->mutex);
		s_->shown.push_back(h);
	}
	bool set_gain(double linear) override {
		std::lock_guard lock(s_->mutex);
		s_->gain = linear;
		if (fmt_.kind == arietta::SampleKind::DSD && s_->dsd_volume) return linear == 1.0 || !s_->open || !s_->dsd_gain_fails;
		return linear == 1.0 || !s_->open || fmt_.kind == arietta::SampleKind::PCM;      // DSD and coded streams have no volume
	}
	void begin_softly() override {
		std::lock_guard lock(s_->mutex);
		++s_->soft_starts;
	}
	unsigned counts() const { return fmt_.kind == arietta::SampleKind::DSD ? s_->counts_dsd : 1; }
	double bytes_per_second() const override {
		return fmt_.kind == arietta::SampleKind::DSD ? fmt_.rate / 8.0 * fmt_.channels * s_->counts_dsd : (double)fmt_.rate * (double)fmt_.frame_bytes();
	}
	uint64_t written_bytes() const override {
		std::lock_guard lock(s_->mutex);
		return s_->written * counts();
	}
	uint64_t played_bytes() const override {
		std::lock_guard lock(s_->mutex);
		return s_->played * counts();
	}
	bool failed() const override {
		std::lock_guard lock(s_->mutex);
		return s_->failed;
	}
	std::string last_error() const override { return "the test output was told to fail"; }
	bool takes_dsd_again() const override {
		std::lock_guard lock(s_->mutex);
		return s_->dsd_again;
	}
	arietta::DeviceCaps capabilities() const override {
		if (!s_->answered()) return {};
		std::lock_guard lock(s_->mutex);
		return s_->caps;
	}
	double starved_seconds() const override {
		std::lock_guard lock(s_->mutex);
		return s_->starved;
	}
	uint64_t recovered_underruns() const override {
		std::lock_guard lock(s_->mutex);
		return s_->recovered;
	}
	bool can_retry() const override {
		std::lock_guard lock(s_->mutex);
		return s_->retry;
	}
	std::string moved() const override {
		std::lock_guard lock(s_->mutex);
		return s_->moved;
	}
	double steady_after() const override {
		std::lock_guard lock(s_->mutex);
		return s_->steady;
	}
	arietta::OutputPath path() const override {
		arietta::OutputPath p;
		p.text = "test output";
		p.device = "Test DAC";
		std::lock_guard lock(s_->mutex);
		p.device_bits = s_->device_bits;
		p.exact = p.verified = p.unchanged = s_->exact;
		// Its volume, as a real output's own stage applies it to PCM.
		if (!s_->streams.empty() && s_->streams.back().format.kind == arietta::SampleKind::PCM) p.own_gain = s_->gain;
		if (s_->system_rate && !s_->streams.empty() && s_->streams.back().format.kind == arietta::SampleKind::PCM) {
			p.system_rate = s_->system_rate;
			p.resampled = s_->streams.back().format.rate != s_->system_rate;
			if (p.resampled) p.text += ", resampled by the sound system";
			p.changes = p.resampled ? 1 : 0;
		}
		return p;
	}

private:
	std::shared_ptr<State> s_;
	arietta::AudioFormat fmt_;
};

}  // namespace fake
