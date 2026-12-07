// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/loudness.h"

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

// For the values between the samples: three more for each, from the twelve samples around it,
// with a sinc under a Kaiser window. Twelve taps for each of the four places.
constexpr int kTaps = 12;
struct Between {
	float tap[3][kTaps];
	Between() {
		const auto bessel = [](double x) {
			double sum = 1, term = 1;
			for (int k = 1; k < 40; ++k) {
				term *= (x / (2.0 * k)) * (x / (2.0 * k));
				sum += term;
			}
			return sum;
		};
		const double beta = 7.0;
		for (int phase = 1; phase <= 3; ++phase) {
			double sum = 0;
			double taps[kTaps];
			for (int i = 0; i < kTaps; ++i) {
				// The value at `phase`/4 of the way from sample 5 to sample 6 of the twelve.
				const double x = (i - 5) - phase / 4.0;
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
	for (const Channel c : speakers) {
		const bool surround = c == Channel::SL || c == Channel::SR || c == Channel::BL || c == Channel::BR;
		// A file with one channel is heard from both loudspeakers: it counts twice, as the same
		// music in two channels would (which is also how ReplayGain has it). Whatever the file
		// calls that channel.
		weight_.push_back(c == Channel::LFE ? 0.0 : surround ? 1.41 : speakers.size() == 1 ? 2.0 : 1.0);
	}
	state_.assign((size_t)channels_ * 4, 0.0);
	step_frames_ = std::max<size_t>(1, (size_t)(rate / 10.0 + 0.5));
	history_.assign((size_t)channels_ * kTaps, 0.0f);
}

void LoudnessMeter::add(const float* samples, size_t frames) {
	const Between& values = between();
	for (size_t f = 0; f < frames; ++f) {
		const float* frame = samples + f * channels_;
		for (unsigned c = 0; c < channels_; ++c) {
			const double x = frame[c];
			const double magnitude = std::fabs(x);
			if (magnitude > sample_peak_) sample_peak_ = magnitude;
			// The highest value between the samples. (Looked for only where the samples themselves
			// are high enough for it to matter: half of the highest so far.)
			float* past = history_.data() + (size_t)c * kTaps;
			past[history_at_] = (float)x;
			if (magnitude * 2.0 > true_peak_) {
				for (int phase = 0; phase < 3; ++phase) {
					double sum = 0;
					// The twelve last samples, oldest first, begin behind the one just written.
					for (int i = 0; i < kTaps; ++i) sum += (double)past[(history_at_ + 1 + (size_t)i) % kTaps] * values.tap[phase][i];
					if (std::fabs(sum) > true_peak_) true_peak_ = std::fabs(sum);
				}
			}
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
