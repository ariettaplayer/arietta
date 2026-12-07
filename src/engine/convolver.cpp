// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/convolver.h"

#include <algorithm>
#include <cstring>

namespace arietta {

std::shared_ptr<const ConvolverPlan> ConvolverPlan::make(const std::vector<std::vector<double>>& filters, size_t delay, size_t block) {
	size_t points = 0;
	for (const auto& f : filters) points = std::max(points, f.size());
	if (filters.empty() || points == 0) return nullptr;
	auto plan = std::make_shared<ConvolverPlan>();
	// About an eighth of the response per block: then the transforms and the sums over the pieces
	// cost about the same. Not below 256 frames (short filters are cheap anyway) and not above
	// 16384, so that the audio does not come out in long bursts.
	if (block == 0) block = std::clamp<size_t>(RealFft::power_of_two_from((points + 7) / 8), 256, 16384);
	plan->block = block;
	plan->points = points;
	plan->delay = delay;
	plan->pieces = (points + block - 1) / block;
	RealFft fft(2 * block);
	const size_t width = 2 * (block + 1);
	std::vector<double> piece(2 * block);
	for (const auto& f : filters) {
		std::vector<double> spectra(plan->pieces * width);
		std::vector<bool> silent(plan->pieces, true);
		for (size_t p = 0; p < plan->pieces; ++p) {
			std::fill(piece.begin(), piece.end(), 0.0);
			for (size_t i = 0; i < block && p * block + i < f.size(); ++i) {
				piece[i] = f[p * block + i];
				if (piece[i] != 0.0) silent[p] = false;
			}
			if (!silent[p]) fft.forward(piece.data(), spectra.data() + p * width);
		}
		plan->spectra.push_back(std::move(spectra));
		plan->silent.push_back(std::move(silent));
	}
	return plan;
}

Convolver::Convolver(std::shared_ptr<const ConvolverPlan> plan, unsigned channels) : plan_(std::move(plan)), channels_(channels), fft_(2 * plan_->block) {
	const size_t width = 2 * (plan_->block + 1);
	recent_.assign(channels_, std::vector<double>(2 * plan_->block, 0.0));
	line_.assign(channels_, std::vector<double>(plan_->pieces * width, 0.0));
	sum_.resize(width);
	time_.resize(2 * plan_->block);
	block_out_.resize(plan_->block * channels_);
	reset();
}

void Convolver::reset() {
	for (auto& r : recent_) std::fill(r.begin(), r.end(), 0.0);
	for (auto& l : line_) std::fill(l.begin(), l.end(), 0.0);
	fill_ = head_ = 0;
	taken_ = given_ = 0;
	skip_ = plan_->delay;
}

// A block is full: its spectrum joins the line, and the block of output that is now complete is
// the sum over the pieces of (the spectrum of the block so many blocks ago) times (that piece).
// The transform works on two blocks at a time, the one before and this one; the second half of
// what comes back is free of the wrap-around a transform's product has.
void Convolver::run_block(std::vector<double>& out, uint64_t at_most) {
	const size_t block = plan_->block, pieces = plan_->pieces, width = 2 * (block + 1);
	for (unsigned c = 0; c < channels_; ++c) {
		double* recent = recent_[c].data();
		double* line = line_[c].data();
		fft_.forward(recent, line + head_ * width);
		const size_t which = plan_->spectra.size() == 1 ? 0 : std::min<size_t>(c, plan_->spectra.size() - 1);
		const double* filter = plan_->spectra[which].data();
		const std::vector<bool>& silent = plan_->silent[which];
		std::fill(sum_.begin(), sum_.end(), 0.0);
		double* sum = sum_.data();
		for (size_t p = 0; p < pieces; ++p) {
			if (silent[p]) continue;
			const double* x = line + ((head_ + pieces - p) % pieces) * width;
			const double* h = filter + p * width;
			for (size_t i = 0; i < width; i += 2) {
				sum[i] += x[i] * h[i] - x[i + 1] * h[i + 1];
				sum[i + 1] += x[i] * h[i + 1] + x[i + 1] * h[i];
			}
		}
		fft_.inverse(sum, time_.data());
		for (size_t i = 0; i < block; ++i) block_out_[i * channels_ + c] = time_[block + i];
		std::memcpy(recent, recent + block, block * sizeof(double));
	}
	head_ = (head_ + 1) % pieces;
	fill_ = 0;
	// The filter's own delay is left out at the start; at the end no more is given than was taken in.
	size_t from = 0;
	if (skip_ > 0) {
		from = (size_t)std::min<uint64_t>(skip_, block);
		skip_ -= from;
	}
	const size_t count = (size_t)std::min<uint64_t>(block - from, at_most > given_ ? at_most - given_ : 0);
	out.insert(out.end(), block_out_.begin() + (ptrdiff_t)(from * channels_), block_out_.begin() + (ptrdiff_t)((from + count) * channels_));
	given_ += count;
}

void Convolver::feed(const double* in, size_t frames, std::vector<double>& out, uint64_t at_most) {
	const size_t block = plan_->block;
	size_t done = 0;
	while (done < frames) {
		const size_t take = std::min(frames - done, block - fill_);
		for (unsigned c = 0; c < channels_; ++c) {
			double* to = recent_[c].data() + block + fill_;
			if (in)
				for (size_t i = 0; i < take; ++i) to[i] = in[(done + i) * channels_ + c];
			else std::fill(to, to + take, 0.0);
		}
		fill_ += take;
		done += take;
		if (fill_ == block) run_block(out, at_most);
	}
}

void Convolver::process(const double* in, size_t frames, std::vector<double>& out) {
	taken_ += frames;
	feed(in, frames, out, UINT64_MAX);
}

void Convolver::finish(std::vector<double>& out) {
	// Silence follows, until everything that went in has come out.
	while (given_ < taken_) feed(nullptr, plan_->block - fill_, out, taken_);
	reset();
}

void convolve_plainly(const std::vector<double>& signal, const std::vector<double>& filter, size_t delay, std::vector<double>& out) {
	out.assign(signal.size(), 0.0);
	for (size_t n = 0; n < signal.size(); ++n) {
		// Output n is the sum that stands at place n + delay of the plain product.
		const size_t at = n + delay;
		long double acc = 0;
		const size_t k_from = at >= signal.size() ? at - signal.size() + 1 : 0;
		for (size_t k = k_from; k < filter.size() && k <= at; ++k) acc += (long double)filter[k] * signal[at - k];
		out[n] = (double)acc;
	}
}

}  // namespace arietta
