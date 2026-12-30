// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_pictures.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <map>
#include <utility>

#include "engine/loudness.h"
#include "engine/tap.h"
#include "engine/tiny_numbers.h"

using arietta::Tap;

namespace {
constexpr int kShown = 1600;    // samples across the oscilloscope: 33 ms at 48 kHz
constexpr int kPoints = 500;    // points of its line
}

SoundPictures::SoundPictures(std::shared_ptr<Tap> tap, QObject* parent)
    : QObject(parent), tap_(std::move(tap)), left_(kRate * 3 / 10, 0.f), right_(left_.size(), 0.f),
      high_(kBands, 0.f), smooth_(kBands, 0.f) {
	for (int c = 0; c < 2; ++c) {
		shown_[c].assign(kPoints, 0.f);
		wave_lr_shown_[c].assign(120, 0.f);
		channel_[c].assign(kBands, 0.f);
		power_[c].assign(kBands, 0.f);
		high_power_[c].assign(kBands, 0.f);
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
		last_ = clock();
		timer_.start();
	} else if (lookers_ == 0) {
		timer_.stop();
	}
}

void SoundPictures::tick() {
	const double now = clock();
	const double dt = std::clamp(now - last_, 0.0, 0.25);
	last_ = now;
	step(dt);
}

void SoundPictures::step(double seconds) {
	const auto before = stretch_;
	const double previous = at_;
	if (!fetch()) return;
	setRows();
	const QVariantList drawn[2] = {lines_[0], lines_[1]};
	if (before != stretch_) {
		lately_ = {}, apart_ = {};
		// The last song's peaks and afterglow must not follow a jump or stop.
		for (auto& lines : lines_) lines.clear();
		lights_.fill(0);
		tone_ = 0.4f;
		centre_ = centre_mean_ = 0.45f;
		for (auto* values : {&shown_[0], &shown_[1], &smooth_, &high_, &channel_[0], &channel_[1], &power_[0], &power_[1], &high_power_[0], &high_power_[1], &notes_, &side_notes_[0], &side_notes_[1], &clear_,
		                     &wave_lr_shown_[0], &wave_lr_shown_[1]})
			std::fill(values->begin(), values->end(), 0.f);
		for (int c = 0; c < 2; ++c) {
			hold_[c] = shown_peak_[c] = -120;
			vu_[c] = -20;
			vu_speed_[c] = vu_power_[c] = 0;
		}
		std::fill_n(bar_hold_, 48, 0.f);
		std::fill_n(bar_over_, 48, 0.f);
		beat_ = loud_ = 0;
		level_ = 0.2f;
	}
	scopeLine(drawn);
	bassPulse(previous, before != stretch_);
	// A pop-out draws half as often. Time the filters and peak holds by
	// the audio covered, including a late redraw, instead of counting ticks.
	const double elapsed = before == stretch_ && at_ > previous ? at_ - previous : seconds;
	const double dt = std::clamp(elapsed, 0.0, 0.3);
	analyse(dt);
	reach(dt);
	bars(dt);
	own(dt, before != stretch_);
	levels();
	loudness(elapsed - dt, before != stretch_);
	emit changed();
}

// The longest window is the RMS meter's 300 ms. Keep that much of the copy,
// interpolated for display only. Freeze the picture when the output stands still.
bool SoundPictures::fetch() {
	arietta::TapMoment m;
	if (tap_) m = tap_->moment(clock());
	if (!m.stretch || m.rate <= 0) {
		if (silent_) return false;
		quick_ = {};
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
	wide_rate_ = m.wide_rate, wide_heard_ = m.wide_heard;
	own_rate_ = m.rate, own_heard_ = m.heard, dsd_ = m.dsd;
	own_end_ = size_t(std::max<int64_t>(0, int64_t(std::floor(end)) - from));
	for (size_t i = 0; i < left_.size(); ++i) {
		const double at = begin + i * ratio - from;
		const size_t k = std::min(count - 2, size_t(std::max(0.0, at)));
		const float f = float(at - double(k));
		left_[i] = l[k] + (l[k + 1] - l[k]) * f;
		right_[i] = r[k] + (r[k + 1] - r[k]) * f;
	}
	return true;
}

void SoundPictures::scopeLine(const QVariantList (&before)[2]) {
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

	const bool shown = line_asked_.seen(calm());
	// In a window taller than 4 to 3 the calm waves are no taller than there, in an upright one no taller than in one of 16 to 9:
	// stretched to its height, each fills what the eye takes in at once and comes and goes as a whole with every sound, and the
	// gate has it stand for half of a song. There it hardly ever has to, so it can take more of the light round the line into account.
	const double upright = std::clamp((shape() - 0.75) / 0.25, 0.0, 1.0);
	const double reach = calm() ? std::min(1.0, (0.75 - upright * (0.75 - 9 / 16.)) / shape()) : 1.0;
	line_gate_.shape(shape() * (1 + 0.25 * upright));
	if (line_asked_.first && !before[0].isEmpty() && !before[1].isEmpty()) {
		for (int c = 0; c < 2; ++c) lightLine(c, before[c].first().value<QList<QPointF>>());
		line_gate_.begins(line_asked_.at, line_grid_);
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
			line.append(QPointF(double(p) * kWidth / (kPoints - 1), kHeight * (0.5 - y * 0.41 * reach)));
		}
		if (shown) lightLine(c, line);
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
	if (!shown) return;
	if (!line_gate_.lets(clock(), line_grid_)) lines_[0] = before[0], lines_[1] = before[1];
}

void SoundPictures::setCard(bool card) {
	if (card_ == card) return;
	card_ = card;
	// How much of its place each bar covers.
	const float covers = card ? 0.63f : 0.55f;
	bars_limit_ = FlashLimit(48, kBarsDown, covers), bars_shown_ = FlashLimit(48, kBarsDown, covers);
	bars_gate_ = FlashGate(48, rows_, FlashGate::Little, covers);
	emit cardChanged();
}

void SoundPictures::setRows() {
	const int rows = std::clamp(int(std::lround(1024 * shape() / 12)), kLeastRows, kMostRows);
	if (rows == std::exchange(rows_, rows)) return;
	bars_gate_ = FlashGate(48, rows, FlashGate::Little, card_ ? 0.63f : 0.55f);
	line_gate_ = FlashGate(kLineAcross, rows, FlashGate::Much);
	line_grid_.assign(size_t(kLineAcross * rows), 0.f);
}

double SoundPictures::shape() const { return screen_.width() > 0 ? std::clamp(screen_.height() / screen_.width(), 0.2, 2.0) : 9 / 16.; }

// How bright the line makes each part of a screen that the picture fills, as VisualsPage.qml draws it: worked out in the line's own
// coordinates, in which it is as thick everywhere as across. With the screen taken as 1024 across, looked at are all of the meter's
// cells (3 by 3 points) from left to right, or a wave whose upright strokes always lie between those looked at would pass; from top to
// bottom one of four, not the same ones in each column.
void SoundPictures::lightLine(int channel, const QList<QPointF>& line) {
	const double across = std::max(160.0, screen_.width()), tall = 1024 * shape(), cell = tall / rows_;
	const double right = kWidth / (across - 80), top = (0.07 + 0.43 * channel) * tall;
	// (Half of what the line is thick. Drawn by a card it is as thick upwards as across on the screen, and never less than two pixels.)
	const double half = card_ ? std::max(1.6, 0.9 * right) : 1.6, tallness = card_ ? 0.43 * tall / kHeight / (1024 / (right * across)) : 1;
	const double down = tallness * kHeight / (0.43 * tall);
	if (channel == 0) std::fill(line_grid_.begin(), line_grid_.end(), 0.f);
	const double step = double(kWidth) / double(line.size() - 1);
	std::array<uint8_t, size_t(kMostRows)> on;       // each row's three points
	for (int column = 0; column < kLineAcross; ++column) {
		const double first_row = int(uint32_t(column) * 2654435761u >> 30) * cell / 4 + 0.5;
		for (int i = 0; i < 3; ++i) {
			const double x = ((column * 3 + i + 0.5) * across / 1024 - 52) * right;
			if (x < -half || x > kWidth + half) continue;
			on.fill(0);
			const int first = std::max(0, int((x - half) / step)), last = std::min(int(line.size()) - 2, int(std::floor((x + half) / step)));
			for (int k = first; k <= last; ++k) {
				// Where the upright line at x passes through this piece.
				const double dy = (line[k + 1].y() - line[k].y()) * tallness, y = line[k].y() * tallness, length = std::hypot(step, dy), in = x - k * step;
				double from = (in * dy - half * length) / step, to = (in * dy + half * length) / step;
				if (std::abs(dy) > 1e-6) {
					const double a = -in * step / dy, b = (length * length - in * step) / dy;
					from = std::max(from, std::min(a, b)), to = std::min(to, std::max(a, b));
				} else if (in < 0 || in > step) continue;
				if (to <= from) continue;
				from = top + (y + from) / down - first_row, to = top + (y + to) / down - first_row;
				for (int row = std::max(0, int((from - 2) / cell)); row < rows_ && row * cell <= to; ++row)
					for (int j = 0; j < 3; ++j) on[size_t(row)] |= uint8_t(row * cell + j >= from && row * cell + j <= to) << j;
			}
			for (int row = 0; row < rows_; ++row)
				if (on[size_t(row)]) line_grid_[size_t(row * kLineAcross + column)] += float(std::popcount(on[size_t(row)])) * (channel ? 0.82f : card_ ? 0.55f : 0.47f) / 9;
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
	std::vector<float> window;
	std::vector<std::complex<float>> rotation;

	explicit FftPlan(int n) : window(size_t(n)), rotation(size_t(n)) {
		for (int i = 0; i < n; ++i)
			window[size_t(i)] = 0.5f - 0.5f * std::cos(2 * float(M_PI) * float(i) / float(n - 1));
		for (int half = 1; half < n; half *= 2) {
			const double angle = -M_PI / half;
			for (int k = 0; k < half; ++k)
				rotation[size_t(half + k)] = {float(std::cos(angle * k)), float(std::sin(angle * k))};
		}
	}
	size_t size() const { return window.size(); }
	// That of `n` points, a power of two. (In the window's thread only.)
	static const FftPlan& of(int n) {
		static std::map<int, FftPlan> plans;
		return plans.try_emplace(n, n).first->second;
	}
};

void fft(std::complex<float>* a, const FftPlan& plan) {
	const size_t n = plan.size();
	const std::complex<float>* const rotation = plan.rotation.data();
	for (size_t i = 1, j = 0; i < n; ++i) {
		size_t bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	for (size_t len = 2; len <= n; len <<= 1) {
		for (size_t i = 0; i < n; i += len) {
			for (size_t k = 0; k < len / 2; ++k) {
				const auto u = a[i + k], v = a[i + k + len / 2] * rotation[len / 2 + k];
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
			}
		}
	}
}

// What a transform of both channels (the left one real, the right one imaginary) says of one of kBands bands from 20 Hz to `top`:
// each channel's power in it, and its loudest bin in dBFS, tilted up 3 dB an octave from 1 kHz.
struct Band {
	float power[2], both;      // (`both`: what the channels have in common, of the same size; below nothing where they are opposed)
	double level[2];
};
Band band_of(const std::complex<float>* a, int n, double rate, double top, int b) {
	constexpr int bands = SoundPictures::kBands;
	const double lo = 20 * std::pow(top / 20, double(b) / bands), hi = 20 * std::pow(top / 20, double(b + 1) / bands);
	const int i0 = std::max(1, int(lo * n / rate)), i1 = std::max(i0 + 1, int(std::ceil(hi * n / rate)));
	float best[2] = {};
	double sum[2] = {}, both = 0;
	for (int i = i0; i < i1 && i < n / 2; ++i) {
		const auto mirror = std::conj(a[n - i]);
		const float l = std::norm(a[i] + mirror), r = std::norm(a[i] - mirror);
		both -= ((a[i] + mirror) * std::conj(a[i] - mirror)).imag();
		best[0] = std::max(best[0], l);
		best[1] = std::max(best[1], r);
		sum[0] += l;
		sum[1] += r;
	}
	Band of;
	of.both = float(both * (2.0 / n) * (2.0 / n) / 1.5);
	const double tilt = 3 * std::log2(std::sqrt(lo * hi) / 1000);
	for (int c = 0; c < 2; ++c) {
		// Unpacked, each channel's bins are twice their size; a Hann window spreads a tone over
		// about 1.5 bins' worth of power and halves its amplitude.
		of.power[c] = float(sum[c] * (2.0 / n) * (2.0 / n) / 1.5);
		of.level[c] = 20 * std::log10(std::sqrt(best[c]) * 2.0 / n + 1e-9) + tilt;
	}
	return of;
}
// (-84 to 0 dB is the height of the screen.)
float height_of(double db) { return float(std::clamp((db + 84) / 84, 0.0, 1.0)); }
// Drawn through each band and its neighbours (a fifth of an octave), so the line is a curve,
// not the comb of single bins that the treble's many bins make.
float soft(const std::vector<float>& v, int b) {
	float sum = 0, w = 0;
	for (int k = -2; k <= 2; ++k) {
		const int i = std::clamp(b + k, 0, SoundPictures::kBands - 1);
		const float wk = 3.f - float(std::abs(k));
		sum += v[size_t(i)] * wk;
		w += wk;
	}
	return sum / w;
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

// One block of 4 ms: the level against how it has been in the last second and how far it goes from that, so that a
// loud master of today, whose level hardly changes, moves as far as a quiet recording, and a hit stands out of a bass
// line held under it. Up in 8 ms, down in 55.
void SoundPictures::Lively::block(float peak) {
	env = std::max(peak, env * 0.86f);
	const float db = 20 * std::log10(env + 1e-6f);
	if (mean < -150) mean = db, spread = 3;
	mean += (db - mean) * 0.0035f;
	spread += (std::min(std::abs(db - mean), 12.f) - spread) * 0.0025f;
	const float at = std::clamp(0.12f + 0.38f * (db - mean) / std::max(spread, 1.2f), 0.f, 1.f);
	to = at * at * (3 - 2 * at) * std::clamp((db + 54) / 12, 0.f, 1.f);      // (nothing where there is nothing)
	now += (to - now) * (to > now ? 0.5f : 0.07f);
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
		for (auto& l : lively_) l = {};
		for (auto& c : split_) c = {};
	} else {
		start = left_.size() - size_t(fresh);
	}
	for (size_t i = start; i < left_.size(); ++i) {
		const double low[2] = {b.channel[0].sample(left_[i]), b.channel[1].sample(right_[i])};
		b.peak = std::max({b.peak, low[0], low[1]});
		for (int c = 0; c < 2; ++c) side_peak_[0][c] = std::max(side_peak_[0][c], float(low[c]));
		for (int c = 0; c < 2; ++c) {
			// The middle from 400 Hz to 5 kHz, the treble above that.
			auto& f = split_[c];
			float v = c ? right_[i] : left_[i];
			if (!std::isfinite(v)) v = 0;
			f.low += 0.051f * (v - f.low);
			f.high[0] += 0.48f * (v - f.high[0]);
			const float top = v - f.high[0];
			f.high[1] += 0.48f * (top - f.high[1]);
			side_peak_[1][c] = std::max(side_peak_[1][c], std::abs(f.high[0] - f.low));
			side_peak_[2][c] = std::max(side_peak_[2][c], std::abs(top - f.high[1]));
		}
		b.raw = std::max({b.raw, std::abs(double(left_[i])), std::abs(double(right_[i]))});
		if (++b.samples < block) continue;
		b.samples = 0;
		for (int k = 0; k < 3; ++k) {
			lively_[k].block(std::max(side_peak_[k][0], side_peak_[k][1]));
			side_peak_[k][0] = side_peak_[k][1] = 0;
		}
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
	for (size_t k = 0; k < 3; ++k) quick_[k] = lively_[k].now;
}

void SoundPictures::analyse(double seconds) {
	// The spectrum as an analyser shows it: 8192 points (6 Hz apart), bands a 12th of an octave
	// wide, each its loudest bin in dBFS, tilted up 3 dB an octave from 1 kHz so that music, which
	// falls with frequency, lies about flat. -84 to 0 dB is the height of the screen.
	// As long as the copy: at a low rate its 300 ms are fewer samples than that, and stood at the very end of the
	// window, where next to nothing of them is left (notes held at 8 kHz were not seen).
	int N = kFftSize;
	while (N > 1024 && N > 0.31 * own_rate_) N /= 2;
	const FftPlan& plan = FftPlan::of(N);
	spectrum_.resize(size_t(N));
	auto* a = spectrum_.data();
	const double rate = own_rate_;
	for (int i = 0; i < N; ++i) {
		const ptrdiff_t at = ptrdiff_t(own_end_) - N + i;
		const float w = silent_ || at < 0 ? 0.f : plan.window[size_t(i)];
		a[i] = w == 0 ? std::complex<float>() : std::complex<float>(input_l_[size_t(at)] * w, input_r_[size_t(at)] * w);
	}
	// Pack both real channels into one complex transform. A mono sum would lose
	// sounds with opposite polarity, and cannot show the channels separately.
	fft(a, plan);
	// Preserve the 60 Hz response at other refresh rates.
	const auto blend = [seconds](double amount) { return float(1 - std::pow(1 - amount, seconds * 60)); };
	const float rise = blend(0.28), fall = blend(0.09);
	const float bar_rise = blend(0.6), bar_fall = blend(0.12);
	for (int b = 0; b < kBands; ++b) {
		const Band is = band_of(a, N, rate, 20000, b);
		for (int c = 0; c < 2; ++c) {
			power_[c][size_t(b)] = is.power[c];
			const float target = height_of(is.level[c]);
			auto& value = channel_[c][b];
			value += (target - value) * (target > value ? rise : fall);
		}
		const float v = height_of(std::max(is.level[0], is.level[1]));
		float& s = smooth_[b];
		s += (v - s) * (v > s ? bar_rise : bar_fall);
	}
	// The notes: peaks of both channels' power together, between E1 and C8.
	{
		for (auto* of : {&notes_, &side_notes_[0], &side_notes_[1], &clear_}) std::fill(of->begin(), of->end(), 0.f);
		const auto both = [&](int i) {
			const auto mirror = std::conj(a[N - i]);
			return (std::norm(a[i] + mirror) + std::norm(a[i] - mirror)) / 2 + 1e-20f;
		};
		const int first = std::max(2, int(38.0 * N / rate)), last = std::min(N / 2 - 2, int(4300.0 * N / rate));
		float before = both(first - 1), here = both(first);
		for (int i = first; i <= last; ++i) {
			const float after = both(i + 1);
			if (here > before && here >= after) {
				const float lb = std::log(before), lh = std::log(here), la = std::log(after);
				const float bend = lb - 2 * lh + la;
				const float shift = bend < 0 ? std::clamp(0.5f * (lb - la) / bend, -0.5f, 0.5f) : 0.f;
				const double hz = (i + shift) * rate / N;
				const int note = int(std::lround(69 + 12 * std::log2(hz / 440))) - kLowNote;
				if (note >= 0 && note < kNotes) {
					const float amp = std::sqrt(here) * 2.f / N;
					if (amp > notes_[size_t(note)]) {
						const auto mirror = std::conj(a[N - i]);
						notes_[size_t(note)] = amp;
						side_notes_[0][size_t(note)] = std::sqrt(std::norm(a[i] + mirror) / 2) * 2.f / N;
						side_notes_[1][size_t(note)] = std::sqrt(std::norm(a[i] - mirror) / 2) * 2.f / N;
						std::array<float, 24> about;
						for (int k = 0; k < 12; ++k) about[size_t(k)] = both(std::max(2, i - 4 - k)), about[size_t(12 + k)] = both(i + 4 + k);
						std::nth_element(about.begin(), about.begin() + 12, about.end());
						clear_[size_t(note)] = 10 * std::log10(here / about[12]);
					}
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
	for (auto& side : stereo_) side.clear();
	for (int b = 0; b < kBands; ++b) {
		const float x = x_of(20 * std::pow(1000.0, (b + 0.5) / kBands));
		for (int c = 0; c < 2; ++c) {
			const double level = soft(channel_[c], b);
			stereo_[c].append(QPointF(x, kHeight * (0.5 + (c ? 0.47 : -0.47) * level * (0.7 + 0.3 * level))));
		}
	}
	// How loud the music is, slowly: the spectrum's average.
	float overall = 0;
	for (int b = 0; b < kBands; ++b) overall += smooth_[b] / kBands;
	loud_ += (overall - loud_) * blend(0.05);
}

void SoundPictures::setFileRate(double hz) {
	file_rate_ = hz;
	const double to = std::clamp((hz > 0 ? hz : wide_rate_) / 2, 22050.0, 40000.0);
	if (to == top_) return;
	top_ = to;
	std::fill(high_.begin(), high_.end(), 0.f);
	for (auto& side : high_power_) std::fill(side.begin(), side.end(), 0.f);
	lately_ = {}, apart_ = {};
	std::fill_n(bar_hold_, 48, 0.f);
	std::fill_n(bar_over_, 48, 0.f);
	emit topChanged();
}

// The frequencies as far as the file has any, for the landscape, the bars, the spectrogram and the stage: the same spectrum, from
// the copy as it is. (Brought to kRate between its samples, it would lose 7 dB at 21 kHz, and have nothing above 24.) The window is
// as long at every rate, a sixth of a second: 8192 points at 44.1 and 48 kHz, 16384 at 88.2 and 96.
void SoundPictures::reach(double seconds) {
	if (file_rate_ <= 0 && wide_rate_ > 0) setFileRate(0);
	const double rate = wide_rate_ > 0 ? wide_rate_ : kRate;
	const int n = 1 << std::clamp(int(std::lround(std::log2(rate * kFftSize / kRate))), 11, 15);
	const FftPlan& plan = FftPlan::of(n);
	wide_l_.resize(size_t(n));
	wide_r_.resize(size_t(n));
	if (silent_ || !tap_ || !tap_->read_wide(stretch_, int64_t(std::floor(wide_heard_)) - n, size_t(n), wide_l_.data(), wide_r_.data()))
		std::fill(wide_l_.begin(), wide_l_.end(), 0.f), std::fill(wide_r_.begin(), wide_r_.end(), 0.f);
	spectrum_.resize(size_t(n));
	for (size_t i = 0; i < size_t(n); ++i) spectrum_[i] = {wide_l_[i] * plan.window[i], wide_r_[i] * plan.window[i]};
	fft(spectrum_.data(), plan);
	const float rise = float(1 - std::pow(1 - 0.6, seconds * 60)), fall = float(1 - std::pow(1 - 0.12, seconds * 60));
	QList<qreal> bands[2];
	for (auto& side : bands) side.reserve(kBands);
	const float lately = float(1 - std::exp(-seconds / 0.12));
	for (int b = 0; b < kBands; ++b) {
		const Band is = band_of(spectrum_.data(), n, rate, top_, b);
		// How far apart the channels are: one sound, wherever it stands between them, is a line in the plane of left and right, and
		// apart is what lies beside that line, and what is opposed.
		std::array<float, 3>& mean = lately_[size_t(b)];
		const float now[3] = {is.power[0], is.power[1], is.both};
		for (size_t i = 0; i < 3; ++i) mean[i] += (now[i] - mean[i]) * lately;
		const float all = mean[0] + mean[1], off = mean[0] - mean[1];
		apart_[size_t(b)] = all > 1e-12f ? std::clamp((all - std::sqrt(off * off + 4 * mean[2] * mean[2]) + 2 * std::max(0.f, -mean[2])) / all, 0.f, 1.f) : 0;
		float most = 0;
		for (int c = 0; c < 2; ++c) {
			high_power_[c][size_t(b)] = is.power[c];
			const float v = height_of(is.level[c]);
			bands[c].append(v);
			most = std::max(most, v);
		}
		float& s = high_[size_t(b)];
		s += (most - s) * (most > s ? rise : fall);
	}
	emit spectrumFrame(stretch_, at_, bands[0], bands[1], top_, clock());
	curve_.clear();
	for (int b = 0; b < kBands; ++b) curve_.append(QPointF((b + 0.5) / kBands * kWidth, kHeight - soft(high_, b) * kHeight * 0.88));
}

void SoundPictures::bars(double seconds) {
	const float bar_fall = float(1 - std::pow(1 - 0.12, seconds * 60));
	// 48 bars, each the loudest of its bands, with a cap that waits and falls.
	const QList<qreal> before = std::exchange(bars_, {});
	bar_peaks_.clear();
	float bar[48];
	const bool shown = bars_asked_.seen(calm());
	for (int k = 0; k < 48; ++k) {
		bar[k] = 0;
		for (int b = k * kBands / 48; b < (k + 1) * kBands / 48; ++b) bar[k] = std::max(bar[k], high_[size_t(b)]);
	}
	// (Bright at the top, darker towards the foot: the light in the tubes of shaders/tubes.frag, or the bars drawn without a card.)
	const auto lit = [this](float below) {
		if (!card_) return below < 0.18f ? 0.86f - 1.4f * below : std::pow(0.8f - 0.7f * (below - 0.18f) / 0.82f, 2.2f);
		static constexpr std::array<std::pair<float, float>, 9> kTube{{{0, 0.90f}, {0.15f, 0.81f}, {0.25f, 0.67f}, {0.35f, 0.45f}, {0.4f, 0.31f}, {0.47f, 0.17f}, {0.58f, 0.06f}, {0.72f, 0.025f}, {1, 0.015f}}};
		size_t i = 1;
		while (i + 1 < kTube.size() && below > kTube[i].first) ++i;
		return std::lerp(kTube[i - 1].second, kTube[i].second, (below - kTube[i - 1].first) / (kTube[i].first - kTube[i - 1].first));
	};
	const auto light = [this, lit](const float* high, int rows) -> const std::vector<float>& {
		bars_light_.resize(size_t(48 * rows));
		for (int k = 0; k < 48; ++k)
			for (int y = 0; y < rows; ++y) {
				const float up = 1 - (float(y) + 0.5f) / float(rows), below = high[k] > up ? (high[k] - up) / high[k] : -1.f;
				bars_light_[size_t(y * 48 + k)] = below < 0 ? 0.006f : lit(below);
			}
		return bars_light_;
	};
	// Going off and on too often, they come down so slowly that they stay up in between. (By what they would do, and by what they
	// do: let go of, they fall later than they would have.)
	bool hold = false;
	if (shown) {
		float next[48];
		for (int k = 0; k < 48; ++k) next[k] = std::max(bar[k], bar_over_[k] * (1 - bar_fall));
		bars_limit_.shape(shape()), bars_shown_.shape(shape());
		const bool often = bars_limit_.holds(clock(), light(bar, kBarsDown));
		hold = bars_shown_.holds(clock(), light(next, kBarsDown)) || often;
	}
	for (int k = 0; k < 48; ++k) {
		float& over = bar_over_[k];
		over = hold ? float(k < before.size() ? before[k] : 0) - 0.12f * float(seconds) : over * (1 - bar_fall);
		if (over < bar[k] + 0.002f) over = 0;
		const float v = std::max(bar[k], over);
		bars_.append(v);
		if (v >= bar_hold_[k]) { bar_hold_[k] = v; bar_age_[k] = 0; }
		else if ((bar_age_[k] += float(seconds)) > 0.8f)
			bar_hold_[k] = std::max(v, bar_hold_[k] - 0.36f * std::min(float(seconds), bar_age_[k] - 0.8f));
		bar_peaks_.append(bar_hold_[k]);
	}
	if (shown) {
		float high[48];
		// (The bars leave 40 pixels free at the sides, and 74 above and below; the tubes 40 above and what their figures take below.)
		const double free = card_ ? 40 + std::max(30.0, 2.6 * std::clamp(screen_.height() * 0.0165, 11.0, 26.0)) : 74;
		bars_gate_.field(screen_.width() / 3 / std::max(80.0, screen_.width() - 80), screen_.width() / 4 / std::max(60.0, screen_.height() - free));
		if (bars_asked_.first && before.size() == 48) std::copy(before.begin(), before.end(), high), bars_gate_.begins(bars_asked_.at, light(high, rows_));
		std::copy(bars_.begin(), bars_.end(), high);
		if (!bars_gate_.lets(clock(), light(high, rows_)) && before.size() == 48) bars_ = before;
	}
}

// The samples the meters read, as they are: the last 300 ms, and how many of them are new.
void SoundPictures::own(double seconds, bool anew) {
	fresh_ = 0;
	if (silent_ || !tap_) return;
	const bool wide = !dsd_ && wide_rate_ > 0;
	meter_rate_ = wide ? wide_rate_ : own_rate_;
	const size_t n = size_t(std::lround(0.3 * meter_rate_));
	const int64_t to = int64_t(std::floor(wide ? wide_heard_ : own_heard_));
	meter_l_.resize(n), meter_r_.resize(n);
	if (!(wide ? tap_->read_wide(stretch_, to - int64_t(n), n, meter_l_.data(), meter_r_.data()) : tap_->read(stretch_, to - int64_t(n), n, meter_l_.data(), meter_r_.data()))) return;
	fresh_ = size_t(std::clamp<int64_t>(anew || to < own_at_ ? std::llround(seconds * meter_rate_) : to - own_at_, 0, int64_t(n)));
	own_at_ = to;
}

void SoundPictures::levels() {
	// Sample peak of what came since the last frame, RMS of the last 300 ms, and the highest peak,
	// held two seconds, then falling 12 dB a second.
	const size_t n = silent_ ? 0 : meter_l_.size(), from = n - std::min(fresh_, n);
	const float seconds = n ? float(double(n - from) / meter_rate_) : 1.f / 60;
	float pk[2] = {0, 0};
	for (size_t i = from; i < n; ++i) { pk[0] = std::max(pk[0], std::abs(meter_l_[i])); pk[1] = std::max(pk[1], std::abs(meter_r_[i])); }
	double sq[2] = {0, 0};
	for (size_t i = 0; i < n; ++i) { sq[0] += double(meter_l_[i]) * meter_l_[i]; sq[1] += double(meter_r_[i]) * meter_r_[i]; }
	const auto db = [](double v) { return v > 1e-6 ? 20 * std::log10(v) : -120.0; };
	meters_.clear();
	float p_db[2], r_db[2];
	for (int c = 0; c < 2; ++c) {
		p_db[c] = float(db(pk[c]));
		shown_peak_[c] = p_db[c] > shown_peak_[c] ? p_db[c] : std::max(p_db[c], shown_peak_[c] - 24 * seconds);   // falls 24 dB a second
		r_db[c] = float(db(std::sqrt(sq[c] / double(std::max<size_t>(1, n)))));
		if (p_db[c] >= hold_[c]) { hold_[c] = p_db[c]; hold_age_[c] = 0; }
		else if ((hold_age_[c] += seconds) > 2)
			hold_[c] = std::max(p_db[c], hold_[c] - 12 * std::min(seconds, hold_age_[c] - 2));
	}
	meters_ << shown_peak_[0] << shown_peak_[1] << r_db[0] << r_db[1] << hold_[0] << hold_[1];
	// The needles read what a VU meter reads (0 VU is a tone at -6 dBFS: at the studio alignment of -18 a loud
	// master of today keeps them at the end), but not as slowly: the standard's 300 ms, made for speech, hardly
	// let them move with such a master (19 degrees of 100 in half a second, 46 so). The power of the last 12 ms,
	// and a needle that is quick to rise and a little slower to fall, with a trace of overshoot.
	// Integrate in short steps so an occasional slow frame cannot throw
	// the spring into an unstable oscillation.
	const size_t block = std::max<size_t>(1, size_t(meter_rate_ / 240));
	const double window = 1 / (0.012 * meter_rate_);
	constexpr double up = 2 * M_PI * 7, down = 2 * M_PI * 4.2, zeta = 0.75;
	for (int c = 0; c < 2; ++c) {
		const std::vector<float>& ch = c ? meter_r_ : meter_l_;
		for (size_t start = from; start < n; start += block) {
			const size_t end = std::min(start + block, n);
			for (size_t i = start; i < end; ++i)
				vu_power_[c] += (double(ch[i]) * ch[i] - vu_power_[c]) * window;
			const double target = std::clamp(10 * std::log10(2 * vu_power_[c] + 1e-12) + 6, -22.0, 4.0);
			const double dt = double(end - start) / meter_rate_, w = target > vu_[c] ? up : down;
			vu_speed_[c] += (w * w * (target - vu_[c]) - 2 * zeta * w * vu_speed_[c]) * dt;
			vu_[c] += vu_speed_[c] * dt;
		}
	}
}

void SoundPictures::loudness(double missed, bool anew) {
	// What nobody looked at (`missed` seconds) is not known.
	const bool gap = !anew && missed > 0.05;
	const double part = ear_.rate > 0 ? 4 * (ear_.since_noted / 4.0 + ear_.in_step) / ear_.rate : 0;         // (of a quarter of a second, not noted yet)
	if (anew || gap) ear_ = {}, lufs_ = -120;
	constexpr int minute = 4 * 60 + 1;
	if (anew && !minute_.isEmpty()) minute_.clear(), emit minuteChanged();
	double skipped = 0;
	if (gap && !minute_.isEmpty()) {
		const double quarters = missed * 4 + part;
		minute_.append(QList<qreal>(int(std::min<double>(quarters, minute)), qQNaN()));
		skipped = quarters - std::floor(quarters);
		if (minute_.size() > minute) minute_.remove(0, minute_.size() - minute);
		emit minuteChanged();
	}
	if (silent_) return;
	if (ear_.rate != meter_rate_) {
		ear_.rate = meter_rate_;
		const auto made = arietta::k_weighting_coefficients(meter_rate_);
		std::copy(made.begin(), made.end(), ear_.k.begin());
	}
	const auto& k = ear_.k;
	const int step = int(std::lround(meter_rate_ / 50)), second = step * 50;
	if (skipped > 0) ear_.since_noted = int(skipped * second);
	const arietta::TinyAsZero tiny;
	for (size_t i = meter_l_.size() - std::min(fresh_, meter_l_.size()); i < meter_l_.size(); ++i) {
		for (int c = 0; c < 2; ++c) {
			// (The two filters, one after the other, as in engine/loudness.cpp.)
			double* const z = ear_.state[c];
			const double x = c ? meter_r_[i] : meter_l_[i];
			const double shelf = k[0] * x + z[0];
			z[0] = k[1] * x - k[3] * shelf + z[1];
			z[1] = k[2] * x - k[4] * shelf;
			const double y = k[5] * shelf + z[2];
			z[2] = k[6] * shelf - k[8] * y + z[3];
			z[3] = k[7] * shelf - k[9] * y;
			ear_.filling += y * y;
		}
		if (++ear_.in_step < step) continue;
		ear_.steps[size_t(ear_.made++ % Ear::kSteps)] = ear_.filling / step;
		ear_.in_step = 0, ear_.filling = 0;
		// (From the first four tenths of a second on, as far as there are any.)
		const int have = std::min(ear_.made, Ear::kSteps);
		const bool known = have >= 20;
		if (known) {
			double sum = 0;
			for (int n = 0; n < have; ++n) sum += ear_.steps[size_t(n)];
			lufs_ = sum > 0 ? std::max(-120.0, -0.691 + 10 * std::log10(sum / have)) : -120;
		}
		// (Four readings a second, now twelve and now thirteen steps apart.)
		if ((ear_.since_noted += step * 4) < second) continue;
		ear_.since_noted -= second;
		if (!known && minute_.isEmpty()) continue;
		minute_.append(known ? lufs_ : qQNaN());         // (time goes on where there is no reading yet)
		if (minute_.size() > minute) minute_.removeFirst();
		emit minuteChanged();
	}
}
