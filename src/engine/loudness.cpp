// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/loudness.h"
#include "engine/tiny_numbers.h"

#include <algorithm>
#include <cmath>

namespace arietta {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kAbsoluteGate = -70.0;            // LUFS
constexpr double kRelativeGate = -10.0;            // LU below what passes the absolute gate

double lufs_of(double power) { return power > 0 ? -0.691 + 10.0 * std::log10(power) : kSilentLufs; }
double power_of(double lufs) { return std::pow(10.0, (lufs + 0.691) / 10.0); }

// The two filters of the standard, which gives their coefficients for 48 kHz only. These are the
// analogue filters behind those numbers, made anew for the rate in use (at 48 kHz the result is
// the standard's own numbers, which a test checks).
void k_weighting(uint32_t rate, double shelf[5], double highpass[5]) {
	{
		const double f0 = 1681.974450955533, gain_db = 3.999843853973347, q = 0.7071752369554196;
		const double k = std::tan(kPi * f0 / rate), vh = std::pow(10.0, gain_db / 20.0), vb = std::pow(vh, 0.4996667741545416);
		const double a0 = 1.0 + k / q + k * k;
		shelf[0] = (vh + vb * k / q + k * k) / a0;
		shelf[1] = 2.0 * (k * k - vh) / a0;
		shelf[2] = (vh - vb * k / q + k * k) / a0;
		shelf[3] = 2.0 * (k * k - 1.0) / a0;
		shelf[4] = (1.0 - k / q + k * k) / a0;
	}
	{
		const double f0 = 38.13547087602444, q = 0.5003270373238773;
		const double k = std::tan(kPi * f0 / rate);
		const double a0 = 1.0 + k / q + k * k;
		highpass[0] = 1.0;
		highpass[1] = -2.0;
		highpass[2] = 1.0;
		highpass[3] = 2.0 * (k * k - 1.0) / a0;
		highpass[4] = (1.0 - k / q + k * k) / a0;
	}
}

// For the values between the samples: three more for each (four places to a sample, as the
// standard has it), from the 32 samples around it, with a sinc under a Kaiser window; then a
// parabola through the highest of those places and its neighbours finds a crest that lies between
// two of them. Measured on a click of music band-limited at 20 kHz (44.1 kHz), its crest anywhere
// between two samples: within 0.023 dB (the standard's twelve taps without the parabola: 0.5 dB
// low); a crest of a full-band click within 0.4 dB.
constexpr int kTaps = 32;
constexpr int kBefore = kTaps / 2 - 1;   // the places lie between samples kBefore and kBefore + 1 of the window
struct Between {
	float tap[3][kTaps];
	Between() {
		const auto bessel = [](double x) {
			double sum = 1, term = 1;
			for (int k = 1; k < 60; ++k) {
				term *= (x / (2.0 * k)) * (x / (2.0 * k));
				sum += term;
			}
			return sum;
		};
		const double beta = 8.0;
		for (int phase = 1; phase <= 3; ++phase) {
			double sum = 0;
			double taps[kTaps];
			for (int i = 0; i < kTaps; ++i) {
				// The value at `phase`/4 of the way from sample kBefore to the next.
				const double x = (i - kBefore) - phase / 4.0;
				const double sinc = x == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
				const double w = x / (kTaps / 2.0);
				const double window = std::fabs(w) >= 1 ? 0 : bessel(beta * std::sqrt(1 - w * w)) / bessel(beta);
				taps[i] = sinc * window;
				sum += taps[i];
			}
			for (int i = 0; i < kTaps; ++i) tap[phase - 1][i] = (float)(taps[i] / sum);
		}
	}
};
const Between& between() {
	static const Between table;
	return table;
}

// Looks between samples kBefore and kBefore + 1 of the last kTaps samples of one channel (`past`,
// a ring whose oldest sample is at `oldest`) and raises `peak` to the highest value there.
// `last_place`: the value at the place just before sample kBefore, worked out with the window
// before (NaN where it was not); it becomes this window's last place.
void look_between(const float* past, size_t oldest, float& last_place, double& peak) {
	const auto at = [&](int i) { return (double)past[(oldest + (size_t)i) % kTaps]; };
	// Only where the samples around the places are high enough for a crest there to matter: a
	// crest of music between two samples lies less than 6 dB above the highest of the four nearest
	// (a full-band click, the worst, 3.9 dB).
	double near = 0;
	for (int i = kBefore - 1; i <= kBefore + 2; ++i) near = std::max(near, std::fabs(at(i)));
	if (near * 2.0 <= peak) {
		last_place = NAN;
		return;
	}
	const Between& values = between();
	// The sample, the three places, the next sample, and the place before them: by magnitude,
	// which near a crest have one sign.
	double seq[6];
	seq[0] = std::isnan(last_place) ? -1.0 : std::fabs((double)last_place);
	seq[1] = std::fabs(at(kBefore));
	for (int phase = 0; phase < 3; ++phase) {
		double sum = 0;
		for (int i = 0; i < kTaps; ++i) sum += at(i) * values.tap[phase][i];
		seq[2 + phase] = std::fabs(sum);
	}
	seq[5] = std::fabs(at(kBefore + 1));
	last_place = (float)seq[4];
	for (int i = 1; i <= 4; ++i) {
		peak = std::max(peak, seq[i]);
		const double a = seq[i - 1], b = seq[i], c = seq[i + 1];
		if (a < 0 || b < a || b < c) continue;
		const double d = a - 2 * b + c;
		if (d < 0) peak = std::max(peak, b - (a - c) * (a - c) / (8 * d));
	}
}

}  // namespace

std::vector<double> k_weighting_coefficients(uint32_t rate) {
	double shelf[5], highpass[5];
	k_weighting(rate, shelf, highpass);
	std::vector<double> out(shelf, shelf + 5);
	out.insert(out.end(), highpass, highpass + 5);
	return out;
}

LoudnessMeter::LoudnessMeter(uint32_t rate, const std::vector<Channel>& speakers) : channels_((unsigned)speakers.size()) {
	double shelf[5], highpass[5];
	k_weighting(rate, shelf, highpass);
	shelf_ = {shelf[0], shelf[1], shelf[2], shelf[3], shelf[4]};
	highpass_ = {highpass[0], highpass[1], highpass[2], highpass[3], highpass[4]};
	// Loudspeakers beside the listener count more; those behind them do not where there are both (BS.1770: up to 120 degrees).
	const bool sides = std::any_of(speakers.begin(), speakers.end(), [](Channel c) { return c == Channel::SL || c == Channel::SR; });
	for (const Channel c : speakers) {
		const bool surround = c == Channel::SL || c == Channel::SR || (!sides && (c == Channel::BL || c == Channel::BR));
		// A file with one channel is heard from both loudspeakers: it counts twice, as the same
		// music in two channels would (which is also how ReplayGain has it). Whatever the file
		// calls that channel.
		weight_.push_back(c == Channel::LFE ? 0.0 : surround ? 1.41 : speakers.size() == 1 ? 2.0 : 1.0);
	}
	state_.assign((size_t)channels_ * 4, 0.0);
	step_frames_ = std::max<size_t>(1, (size_t)(rate / 10.0 + 0.5));
	history_.assign((size_t)channels_ * kTaps, 0.0f);
	last_place_.assign(channels_, NAN);
}

double LoudnessMeter::true_peak() const {
	// What lies between the last samples is looked at as if silence followed: on copies, so that
	// more can still be added.
	double peak = true_peak_;
	std::vector<float> past = history_;
	std::vector<float> last = last_place_;
	for (unsigned c = 0; c < channels_; ++c) {
		size_t at = history_at_;
		for (int i = 0; i < kTaps / 2; ++i) {
			past[(size_t)c * kTaps + at] = 0.0f;
			look_between(past.data() + (size_t)c * kTaps, (at + 1) % kTaps, last[c], peak);
			at = (at + 1) % kTaps;
		}
	}
	return std::max(peak, sample_peak_);
}

void LoudnessMeter::add(const float* samples, size_t frames) {
	const TinyAsZero tiny;
	for (size_t f = 0; f < frames; ++f) {
		const float* frame = samples + f * channels_;
		for (unsigned c = 0; c < channels_; ++c) {
			const double x = frame[c];
			const double magnitude = std::fabs(x);
			if (magnitude > sample_peak_) sample_peak_ = magnitude;
			// The highest value between the samples, kTaps / 2 samples back. The last samples,
			// oldest first, begin behind the one just written.
			float* past = history_.data() + (size_t)c * kTaps;
			past[history_at_] = (float)x;
			look_between(past, (history_at_ + 1) % kTaps, last_place_[c], true_peak_);
			// The two filters, one after the other (transposed direct form II).
			double* s = state_.data() + (size_t)c * 4;
			const double y1 = shelf_.b0 * x + s[0];
			s[0] = shelf_.b1 * x - shelf_.a1 * y1 + s[1];
			s[1] = shelf_.b2 * x - shelf_.a2 * y1;
			const double y2 = highpass_.b0 * y1 + s[2];
			s[2] = highpass_.b1 * y1 - highpass_.a1 * y2 + s[3];
			s[3] = highpass_.b2 * y1 - highpass_.a2 * y2;
			step_power_ += weight_[c] * y2 * y2;
		}
		history_at_ = (history_at_ + 1) % kTaps;
		if (++in_step_ < step_frames_) continue;
		// A tenth of a second is full. With the three before it, it is a block.
		const double step = step_power_ / (double)step_frames_;
		if (++steps_ >= 4) blocks_.push_back((float)((last_steps_[0] + last_steps_[1] + last_steps_[2] + step) / 4.0));
		last_steps_[0] = last_steps_[1];
		last_steps_[1] = last_steps_[2];
		last_steps_[2] = step;
		step_power_ = 0;
		in_step_ = 0;
	}
}

double LoudnessMeter::integrated() const { return integrated({&blocks_}); }

double LoudnessMeter::integrated(const std::vector<const std::vector<float>*>& pieces) {
	// First gate: what is not silence. Second gate: what is no more than 10 LU below the average of that.
	const double silence = power_of(kAbsoluteGate);
	double sum = 0;
	size_t count = 0;
	for (const std::vector<float>* piece : pieces)
		for (const float power : *piece)
			if (power >= silence) {
				sum += power;
				++count;
			}
	if (count == 0) return kSilentLufs;
	const double threshold = power_of(lufs_of(sum / (double)count) + kRelativeGate);
	sum = 0;
	count = 0;
	for (const std::vector<float>* piece : pieces)
		for (const float power : *piece)
			if (power >= silence && power >= threshold) {
				sum += power;
				++count;
			}
	return count == 0 ? kSilentLufs : lufs_of(sum / (double)count);
}

}  // namespace arietta
