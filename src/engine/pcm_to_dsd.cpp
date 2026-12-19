// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/pcm_to_dsd.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include "engine/dsd_to_pcm.h"

namespace arietta {

// --- Doubling the rate ---
//
// Between every two samples a new one is put, and the low-pass makes it what the music is
// there. With the filter h at the doubled rate (gain 2, an odd number of points, so that its
// delay is a whole number of samples), the samples made from input sample n are
//   even: sum of h[2k] x[n-k],   odd: sum of h[2k+1] x[n-k].

PcmToDsd::Doubler::Doubler(double out_rate, double pass_hz, double stop_hz) {
	size_t taps = lowpass_length(out_rate, pass_hz, stop_hz, 120.0);
	if (taps % 2 == 0) ++taps;
	const std::vector<double> h = design_lowpass_taps(out_rate, pass_hz, stop_hz, 120.0, taps);
	std::vector<double> even, odd;
	for (size_t i = 0; i < h.size(); ++i) (i % 2 == 0 ? even : odd).push_back(2.0 * h[i]);
	// Kept the other way round, so that the sums run forwards over the samples (oldest first).
	even_.assign(even.rbegin(), even.rend());
	odd_.assign(odd.rbegin(), odd.rend());
	reach_ = even_.size();                           // one more than odd_ has
	delay_ = (taps - 1) / 2;
	reset();
}

void PcmToDsd::Doubler::reset() {
	past_.assign(reach_ - 1, 0.0);
	skip_ = delay_;
	taken_ = given_ = 0;
}

void PcmToDsd::Doubler::feed(const double* in, size_t count, std::vector<double>& out) {
	if (count == 0) return;
	const size_t before = past_.size();              // reach_ - 1 samples from before
	past_.resize(before + count);
	if (in) std::copy(in, in + count, past_.begin() + (ptrdiff_t)before);
	else std::fill(past_.begin() + (ptrdiff_t)before, past_.end(), 0.0);
	const size_t n_even = even_.size(), n_odd = odd_.size();
	const double* even = even_.data();
	const double* odd = odd_.data();
	const size_t at = out.size();
	out.resize(at + 2 * count);
	double* to = out.data() + at;
	for (size_t i = 0; i < count; ++i) {
		// The samples this one and its `reach_ - 1` forerunners: x[0] the oldest, x[reach_ - 1] the new one.
		const double* x = past_.data() + i;
		// Two sums side by side for each of the two samples made, four in one loop, so that each
		// addition need not wait for the one before (as in the resampler and DsdToPcm).
		double a0 = 0, a1 = 0, b0 = 0, b1 = 0;
		size_t k = 0;
		for (const size_t both = std::min(n_even, n_odd); k + 2 <= both; k += 2) {
			a0 += even[k] * x[k];
			b0 += odd[k] * x[k + 1];
			a1 += even[k + 1] * x[k + 1];
			b1 += odd[k + 1] * x[k + 2];
		}
		for (size_t j = k; j < n_even; ++j) a0 += even[j] * x[j];
		for (size_t j = k; j < n_odd; ++j) b0 += odd[j] * x[j + 1];
		to[2 * i] = a0 + a1;
		to[2 * i + 1] = b0 + b1;
	}
	// The filter's delay is left out at the start.
	const size_t made = 2 * count;
	const size_t drop = std::min<size_t>(skip_, made);
	skip_ -= drop;
	if (drop > 0) std::copy(to + drop, to + made, to);
	out.resize(at + made - drop);
	given_ += made - drop;
	past_.erase(past_.begin(), past_.end() - (ptrdiff_t)(reach_ - 1));
}

void PcmToDsd::Doubler::process(const std::vector<double>& in, std::vector<double>& out) {
	taken_ += in.size();
	feed(in.data(), in.size(), out);
}

void PcmToDsd::Doubler::finish(std::vector<double>& out) {
	// Silence follows until every sample taken in has given its two; no more than that is kept.
	const uint64_t want = 2 * taken_;
	if (given_ >= want) return;
	const size_t before = out.size();
	const size_t owed = (size_t)(want - given_);
	while (given_ < want) feed(nullptr, (size_t)(want - given_ + 1) / 2 + (skip_ + 1) / 2, out);
	out.resize(before + owed);
	given_ = want;
}

// --- Several channels at once ---
//
// A handful of threads that wait to be given one job for each of n numbers and say when all are
// done. The caller's own thread takes part.

class PcmToDsd::Workers {
public:
	explicit Workers(unsigned count) {
		for (unsigned i = 0; i < count; ++i) threads_.emplace_back([this] { serve(); });
	}
	~Workers() {
		{
			std::lock_guard lock(mutex_);
			leaving_ = true;
		}
		wake_.notify_all();
		for (std::thread& t : threads_) t.join();
	}
	void run(unsigned n, const std::function<void(unsigned)>& job) {
		{
			std::lock_guard lock(mutex_);
			job_ = &job;
			next_ = 0;
			count_ = n;
			open_ = n;
		}
		wake_.notify_all();
		take_part();
		std::unique_lock lock(mutex_);
		done_.wait(lock, [&] { return open_ == 0; });
		job_ = nullptr;
	}

private:
	// Takes numbers until none is left.
	void take_part() {
		for (;;) {
			unsigned mine;
			const std::function<void(unsigned)>* job;
			{
				std::lock_guard lock(mutex_);
				if (!job_ || next_ >= count_) return;
				mine = next_++;
				job = job_;
			}
			(*job)(mine);
			std::lock_guard lock(mutex_);
			if (--open_ == 0) done_.notify_all();
		}
	}
	void serve() {
		for (;;) {
			{
				std::unique_lock lock(mutex_);
				wake_.wait(lock, [&] { return leaving_ || (job_ && next_ < count_); });
				if (leaving_) return;
			}
			take_part();
		}
	}
	std::mutex mutex_;
	std::condition_variable wake_, done_;
	std::vector<std::thread> threads_;
	const std::function<void(unsigned)>* job_ = nullptr;
	unsigned next_ = 0, count_ = 0, open_ = 0;
	bool leaving_ = false;
};

// --- The converter ---

double PcmToDsd::look_ahead_ns() {
	// A quiet tone through the modulator that looks ahead, three times; the quickest counts (the
	// first may meet a processor still at its slowest clock).
	static const double measured = [] {
		const double rate = 2822400;
		const ModulatorDesign design = ModulatorDesign::make(8, rate, 20000, 1.4);
		const size_t n = 1 << 15;
		std::vector<double> in(n);
		for (size_t i = 0; i < n; ++i) in[i] = 0.25 * std::sin(2 * 3.14159265358979323846 * 1000.0 * (double)i / rate);
		std::vector<uint8_t> out(n / 8);
		double best = 1e9;
		for (int round = 0; round < 3; ++round) {
			DsdModulator m(design, true);
			const auto start = std::chrono::steady_clock::now();
			m.process(in.data(), n, out.data());
			best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / (double)n);
		}
		return best;
	}();
	return measured;
}

bool PcmToDsd::look_ahead_keeps_up(uint32_t dsd_rate, unsigned channels) {
	if (dsd_rate > 2 * 2822400 || channels == 0) return false;
	// The channels are worked on side by side, as many at once as there are cores (eight at most).
	const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
	const unsigned at_once = std::min({channels, cores, 8u});
	const unsigned each = (channels + at_once - 1) / at_once;
	return look_ahead_ns() * 1e-9 * dsd_rate * each <= 0.5;
}

PcmToDsd::PcmToDsd(unsigned channels, uint32_t pcm_rate, uint32_t dsd_rate, const Options& options) : channels_(channels), pcm_rate_(pcm_rate), dsd_rate_(dsd_rate), level_(options.level) {
	if (channels == 0 || pcm_rate == 0 || dsd_rate % 2822400 != 0) return;
	const uint32_t multiple = dsd_rate / 2822400;
	if (multiple == 0 || (multiple & (multiple - 1)) != 0 || multiple > 8 || (uint64_t)pcm_rate * 4 > dsd_rate) return;
	// The lowest rate to double from: a power-of-two part of the DSD rate, and at least one and a
	// half times the PCM rate, so that the sharp filter has the room it needs.
	uint32_t base = dsd_rate;
	while (base % 2 == 0 && (uint64_t)(base / 2) * 2 >= (uint64_t)pcm_rate * 3) base /= 2;
	first_ = std::make_unique<Resampler>(channels, pcm_rate, base, Resampler::options_for(options.filter, true));
	if (!first_->valid()) return;
	pass_hz_ = first_->pass_hz();
	looks_ahead_ = options.look_ahead == LookAhead::Always || (options.look_ahead == LookAhead::WhereItKeepsUp && look_ahead_keeps_up(dsd_rate, channels));
	// The band the noise is kept out of. The plain modulator: DSD64's 20 kHz; at DSD128 30 kHz, not
	// 40, so that its room goes into the music's band (to 30 kHz at -146 dB, where 40 kHz left -130
	// dB everywhere below it, little more than DSD64's -125: measured with the modulator's dither, a
	// tone of 0.25), at the price of -108 dB from 30 to 40 kHz (DSD64 has -55 there), the ceiling at
	// 0.72; from DSD256 on 50 kHz (-161 dB below 20 kHz). The one that looks ahead: 20 kHz at DSD64
	// (-149 dB), 35 at DSD128 (-161 dB below 20 kHz, -158 to 35 kHz, -137 to 40, on the same scale;
	// 40 kHz left -154 below 20 kHz and -149 to 40, 30 kHz would leave -165 to 20 kHz and -130 from
	// 30 to 40). Measured as tools/measure.py measures it: -168 dB below 20 kHz, -167 from 20 to 30
	// kHz, -140 from 30 to 40, where a band of 40 kHz left -161, -159 and -156.
	const double band = options.band_hz > 0 ? options.band_hz
	                    : multiple == 1    ? 20000.0
	                    : multiple == 2    ? (looks_ahead_ ? 35000.0 : 30000.0)
	                                       : 50000.0;
	design_ = looks_ahead_ ? ModulatorDesign::make(8, dsd_rate, band, kLookAheadGain) : ModulatorDesign::make(options.order, dsd_rate, band, options.peak_gain);
	if (!design_.valid()) return;
	// What the first stage lets through ends at half the PCM rate (a gentle filter: a little
	// above); the copy a doubling leaves begins at the rate doubled from minus that.
	const double top = std::max(pcm_rate / 2.0, first_->stop_hz());
	for (unsigned c = 0; c < channels; ++c) {
		lanes_.emplace_back(design_, looks_ahead_);
		for (uint64_t rate = base; rate < dsd_rate; rate *= 2) lanes_.back().doublers.emplace_back((double)rate * 2, top, (double)rate - top);
	}
	const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
	if (channels > 1 && cores > 1) workers_ = std::make_shared<Workers>(std::min({channels - 1, cores - 1, 7u}));
	valid_ = true;
}

void PcmToDsd::reset() {
	if (!valid_) return;
	first_->reset();
	for (Lane& lane : lanes_) {
		for (Doubler& d : lane.doublers) d.reset();
		lane.modulator.reset();
		lane.ready.clear();
		lane.fed = 0;
	}
	taken_ = given_bytes_ = 0;
}

uint64_t PcmToDsd::overloads() const {
	uint64_t sum = 0;
	for (const Lane& lane : lanes_) sum += lane.modulator.overloads();
	return sum;
}

uint64_t PcmToDsd::rounded_off() const {
	uint64_t sum = 0;
	for (const Lane& lane : lanes_) sum += lane.rounded;
	return sum;
}

size_t PcmToDsd::held() const {
	const uint64_t due = taken_ * dsd_rate_ / pcm_rate_ / 8;
	return due > given_bytes_ ? (size_t)(due - given_bytes_) : 0;
}

// One channel: what the first stage made of it is doubled up to the DSD rate, and whole bytes
// are made of what is ready. At the end the stages give what they still owe, the samples are
// cut to the input's length (`whole`), and the last byte is filled up with silence.
void PcmToDsd::lane_work(unsigned channel, const std::vector<double>& base, bool to_the_end, uint64_t whole) {
	Lane& lane = lanes_[channel];
	const size_t base_frames = base.size() / channels_;
	std::vector<double>* from = &lane.a;
	std::vector<double>* to = &lane.b;
	from->resize(base_frames);
	for (size_t i = 0; i < base_frames; ++i) (*from)[i] = base[i * channels_ + channel];
	for (Doubler& d : lane.doublers) {
		to->clear();
		d.process(*from, *to);
		if (to_the_end) d.finish(*to);
		std::swap(from, to);
	}
	std::vector<double>& r = lane.ready;
	r.insert(r.end(), from->begin(), from->end());
	if (to_the_end) {
		const uint64_t made = lane.fed + r.size();
		if (made > whole) r.resize(r.size() - (size_t)std::min<uint64_t>(made - whole, r.size()));
		if (r.size() % 8 != 0) r.resize(r.size() + 8 - r.size() % 8, 0.0);
	}
	const size_t bytes = r.size() / 8;
	for (size_t i = 0; i < bytes * 8; ++i) {
		const double a = std::fabs(r[i]);
		if (a > kKnee) {
			// Rounded off towards the ceiling: beyond the knee the level still rises, ever more slowly.
			const double room = kCeiling - kKnee;
			const double v = kKnee + room * std::tanh((a - kKnee) / room);
			r[i] = r[i] < 0 ? -v : v;
			++lane.rounded;
		}
	}
	// (The modulator that looks ahead holds its last 8 bytes back until the end.)
	lane.bytes.resize(bytes + DsdModulator::kLookAhead / 8);
	size_t given = lane.modulator.process(r.data(), bytes * 8, lane.bytes.data());
	if (to_the_end) given += lane.modulator.finish(lane.bytes.data() + given);
	lane.bytes.resize(given);
	lane.fed += bytes * 8;
	r.erase(r.begin(), r.begin() + (ptrdiff_t)(bytes * 8));
}

void PcmToDsd::work(const std::vector<double>& base, bool to_the_end, uint64_t whole, std::vector<uint8_t>& out) {
	if (workers_) workers_->run(channels_, [&](unsigned c) { lane_work(c, base, to_the_end, whole); });
	else
		for (unsigned c = 0; c < channels_; ++c) lane_work(c, base, to_the_end, whole);
	// The channels' bytes side by side.
	const size_t bytes = lanes_[0].bytes.size();
	const size_t at = out.size();
	out.resize(at + bytes * channels_);
	for (unsigned c = 0; c < channels_; ++c) {
		const uint8_t* from = lanes_[c].bytes.data();
		uint8_t* to = out.data() + at + c;
		for (size_t i = 0; i < bytes; ++i) to[i * channels_] = from[i];
	}
	given_bytes_ += bytes;
}

void PcmToDsd::process(const double* in, size_t frames, std::vector<uint8_t>& out) {
	if (!valid_ || frames == 0) return;
	taken_ += frames;
	scaled_.assign(in, in + frames * channels_);
	for (double& v : scaled_) v *= level_;
	based_.clear();
	first_->process(scaled_.data(), frames, based_);
	work(based_, false, 0, out);
}

void PcmToDsd::finish(std::vector<uint8_t>& out) {
	if (!valid_) return;
	based_.clear();
	first_->finish(based_);
	// As many samples as the input's length comes to, no more (the first stage rounds up).
	work(based_, true, (taken_ * dsd_rate_ + pcm_rate_ - 1) / pcm_rate_, out);
	reset();
}

}  // namespace arietta
