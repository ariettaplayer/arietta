// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_pictures.h"

#include <algorithm>
#include <cmath>
#include <complex>

#include "engine/tap.h"

using arietta::Tap;

namespace {
constexpr int kShown = 1600;    // samples across the oscilloscope: 33 ms at 48 kHz
constexpr int kPoints = 500;    // points of its line
}

SoundPictures::SoundPictures(std::shared_ptr<Tap> tap, QObject* parent)
    : QObject(parent), tap_(std::move(tap)), left_(kRate * 3 / 10, 0.f), right_(left_.size(), 0.f),
      smooth_(kBands, 0.f) {
	for (int c = 0; c < 2; ++c) {
		shown_[c].assign(kPoints, 0.f);
		wave_lr_shown_[c].assign(120, 0.f);
		channel_[c].assign(kBands, 0.f);
		power_[c].assign(kBands, 0.f);
	}
	timer_.setTimerType(Qt::PreciseTimer);
	timer_.setInterval(16);
	connect(&timer_, &QTimer::timeout, this, &SoundPictures::tick);
}

SoundPictures::~SoundPictures() {
	if (lookers_ > 0 && tap_) tap_->want(false);
}

void SoundPictures::look(bool looking, bool compact) {
	lookers_ = std::max(0, lookers_ + (looking ? 1 : -1));
	if (compact) compact_ = std::max(0, compact_ + (looking ? 1 : -1));
	// A floating picture alone needs fewer redraws. A full
	// picture takes priority while the two views change places.
	timer_.setInterval(lookers_ == compact_ ? 33 : 16);
	if (tap_) tap_->want(lookers_ > 0);
	if (lookers_ > 0 && !timer_.isActive()) {
		clock_.start();
		last_ = 0;
		timer_.start();
	} else if (lookers_ == 0) {
		timer_.stop();
	}
}

void SoundPictures::tick() {
	const double now = clock_.nsecsElapsed() / 1e9;
	const double dt = std::clamp(now - last_, 0.0, 0.25);
	last_ = now;
	step(dt);
}

void SoundPictures::step(double seconds) {
	const auto before = stretch_;
	const double previous = at_;
	if (!fetch()) return;
	if (before != stretch_) {
		// The last song's peaks and afterglow must not follow a jump or stop.
		for (auto& lines : lines_) lines.clear();
		lights_.fill(0);
		tone_ = 0.4f;
		centre_ = centre_mean_ = 0.45f;
		for (auto* values : {&shown_[0], &shown_[1], &smooth_, &channel_[0], &channel_[1], &power_[0], &power_[1], &notes_,
		                     &wave_lr_shown_[0], &wave_lr_shown_[1]})
			std::fill(values->begin(), values->end(), 0.f);
		for (int c = 0; c < 2; ++c) {
			hold_[c] = shown_peak_[c] = -120;
			vu_[c] = -20;
			vu_speed_[c] = vu_power_[c] = 0;
		}
		std::fill_n(bar_hold_, 48, 0.f);
		beat_ = loud_ = 0;
		level_ = 0.2f;
	}
	scopeLine();
	bassPulse(previous, before != stretch_);
	// A pop-out draws half as often. Time the filters and peak holds by
	// the audio covered, including a late redraw, instead of counting ticks.
	const double elapsed = before == stretch_ && at_ > previous ? at_ - previous : seconds;
	const double dt = std::clamp(elapsed, 0.0, 0.3);
	analyse(dt);
	levels(silent_ ? 0 : size_t(std::llround(dt * kRate)));
	emit changed();
}

// The longest window is the RMS meter's 300 ms. Keep that much of the copy,
// interpolated for display only. Freeze the picture when the output stands still.
bool SoundPictures::fetch() {
	arietta::TapMoment m;
	if (tap_) m = tap_->moment(clock_.isValid() ? clock_.nsecsElapsed() / 1e9 : 0);
	if (!m.stretch || m.rate <= 0) {
		if (silent_) return false;
		silent_ = true;
		stretch_ = 0;
		at_ = 0;
		std::fill(left_.begin(), left_.end(), 0.f);
		std::fill(right_.begin(), right_.end(), 0.f);
		return true;
	}
	if (stretch_ == m.stretch && (m.paused || at_ == m.heard / m.rate)) return false;
	const double ratio = m.rate / kRate;
	const double end = m.heard, begin = end - left_.size() * ratio;
	const int64_t from = int64_t(std::floor(begin)) - 1;
	const size_t count = size_t(std::ceil(end) - from) + 2;
	auto& l = input_l_;
	auto& r = input_r_;
	l.resize(count);
	r.resize(count);
	if (!tap_->read(m.stretch, from, count, l.data(), r.data())) return false;
	silent_ = false;
	stretch_ = m.stretch;
	at_ = m.heard / m.rate;
	for (size_t i = 0; i < left_.size(); ++i) {
		const double at = begin + i * ratio - from;
		const size_t k = std::min(count - 2, size_t(std::max(0.0, at)));
		const float f = float(at - double(k));
		left_[i] = l[k] + (l[k + 1] - l[k]) * f;
		right_[i] = r[k] + (r[k + 1] - r[k]) * f;
	}
	return true;
}

void SoundPictures::scopeLine() {
	// One gain and one time origin preserve relative level and phase. Trigger
	// on the louder channel so a hard pan or inverted pair still stands still.
	const size_t n = left_.size();
	float peak[2] = {};
	for (size_t i = n - 2400; i < n; ++i) {
		peak[0] = std::max(peak[0], std::abs(left_[i]));
		peak[1] = std::max(peak[1], std::abs(right_[i]));
	}
	const float loud = std::max({peak[0], peak[1], 0.02f});
	level_ += (loud - level_) * (loud > level_ ? 0.12f : 0.006f);
	const float gain = 0.88f / std::max(level_, loud);
	const auto& trigger = peak[0] >= peak[1] ? left_ : right_;
	size_t start = n - kShown;
	float lp = 0;
	for (size_t i = n - kShown - 2400; i < n - kShown; ++i) {
		const float prev = lp;
		lp += (trigger[i] - lp) * 0.05f;
		if (prev < 0 && lp >= 0) start = i;
	}

	for (int c = 0; c < 2; ++c) {
		const auto& ch = c ? right_ : left_;
		// Keep the signed peak in each interval, even between display pixels.
		const auto sample = [&](int p, int span, int count) {
			const size_t a = start + size_t(p) * span / count, b = start + size_t(p + 1) * span / count;
			float v = 0;
			for (size_t i = a; i < b; ++i)
				if (std::abs(ch[i]) > std::abs(v)) v = ch[i];
			return std::clamp(v * gain, -1.15f, 1.15f);
		};
		QList<QPointF> line;
		line.reserve(kPoints);
		auto& history = lines_[c];
		for (int p = 0; p < kPoints; ++p) {
			float& y = shown_[c][p];
			y += (sample(p, kShown, kPoints) - y) * (history.isEmpty() ? 1.f : 0.68f);
			line.append(QPointF(double(p) * kWidth / (kPoints - 1), kHeight * (0.5 - y * 0.41)));
		}
		history.prepend(QVariant::fromValue(line));
		while (history.size() > 4) history.removeLast();

		// The two crossbars show a shorter stretch of the same signal.
		wave_lr_[c].clear();
		for (int p = 0; p < 120; ++p) {
			float& y = wave_lr_shown_[c][p];
			y += (sample(p, 600, 120) - y) * 0.5f;
			wave_lr_[c].append(y);
		}
	}
}

QList<QPointF> SoundPictures::vectors(double seconds) const {
	// Rotate the stereo plane so mono is upright. Apply the same soft
	// limit to both axes: no corners from clipping one channel first.
	QList<QPointF> points;
	if (silent_ || !(seconds > 0)) return points;
	// Include the preceding endpoint so adjacent frames join without a gap.
	const int count = 1 + std::clamp(qRound(std::min(seconds, 0.05) * kRate), 1, kRate / 20);
	points.reserve(count);
	for (size_t i = left_.size() - count; i < left_.size(); ++i) {
		const double x = right_[i] - left_[i], y = -double(left_[i]) - right_[i];
		const double scale = 1 / std::sqrt(x * x + y * y + 1.44 * level_ * level_);
		points.append(QPointF(x * scale, y * scale));
	}
	return points;
}

namespace {
constexpr int kFftSize = 8192;

// All pictures use the same transform. Build the Hann window and the
// rotations for each butterfly stage once, when a picture first needs them.
struct FftPlan {
	float window[kFftSize];
	std::complex<float> rotation[kFftSize];

	FftPlan() {
		for (int i = 0; i < kFftSize; ++i)
			window[i] = 0.5f - 0.5f * std::cos(2 * float(M_PI) * i / (kFftSize - 1));
		for (int half = 1; half < kFftSize; half *= 2) {
			const float angle = -float(M_PI) / half;
			const std::complex<float> step(std::cos(angle), std::sin(angle));
			rotation[half] = 1;
			for (int k = 1; k < half; ++k)
				rotation[half + k] = rotation[half + k - 1] * step;
		}
	}
};

void fft(std::complex<float>* a, const FftPlan& plan) {
	constexpr size_t n = kFftSize;
	for (size_t i = 1, j = 0; i < n; ++i) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		for (size_t i = 0; i < n; i += len) {
			for (size_t k = 0; k < len / 2; ++k) {
				const auto u = a[i + k], v = a[i + k + len / 2] * plan.rotation[len / 2 + k];
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
			}
		}
	}
}
float x_of(double hz) { return float(std::log(hz / 20) / std::log(1000.0) * SoundPictures::kWidth); }   // 20 Hz to 20 kHz across
}

// Remove DC below about 20 Hz. Four one-pole filters at 250 Hz together
// roll off at 110 Hz, with only about 2.5 ms of delay in the bass.
double SoundPictures::Bass::Filter::sample(double value) {
	if (!std::isfinite(value)) value = 0;
	dc += 0.0026 * (value - dc);
	value -= dc;
	for (auto& pole : low) {
		pole += 0.032 * (value - pole);
		value = pole;
	}
	return std::abs(value);
}

// The centre of the spectrum window is already 85 ms old. Time the attack
// separately, in 4 ms blocks of sound heard since the last frame.
void SoundPictures::bassPulse(double previous, bool restart) {
	constexpr int block = kRate / 250;
	const auto fresh = std::llround(at_ * kRate) - std::llround(previous * kRate);
	auto& b = bass_;
	size_t start = 0;
	if (restart || fresh < 0 || size_t(fresh) > left_.size()) {
		beat_ = 0;
		b = {};   // Prime the filters and peak history before accepting a hit.
	} else {
		start = left_.size() - size_t(fresh);
	}
	for (size_t i = start; i < left_.size(); ++i) {
		b.peak = std::max({b.peak, b.channel[0].sample(left_[i]), b.channel[1].sample(right_[i])});
		b.raw = std::max({b.raw, std::abs(double(left_[i])), std::abs(double(right_[i]))});
		if (++b.samples < block) continue;
		b.samples = 0;
		// Compare with 40 ms of peaks, leaving 8 ms for the attack to grow.
		// Require some bass in the signal and allow 76 ms between strikes.
		const double floor = *std::max_element(b.previous + 2, std::end(b.previous));
		b.age = std::min(b.age + 1, 19);
		if (b.age >= 19 && b.peak > std::max({0.003, 1.4 * floor, 0.12 * b.raw})) {
			beat_ = 1;
			b.age = 0;
		} else {
			beat_ *= 0.9565f;   // 90 ms release
			if (beat_ < 0.001f) beat_ = 0;
		}
		std::move_backward(b.previous, std::end(b.previous) - 1, std::end(b.previous));
		b.previous[0] = b.peak;
		b.peak = 0;
		b.raw *= 0.8;
	}
}

void SoundPictures::analyse(double seconds) {
	// The spectrum as an analyser shows it: 8192 points (6 Hz apart), bands a 12th of an octave
	// wide, each its loudest bin in dBFS, tilted up 3 dB an octave from 1 kHz so that music, which
	// falls with frequency, lies about flat. -84 to 0 dB is the height of the screen.
	constexpr int N = kFftSize;
	static const FftPlan plan;
	spectrum_.resize(N);
	auto* a = spectrum_.data();
	const size_t n = left_.size();
	for (int i = 0; i < N; ++i) {
		const float w = plan.window[i];
		a[i] = {left_[n - N + i] * w, right_[n - N + i] * w};
	}
	// Pack both real channels into one complex transform. A mono sum would lose
	// sounds with opposite polarity, and cannot show the channels separately.
	fft(a, plan);
	// Preserve the 60 Hz response at other refresh rates.
	const auto blend = [seconds](double amount) { return float(1 - std::pow(1 - amount, seconds * 60)); };
	const float rise = blend(0.28), fall = blend(0.09);
	const float bar_rise = blend(0.6), bar_fall = blend(0.12);
	QList<qreal> bands;
	bands.reserve(kBands);
	for (int b = 0; b < kBands; ++b) {
		const double lo = 20 * std::pow(1000.0, double(b) / kBands), hi = 20 * std::pow(1000.0, double(b + 1) / kBands);
		const int i0 = std::max(1, int(lo * N / kRate)), i1 = std::max(i0 + 1, int(std::ceil(hi * N / kRate)));
		float best[2] = {};
		double sum[2] = {};
		for (int i = i0; i < i1 && i < N / 2; ++i) {
			const auto mirror = std::conj(a[N - i]);
			const float l = std::norm(a[i] + mirror), r = std::norm(a[i] - mirror);
			best[0] = std::max(best[0], l);
			best[1] = std::max(best[1], r);
			sum[0] += l;
			sum[1] += r;
		}
		// Unpacked, each channel's bins are twice their size; a Hann window spreads a tone over
		// about 1.5 bins' worth of power and halves its amplitude.
		for (int c = 0; c < 2; ++c) power_[c][size_t(b)] = float(sum[c] * (2.0 / N) * (2.0 / N) / 1.5);
		const double tilt = 3 * std::log2(std::sqrt(lo * hi) / 1000);
		double db = -200;
		for (int c = 0; c < 2; ++c) {
			const double level = 20 * std::log10(std::sqrt(best[c]) * 2.0 / N + 1e-9) + tilt;
			db = std::max(db, level);
			const float target = float(std::clamp((level + 84) / 84, 0.0, 1.0));
			auto& value = channel_[c][b];
			value += (target - value) * (target > value ? rise : fall);
		}
		const float v = float(std::clamp((db + 84) / 84, 0.0, 1.0));
		bands.append(v);
		float& s = smooth_[b];
		s += (v - s) * (v > s ? bar_rise : bar_fall);
	}
	// The notes: peaks of both channels' power together, between E1 and C8.
	{
		std::fill(notes_.begin(), notes_.end(), 0.f);
		const auto both = [&](int i) {
			const auto mirror = std::conj(a[N - i]);
			return (std::norm(a[i] + mirror) + std::norm(a[i] - mirror)) / 2 + 1e-20f;
		};
		const int first = std::max(2, int(38.0 * N / kRate)), last = std::min(N / 2 - 2, int(4300.0 * N / kRate));
		float before = both(first - 1), here = both(first);
		for (int i = first; i <= last; ++i) {
			const float after = both(i + 1);
			if (here > before && here >= after) {
				const float lb = std::log(before), lh = std::log(here), la = std::log(after);
				const float bend = lb - 2 * lh + la;
				const float shift = bend < 0 ? std::clamp(0.5f * (lb - la) / bend, -0.5f, 0.5f) : 0.f;
				const double hz = (i + shift) * double(kRate) / N;
				const int note = int(std::lround(69 + 12 * std::log2(hz / 440))) - kLowNote;
				if (note >= 0 && note < kNotes) {
					const float amp = std::sqrt(here) * 2.f / N;
					notes_[size_t(note)] = std::max(notes_[size_t(note)], amp);
				}
			}
			before = here;
			here = after;
		}
	}
	// Follow the strongest partial in each region of the two channels.
	// 20–160 Hz at the feet, up to 3 kHz on each leg, then the crown.
	constexpr int edges[] = {0, 36, 87, kBands};
	for (int c = 0; c < 2; ++c) {
		const auto start = channel_[c].begin();
		for (int i = 0; i < 3; ++i) {
			const float peak = *std::max_element(start + edges[i], start + edges[i + 1]);
			lights_[c * 3 + i] = std::clamp((peak - 0.24f) * 1.45f, 0.f, 1.f);
		}
	}
	emit spectrumFrame(stretch_, at_, bands);
	// How bright the sound is: where on the flattened spectrum (the one drawn, 20 Hz to 20 kHz
	// in octaves, tilted 3 dB an octave) the sound stands out, each band weighed by how far it
	// rises above the quiet floor. It follows in half a second.
	{
		double sum = 0, weighted = 0;
		for (int b = 0; b < kBands; ++b) {
			const double w = std::pow(std::max(0.0, double(smooth_[b]) - 0.35), 2);
			sum += w;
			weighted += w * (b + 0.5) / kBands;
		}
		if (sum > 1e-6) centre_ = float(weighted / sum);
		// Half where the sound stands (0.2 to 0.7 of the way across), half how far it is from the
		// song's own average of the last half minute, so a chorus brighter than its verse shows.
		centre_mean_ += (centre_ - centre_mean_) * blend(0.0006);
		const float absolute = std::clamp((centre_ - 0.2f) / 0.5f, 0.f, 1.f);
		const float relative = std::clamp(0.5f + (centre_ - centre_mean_) / 0.16f, 0.f, 1.f);
		const float target = 0.5f * absolute + 0.5f * relative;
		tone_ += (target - tone_) * blend(0.035);
	}
	curve_.clear();
	for (auto& side : stereo_) side.clear();
	// Drawn through each band and its neighbours (a fifth of an octave), so the line is a curve,
	// not the comb of single bins that the treble's many bins make.
	const auto soft = [](const std::vector<float>& v, int b) {
		float sum = 0, w = 0;
		for (int k = -2; k <= 2; ++k) {
			const int i = std::clamp(b + k, 0, kBands - 1);
			const float wk = 3.f - float(std::abs(k));
			sum += v[size_t(i)] * wk;
			w += wk;
		}
		return sum / w;
	};
	for (int b = 0; b < kBands; ++b) {
		const float x = x_of(20 * std::pow(1000.0, (b + 0.5) / kBands));
		for (int c = 0; c < 2; ++c) {
			const double level = soft(channel_[c], b);
			stereo_[c].append(QPointF(x, kHeight * (0.5 + (c ? 0.47 : -0.47) * level * (0.7 + 0.3 * level))));
		}
		curve_.append(QPointF(x, kHeight - soft(smooth_, b) * kHeight * 0.88));
	}
	// How loud the music is, slowly: the spectrum's average.
	float overall = 0;
	for (int b = 0; b < kBands; ++b) overall += smooth_[b] / kBands;
	loud_ += (overall - loud_) * blend(0.05);
	// 48 bars, each the loudest of its bands, with a cap that waits and falls.
	bars_.clear();
	bar_peaks_.clear();
	for (int k = 0; k < 48; ++k) {
		float v = 0;
		for (int b = k * kBands / 48; b < (k + 1) * kBands / 48; ++b) v = std::max(v, smooth_[b]);
		bars_.append(v);
		if (v >= bar_hold_[k]) { bar_hold_[k] = v; bar_age_[k] = 0; }
		else if ((bar_age_[k] += float(seconds)) > 0.8f)
			bar_hold_[k] = std::max(v, bar_hold_[k] - 0.36f * std::min(float(seconds), bar_age_[k] - 0.8f));
		bar_peaks_.append(bar_hold_[k]);
	}
}

void SoundPictures::levels(size_t fresh) {
	// Sample peak of what came since the last frame, RMS of the last 300 ms, and the highest peak,
	// held two seconds, then falling 12 dB a second.
	const size_t n = left_.size();
	const size_t from = n - std::clamp<size_t>(fresh, 1, n);
	const float seconds = float(n - from) / kRate;
	float pk[2] = {0, 0};
	for (size_t i = from; i < n; ++i) { pk[0] = std::max(pk[0], std::abs(left_[i])); pk[1] = std::max(pk[1], std::abs(right_[i])); }
	double sq[2] = {0, 0};
	for (size_t i = n - 14400; i < n; ++i) { sq[0] += double(left_[i]) * left_[i]; sq[1] += double(right_[i]) * right_[i]; }
	const auto db = [](double v) { return v > 1e-6 ? 20 * std::log10(v) : -120.0; };
	meters_.clear();
	float p_db[2], r_db[2];
	for (int c = 0; c < 2; ++c) {
		p_db[c] = float(db(pk[c]));
		shown_peak_[c] = p_db[c] > shown_peak_[c] ? p_db[c] : std::max(p_db[c], shown_peak_[c] - 24 * seconds);   // falls 24 dB a second
		r_db[c] = float(db(std::sqrt(sq[c] / 14400)));
		if (p_db[c] >= hold_[c]) { hold_[c] = p_db[c]; hold_age_[c] = 0; }
		else if ((hold_age_[c] += seconds) > 2)
			hold_[c] = std::max(p_db[c], hold_[c] - 12 * std::min(seconds, hold_age_[c] - 2));
	}
	meters_ << shown_peak_[0] << shown_peak_[1] << r_db[0] << r_db[1] << hold_[0] << hold_[1];
	// VU needles as the standard has them: the power of the signal smoothed so that a tone takes
	// 300 ms to reach 99 % of its reading, and a needle that overshoots it by a little (a mass on
	// a spring, damped). 0 VU is -6 dBFS: at the studio alignment of -18 a loud master of today keeps the needles at the end.
	// Integrate in short steps so an occasional slow frame cannot throw
	// the spring into an unstable oscillation.
	constexpr size_t block = kRate / 240;
	constexpr double w = 2 * M_PI * 2.1, zeta = 0.81;
	for (int c = 0; c < 2; ++c) {
		const std::vector<float>& ch = c ? right_ : left_;
		for (size_t start = from; start < n; start += block) {
			const size_t end = std::min(start + block, n);
			for (size_t i = start; i < end; ++i)
				vu_power_[c] += (double(ch[i]) * ch[i] - vu_power_[c]) * (1.0 / 3000);
			const double target = std::clamp(10 * std::log10(2 * vu_power_[c] + 1e-12) + 6, -22.0, 4.0);
			const double dt = double(end - start) / kRate;
			vu_speed_[c] += (w * w * (target - vu_[c]) - 2 * zeta * w * vu_speed_[c]) * dt;
			vu_[c] += vu_speed_[c] * dt;
		}
	}
}
