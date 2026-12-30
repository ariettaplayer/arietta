// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/tap.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "engine/downmix.h"
#include "engine/dsd_to_pcm.h"

namespace arietta {

namespace {

// What of the copy is kept whole: the same share of its rate as 20 kHz is of 44.1 kHz.
constexpr double kKeep = 20000.0 / 44100.0;
// The copy's rate is the stream's, halved while that leaves at least this.
constexpr double kLowestRate = 32000.0;
// The wide copy's, which has all that is to be seen up to 40 kHz.
constexpr double kLowestWide = 88200.0;

float le_s16(const uint8_t* p) { return (float)(int16_t)(uint16_t)(p[0] | (p[1] << 8)) * (1.0f / 32768.0f); }
float le_s32(const uint8_t* p) {
	const uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	return (float)((double)(int32_t)v * (1.0 / 2147483648.0));
}
float le_f32(const uint8_t* p) {
	const uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	// Invalid floating samples would poison the meter envelopes long
	// after the bad frame. This check affects only the display copy.
	const float sample = std::bit_cast<float>(v);
	return std::abs(sample) <= 1e6f ? sample : 0.f;
}

float le_f64(const uint8_t* p) {
	uint64_t u = 0;
	for (int k = 7; k >= 0; --k) u = (u << 8) | p[k];
	const double sample = std::bit_cast<double>(u);
	return std::abs(sample) <= 1e6 ? float(sample) : 0.f;
}

}  // namespace

// --- Halver ---

Halver::Halver(double rate_in, double keep_hz, double stop_db) : rate_in_(rate_in) {
	// Pass to keep_hz, stop from where sound would fold to below keep_hz: the two lie alike on
	// both sides of a quarter of the rate, which makes every second point of the filter zero.
	keep_hz = std::min(keep_hz, rate_in * 0.24);
	const double stop_hz = rate_in / 2 - keep_hz;
	size_t taps = lowpass_length(rate_in, keep_hz, stop_hz, stop_db);
	while (taps % 4 != 3) ++taps;                 // so that the outermost points are not among the zeros
	const std::vector<double> h = design_lowpass_taps(rate_in, keep_hz, stop_hz, stop_db, taps);
	taps_ = taps;
	const size_t c = (taps - 1) / 2;
	double sum = h[c];
	for (size_t j = 1; j <= c; j += 2) sum += 2 * h[c + j];
	centre_ = (float)(h[c] / sum);
	for (size_t j = 1; j <= c; j += 2) side_.push_back((float)(h[c + j] / sum));
	reset();
}

void Halver::reset() {
	line_.assign(taps_ - 1, 0.0f);
	even_ = true;
}

void Halver::run(const float* in, size_t n, std::vector<float>& out) {
	if (n == 0) return;
	const size_t before = taps_ - 1;
	line_.resize(before + n);
	std::memcpy(line_.data() + before, in, n * sizeof(float));
	const size_t c = (taps_ - 1) / 2;
	const size_t sides = side_.size();
	out.reserve(out.size() + n / 2 + 1);
	for (size_t i = even_ ? 0 : 1; i < n; i += 2) {
		const float* mid = line_.data() + before + i - c;
		float sum = centre_ * mid[0];
		for (size_t s = 0; s < sides; ++s) {
			const ptrdiff_t j = (ptrdiff_t)(2 * s + 1);
			sum += side_[s] * (mid[-j] + mid[j]);
		}
		out.push_back(sum);
	}
	if (n % 2 != 0) even_ = !even_;
	std::memmove(line_.data(), line_.data() + n, before * sizeof(float));
	line_.resize(before);
}

// --- TapFeed ---

double TapFeed::rate_for(const AudioFormat& fmt) {
	// A coded stream for a receiver is not sound that could be looked at: nothing is copied of it.
	if (fmt.kind == SampleKind::Coded) return 0;
	if (fmt.rate == 0 || fmt.channels == 0 || fmt.channels > kMaxChannels) return 0;
	double rate = fmt.kind == SampleKind::DSD ? fmt.rate / 8.0 : (double)fmt.rate;
	while (rate / 2 >= kLowestRate) rate /= 2;
	return rate;
}

double TapFeed::wide_rate_for(const AudioFormat& fmt) {
	const double least = rate_for(fmt);
	if (least == 0) return 0;
	double rate = fmt.kind == SampleKind::DSD ? fmt.rate / 8.0 : (double)fmt.rate;
	while (rate / 2 >= kLowestWide) rate /= 2;
	return rate > least ? rate : 0;
}

TapFeed::TapFeed(const AudioFormat& fmt) : fmt_(fmt) {
	rate_ = rate_for(fmt);
	if (rate_ == 0) return;
	wide_rate_ = wide_rate_for(fmt);
	const uint32_t ch = fmt.channels;

	// What of each channel goes to the left and to the right.
	mix_.assign(2 * ch, 0.0f);
	if (ch == 1) {
		mix_[0] = mix_[1] = 1.0f;
	} else if (ch == 2) {
		mix_[0] = 1.0f;
		mix_[2 + 1] = 1.0f;
	} else {
		const MixMatrix m = mix_matrix(fmt.speakers(), ch, default_layout(2), 2);
		if (m.valid()) {
			// As the mix is, without the lowering that keeps a mix for the ears from clipping:
			// nothing can clip here, and a voice in the middle is to look as loud as it is.
			const double back = std::pow(10.0, m.lowered_db / 20.0);
			for (uint32_t o = 0; o < 2; ++o)
				for (uint32_t i = 0; i < ch; ++i) mix_[o * ch + i] = (float)(m.at(o, i) * back);
		} else {
			for (uint32_t i = 0; i < ch; ++i) mix_[(i % 2) * ch + i] = 1.0f / (float)((ch + 1) / 2);
		}
	}

	double rate = fmt.rate;
	if (fmt.kind == SampleKind::DSD) {
		// A filter over the bits, one sample out for every byte: four averages of eight bits,
		// one after the other. It is deaf exactly where the bits' noise would fold down from
		// (around the multiples of the new rate), and costs four looks into a table a byte.
		std::vector<double> h{1.0};
		for (int pass = 0; pass < 4; ++pass) {
			std::vector<double> next(h.size() + 7, 0.0);
			for (size_t i = 0; i < h.size(); ++i)
				for (size_t k = 0; k < 8; ++k) next[i + k] += h[i] / 8.0;
			h = std::move(next);
		}
		const size_t middle = (h.size() - 1) / 2;       // 14
		reach_ = (h.size() + 7) / 8;                     // 4 bytes
		h.resize(reach_ * 8, 0.0);
		table_.assign(reach_ * 256, 0.0f);
		// Byte j of the reach (0: the oldest), its bits from the highest (the earliest) down.
		for (size_t j = 0; j < reach_; ++j)
			for (unsigned v = 0; v < 256; ++v) {
				double sum = 0;
				for (unsigned b = 0; b < 8; ++b) sum += h[8 * j + b] * (((v >> (7 - b)) & 1) != 0 ? 2.0 : -2.0);
				table_[j * 256 + v] = (float)sum;
			}
		last_.assign((size_t)ch * (reach_ - 1), fmt.silence_byte());
		// The sample for byte m stands for bit 8m; the filter's middle lies this many bits earlier.
		delay_ += (double)(8 * (reach_ - 1) - middle) / fmt.rate;
		rate = fmt.rate / 8.0;
	}
	wide_delay_ = delay_;
	while (rate > rate_ * 1.5) {
		// (What comes before the wide copy leaves whole what that is to show.)
		const bool wide = wide_rate_ > 0 && rate > wide_rate_ * 1.5;
		const double keep = kKeep * (wide ? wide_rate_ : rate_);
		halvers_.push_back({Halver(rate, keep), Halver(rate, keep)});
		delay_ += halvers_.back()[0].delay_seconds();
		if (wide) wide_after_ = halvers_.size(), wide_delay_ = delay_;
		rate /= 2;
	}
}

void TapFeed::reset() {
	for (auto& stage : halvers_)
		for (auto& h : stage) h.reset();
	if (!last_.empty()) std::fill(last_.begin(), last_.end(), fmt_.silence_byte());
}

void TapFeed::run(const uint8_t* data, size_t bytes, std::vector<float>& left, std::vector<float>& right,
                  std::vector<float>* wide_left, std::vector<float>* wide_right) {
	if (rate_ == 0) return;
	const uint32_t ch = fmt_.channels;
	const size_t frame = fmt_.frame_bytes();
	const size_t n = frame > 0 ? bytes / frame : 0;
	if (n == 0) return;
	a_[0].assign(n, 0.0f);
	a_[1].assign(n, 0.0f);

	if (fmt_.kind == SampleKind::DSD) {
		const size_t before = reach_ - 1;
		for (uint32_t c = 0; c < ch; ++c) {
			const float to_left = mix_[c], to_right = mix_[ch + c];
			uint8_t* last = last_.data() + (size_t)c * before;
			one_.resize(n);
			// The first samples reach back into the bytes of the time before.
			const size_t head = std::min(n, before);
			for (size_t i = 0; i < head; ++i) {
				float sum = 0;
				for (size_t j = 0; j < reach_; ++j) {
					// Byte j of the reach is byte i - (reach - 1) + j of these.
					const ptrdiff_t at = (ptrdiff_t)i - (ptrdiff_t)before + (ptrdiff_t)j;
					const uint8_t v = at < 0 ? last[(ptrdiff_t)before + at] : data[(size_t)at * ch + c];
					sum += table_[j * 256 + v];
				}
				one_[i] = sum;
			}
			if (reach_ == 4) {
				const float* t0 = table_.data();
				const float* t1 = t0 + 256;
				const float* t2 = t1 + 256;
				const float* t3 = t2 + 256;
				const uint8_t* p = data + c;
				for (size_t i = head; i < n; ++i) {
					const uint8_t* q = p + (i - 3) * ch;
					one_[i] = t0[q[0]] + t1[q[ch]] + t2[q[2 * ch]] + t3[q[3 * ch]];
				}
			} else {
				for (size_t i = head; i < n; ++i) {
					float sum = 0;
					for (size_t j = 0; j < reach_; ++j) sum += table_[j * 256 + data[(i - before + j) * ch + c]];
					one_[i] = sum;
				}
			}
			// The bytes before the next ones.
			if (n >= before) {
				for (size_t k = 0; k < before; ++k) last[k] = data[(n - before + k) * ch + c];
			} else {
				std::memmove(last, last + n, before - n);
				for (size_t k = 0; k < n; ++k) last[before - n + k] = data[k * ch + c];
			}
			if (to_left != 0)
				for (size_t i = 0; i < n; ++i) a_[0][i] += to_left * one_[i];
			if (to_right != 0)
				for (size_t i = 0; i < n; ++i) a_[1][i] += to_right * one_[i];
		}
	} else {
		const size_t width = frame / ch;
		float (*const sample)(const uint8_t*) = fmt_.pcm == PcmFormat::S16 ? le_s16 : fmt_.pcm == PcmFormat::S32 ? le_s32 : fmt_.pcm == PcmFormat::F64 ? le_f64 : le_f32;
		for (uint32_t c = 0; c < ch; ++c) {
			const float to_left = mix_[c], to_right = mix_[ch + c];
			if (to_left == 0 && to_right == 0) continue;
			const uint8_t* p = data + c * width;
			for (size_t i = 0; i < n; ++i, p += frame) {
				const float v = sample(p);
				a_[0][i] += to_left * v;
				a_[1][i] += to_right * v;
			}
		}
	}

	for (size_t stage = 0; stage < halvers_.size(); ++stage) {
		if (stage == wide_after_ && wide_rate_ > 0 && wide_left && wide_right) {
			wide_left->insert(wide_left->end(), a_[0].begin(), a_[0].end());
			wide_right->insert(wide_right->end(), a_[1].begin(), a_[1].end());
		}
		for (int side = 0; side < 2; ++side) {
			b_[side].clear();
			halvers_[stage][(size_t)side].run(a_[side].data(), a_[side].size(), b_[side]);
			a_[side].swap(b_[side]);
		}
	}
	left.insert(left.end(), a_[0].begin(), a_[0].end());
	right.insert(right.end(), a_[1].begin(), a_[1].end());
}

// --- Tap ---

std::atomic<uint64_t> Tap::stretches_{0};

namespace {
// How far back the output's reports are looked at for where it is.
constexpr double kLook = 0.5;
}  // namespace

void Tap::want(bool wanted) {
	std::lock_guard lock(mutex_);
	if (wanted_.exchange(wanted) == wanted) return;
	// Switched on, the copy begins a little before what is heard, from the bytes kept, else
	// with what is written next; switched off, it is let go of.
	started_ = false;
	stretch_ = 0;
	seen_.clear();
	if (!wanted) {
		feed_.reset();
		copy_ = {};
		wide_ = {};
		return;
	}
	const size_t frame = fmt_.frame_bytes();
	const double per_second = fmt_.frame_rate() * (double)frame;
	if (!open_ || raw_have_ == 0 || frame == 0 || per_second <= 0) return;
	const uint64_t oldest = raw_have_ - std::min<uint64_t>(raw_have_, raw_size_);
	const double want_from = (played_now() - kLookBack - raw_at_) * per_second;
	uint64_t from = want_from <= 0 ? 0 : (uint64_t)want_from / frame * frame;
	from = std::clamp(from, oldest, raw_have_);
	fresh_stretch(raw_at_ + (double)from / per_second);
	if (!started_) return;
	while (from < raw_have_) {
		const size_t at = (size_t)(from % raw_size_);
		const size_t count = (size_t)std::min<uint64_t>(raw_have_ - from, raw_size_ - at);
		copy(raw_.get() + at, count);
		from += count;
	}
}

void Tap::begin(const void* who, const AudioFormat& fmt, std::function<double()> played) {
	std::lock_guard lock(mutex_);
	who_ = who;
	fmt_ = fmt;
	played_ = std::move(played);
	open_ = true;
	paused_ = false;
	started_ = false;
	stretch_ = 0;
	feed_.reset();
	raw_have_ = 0;
	const size_t frame = fmt.frame_bytes();
	// As much as the copy itself keeps (kSeconds of the stream), never more than kRawBytes: CD
	// audio needs 5.6 MB of it, not 16 MiB.
	const double per_second = fmt.frame_rate() * (double)frame;
	const size_t wanted = per_second > 0 ? (size_t)std::min((double)kRawBytes, std::ceil(kSeconds * per_second)) : kRawBytes;
	raw_size_ = frame ? wanted / frame * frame : 0;
}

void Tap::end(const void* who) {
	std::lock_guard lock(mutex_);
	if (who != who_) return;
	who_ = nullptr;
	open_ = false;
	started_ = false;
	stretch_ = 0;
	played_ = nullptr;
	raw_have_ = 0;
	raw_.reset();
	raw_allocated_ = 0;
}

void Tap::cut(const void* who) {
	std::lock_guard lock(mutex_);
	if (who != who_) return;
	started_ = false;
	stretch_ = 0;
	raw_have_ = 0;
}

void Tap::pause(const void* who, bool paused) {
	std::lock_guard lock(mutex_);
	if (who != who_) return;
	paused_ = paused;
	seen_.clear();
}

void Tap::fresh_stretch(double at) {
	if (!feed_) feed_ = std::make_unique<TapFeed>(fmt_);
	else feed_->reset();
	if (feed_->rate() == 0) return;
	copy_.begin((size_t)(kSeconds * feed_->rate()));
	wide_.begin((size_t)(kSeconds * feed_->wide_rate()));
	stretch_ = ++stretches_;
	started_ = true;
	start_ = at;
	seen_.clear();
	step_ = 0;
	last_at_ = 0;
}

void Tap::keep_raw(const uint8_t* data, size_t bytes, double at) {
	if (raw_size_ == 0) return;
	// raw_have_ bounds every read. Avoid clearing 16 MiB on the first write.
	if (!raw_ || raw_allocated_ != raw_size_) {
		raw_ = std::make_unique_for_overwrite<uint8_t[]>(raw_size_);
		raw_allocated_ = raw_size_;
	}
	if (raw_have_ == 0) raw_at_ = at;
	size_t done = 0;
	if (bytes > raw_size_) {
		done = bytes - raw_size_;
		raw_have_ += done;
	}
	while (done < bytes) {
		const size_t to = (size_t)(raw_have_ % raw_size_);
		const size_t count = std::min(bytes - done, raw_size_ - to);
		std::memcpy(raw_.get() + to, data + done, count);
		done += count;
		raw_have_ += count;
	}
}

void Tap::copy(const uint8_t* data, size_t bytes) {
	for (Ring* ring : {&copy_, &wide_})
		for (auto& side : ring->fresh) side.clear();
	feed_->run(data, bytes, copy_.fresh[0], copy_.fresh[1], &wide_.fresh[0], &wide_.fresh[1]);
	copy_.put();
	wide_.put();
}

void Tap::Ring::begin(size_t samples) {
	have = 0;
	if (samples == size) return;
	size = samples;
	if (size == 0) std::vector<float>().swap(left), std::vector<float>().swap(right);
	left.assign(size, 0.0f);
	right.assign(size, 0.0f);
}

void Tap::Ring::put() {
	const size_t n = fresh[0].size();
	if (size == 0) return;
	size_t done = 0;
	// More than the ring holds at once: only the end of it is kept.
	if (n > size) {
		done = n - size;
		have += (int64_t)done;
	}
	while (done < n) {
		const size_t to = (size_t)(have % (int64_t)size);
		const size_t count = std::min(n - done, size - to);
		std::memcpy(left.data() + to, fresh[0].data() + done, count * sizeof(float));
		std::memcpy(right.data() + to, fresh[1].data() + done, count * sizeof(float));
		done += count;
		have += (int64_t)count;
	}
}

void Tap::put(const void* who, const uint8_t* data, size_t bytes, double at) {
	std::lock_guard lock(mutex_);
	if (who != who_ || !open_) return;
	keep_raw(data, bytes, at);
	if (!wanted()) return;
	if (!started_) fresh_stretch(at);
	if (!started_) return;
	copy(data, bytes);
}

double Tap::played_now() const { return played_ ? played_() : 0.0; }

TapMoment Tap::moment(double now) {
	std::lock_guard lock(mutex_);
	TapMoment m;
	if (!open_ || !started_ || !feed_) return m;
	m.stretch = stretch_;
	m.rate = feed_->rate();
	m.have = copy_.have;
	m.paused = paused_;
	m.dsd = fmt_.kind == SampleKind::DSD;
	const double played = played_now();
	double at = played;
	if (!paused_) {
		// The output counts by the buffer its device takes; right after it counted, it is as far
		// ahead of the clock as it really is, and less so until it counts again.
		double step = 0;
		if (!seen_.empty()) step = (played - now) - seen_.back().ahead + (now - seen_.back().now);
		seen_.push_back({now, played - now});
		size_t old = 0;
		while (old < seen_.size() && now - seen_[old].now > kLook) ++old;
		seen_.erase(seen_.begin(), seen_.begin() + (ptrdiff_t)old);
		double ahead = seen_.front().ahead;
		for (const Seen& s : seen_) ahead = std::max(ahead, s.ahead);
		at = now + ahead;
		// An output that stands still (it ran out of audio, or the stream is at its end) is not
		// run away from: no further than one of its steps beyond what it says.
		if (step > 0) step_ = std::max(step, step_ * 0.98);
		at = std::min(at, played + std::min(std::max(step_, 0.005) * 1.5, 0.25));
		// And never a little back: that would be seen as a stutter.
		if (at < last_at_ && last_at_ - at < 0.05) at = last_at_;
	}
	last_at_ = at;
	m.heard = (at - start_ + feed_->delay_seconds()) * m.rate;
	// Below zero where the copy began later than what is being heard (somebody began to look in
	// mid-stream): there is silence to look at until the listener gets there.
	m.heard = std::min(m.heard, (double)m.have);
	m.wide_rate = m.rate, m.wide_heard = m.heard;
	if (feed_->wide_rate() > 0) {
		m.wide_rate = feed_->wide_rate();
		m.wide_heard = std::min((at - start_ + feed_->wide_delay_seconds()) * m.wide_rate, (double)wide_.have);
	}
	return m;
}

bool Tap::read(uint64_t stretch, int64_t from, size_t count, float* left, float* right) const {
	std::lock_guard lock(mutex_);
	const bool is = started_ && stretch != 0 && stretch == stretch_;
	copy_.read(is, from, count, left, right);
	return is;
}

bool Tap::read_wide(uint64_t stretch, int64_t from, size_t count, float* left, float* right) const {
	std::lock_guard lock(mutex_);
	const bool is = started_ && stretch != 0 && stretch == stretch_;
	(wide_.size > 0 ? wide_ : copy_).read(is, from, count, left, right);
	return is;
}

void Tap::Ring::read(bool is, int64_t from, size_t count, float* l, float* r) const {
	// The output writer shares this lock. Copy the available part in at
	// most two spans, padding before the oldest frame and past the newest.
	const int64_t oldest = std::max<int64_t>(0, have - (int64_t)size);
	size_t done = 0;
	if (is && from < oldest) {
		done = (size_t)std::min<uint64_t>(count, uint64_t(oldest) - uint64_t(from));
		std::fill_n(l, done, 0.f);
		std::fill_n(r, done, 0.f);
		from = oldest;
	}
	if (is && done < count && from < have) {
		size_t place = (size_t)(from % (int64_t)size);
		size_t remaining = std::min(count - done, (size_t)(have - from));
		while (remaining) {
			const size_t n = std::min(remaining, size - place);
			std::copy_n(left.data() + place, n, l + done);
			std::copy_n(right.data() + place, n, r + done);
			done += n;
			remaining -= n;
			place = 0;
		}
	}
	if (done < count) {
		std::fill_n(l + done, count - done, 0.f);
		std::fill_n(r + done, count - done, 0.f);
	}
}

// --- TapOutput ---

TapOutput::TapOutput(std::unique_ptr<Output> inner, std::shared_ptr<Tap> tap) : inner_(std::move(inner)), tap_(std::move(tap)) {}

TapOutput::~TapOutput() { tap_->end(this); }

bool TapOutput::open(const AudioFormat& fmt, std::string* error) {
	if (!inner_->open(fmt, error)) return false;
	Output* const out = inner_.get();
	tap_->begin(this, fmt, [out] {
		const double per_second = out->bytes_per_second();
		return per_second > 0 ? (double)out->played_bytes() / per_second : 0.0;
	});
	return true;
}

void TapOutput::close() {
	tap_->end(this);
	inner_->close();
}

bool TapOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	// Also while nobody looks: the tap keeps the bytes as they came, for a look begun later.
	const double per_second = inner_->bytes_per_second();
	tap_->put(this, data, bytes, per_second > 0 ? (double)inner_->written_bytes() / per_second : 0.0);
	return inner_->write(data, bytes, abort);
}

void TapOutput::discard() {
	inner_->discard();
	tap_->cut(this);
}

void TapOutput::set_paused(bool paused) {
	inner_->set_paused(paused);
	tap_->pause(this, paused);
}

std::optional<bool> TapOutput::paused_there(std::string* words) {
	const std::optional<bool> paused = inner_->paused_there(words);
	if (paused) tap_->pause(this, *paused);
	return paused;
}

}  // namespace arietta
