// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/volume.h"
#include "engine/float_samples.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace arietta {

namespace {

constexpr size_t kBlock = 256;                 // frames worked on at a time, on the stack
constexpr unsigned kMaxKernelChannels = 8;

unsigned container_bits(VolumeKernel::Container c) {
	switch (c) {
	case VolumeKernel::Container::S16: return 16;
	case VolumeKernel::Container::S24_3: return 24;
	case VolumeKernel::Container::S24_LOW: return 24;
	case VolumeKernel::Container::S32: return 32;
	case VolumeKernel::Container::F32: return 24;    // what a float holds exactly
	}
	return 16;
}

size_t container_bytes(VolumeKernel::Container c) {
	return c == VolumeKernel::Container::S16 ? 2 : c == VolumeKernel::Container::S24_3 ? 3 : 4;
}

}  // namespace

void VolumeKernel::configure(unsigned channels, uint32_t rate, Container container, unsigned audio_bits) {
	channels_ = std::clamp(channels, 1u, kMaxKernelChannels);
	container_ = container;
	audio_bits_ = container == Container::F32 ? 24 : audio_bits;
	// A change of volume is nine tenths done after about twelve milliseconds.
	step_ = rate > 0 ? 1.0 - std::exp(-1.0 / (0.005 * rate)) : 1.0;
	current_ = target_.load(std::memory_order_relaxed);
	working_bits_ = 0;
	// A fade takes 15 ms: long enough that nothing clicks, short enough to feel immediate.
	fade_step_ = rate > 0 ? 1.0 / (0.015 * rate) : 1.0;
	fade_ = 1.0;
	fade_dir_ = 0;
	fade_cmd_ = 0;
	silent_ = false;
	rate_.store(rate, std::memory_order_relaxed);
	dithers_.clear();
	dithers_.reserve(17);
	for (unsigned bits = 8; bits <= 24; ++bits) dithers_.emplace_back(channels_, bits, rate, true, 0x9E3779B97F4A7C15ull + bits);
}

// The bits the device takes, no more than the buffer's samples hold (not known: those).
unsigned VolumeKernel::taken_bits() const {
	const unsigned container = container_bits(container_);
	const unsigned device = device_bits_.load(std::memory_order_relaxed);
	return std::clamp(device == 0 ? container : std::min(device, container), 8u, 32u);
}

// The grid the samples are brought to while the stage is at work: what the device takes, and no
// more than the way to it carries exactly.
unsigned VolumeKernel::out_bits() const {
	return std::clamp(std::min(taken_bits(), carry_bits_.load(std::memory_order_relaxed)), 8u, 32u);
}

bool VolumeKernel::process(uint8_t* data, size_t frames, const uint8_t* input, PcmFormat format) {
	const double target = target_.load(std::memory_order_relaxed);
	if (settle_.exchange(false, std::memory_order_relaxed)) current_ = target;
	switch (fade_cmd_.exchange(0, std::memory_order_relaxed)) {
	case 1: fade_dir_ = -1; break;
	case 2:
		fade_ = 0.0;
		fade_dir_ = +1;
		silent_.store(false, std::memory_order_relaxed);
		break;
	case 3:
		fade_ = 1.0;
		fade_dir_ = 0;
		silent_.store(false, std::memory_order_relaxed);
		break;
	}
	const bool fading = fade_dir_ != 0 || fade_ != 1.0;
	const unsigned bits = out_bits();
	const bool reduce = audio_bits_ > taken_bits();      // at full volume: only for a device that takes fewer bits
	if (!input && current_ == 1.0 && target == 1.0 && !reduce && !fading) {
		working_bits_.store(0, std::memory_order_relaxed);
		return false;
	}
	// What the path line shows is the volume and the reduction of bits. A fade is a moment, not a
	// state of the path: a pause must not read as "the volume is changing" for as long as it lasts.
	working_bits_.store(current_ != 1.0 || target != 1.0 || reduce ? bits : 0, std::memory_order_relaxed);
	const size_t width = container_bytes(container_);
	double x[kBlock * kMaxKernelChannels];
	int32_t q[kBlock * kMaxKernelChannels];
	for (size_t done = 0; done < frames;) {
		size_t n = std::min(kBlock, frames - done);
		if (!input && current_ == 1.0 && target == 1.0 && !reduce) {
			// Only a fade keeps the stage at work. Once it has come all the way up, what follows is
			// left exactly as it is, from that very sample on.
			if (fade_dir_ == 0 && fade_ == 1.0) break;
			if (fade_dir_ > 0) n = std::min(n, (size_t)std::ceil((1.0 - fade_) / fade_step_));
			if (n == 0) {
				fade_ = 1.0;
				fade_dir_ = 0;
				break;
			}
		}
		const size_t count = n * channels_;
		uint8_t* p = data + done * channels_ * width;
		// in: full scale is 1.0
		if (input) {
			const size_t start = done * channels_;
			if (format == PcmFormat::F64)
				std::memcpy(x, input + start * sizeof(double), count * sizeof(double));
			else
				for (size_t i = 0; i < count; ++i) x[i] = read_float_sample(input, start + i, format);
		} else switch (container_) {
		case Container::S16:
			for (size_t i = 0; i < count; ++i) x[i] = (int16_t)((uint16_t)p[2 * i] | (uint16_t)p[2 * i + 1] << 8) / 32768.0;
			break;
		case Container::S24_3:
			for (size_t i = 0; i < count; ++i) {
				const uint32_t u = (uint32_t)p[3 * i] << 8 | (uint32_t)p[3 * i + 1] << 16 | (uint32_t)p[3 * i + 2] << 24;
				x[i] = (int32_t)u / 2147483648.0;
			}
			break;
		case Container::S24_LOW:
			for (size_t i = 0; i < count; ++i) {
				int32_t v;
				std::memcpy(&v, p + 4 * i, 4);
				x[i] = v / 8388608.0;
			}
			break;
		case Container::S32:
			for (size_t i = 0; i < count; ++i) {
				int32_t v;
				std::memcpy(&v, p + 4 * i, 4);
				x[i] = v / 2147483648.0;
			}
			break;
		case Container::F32:
			for (size_t i = 0; i < count; ++i) {
				float v;
				std::memcpy(&v, p + 4 * i, 4);
				x[i] = v;
			}
			break;
		}
		// the volume, gliding to where it should be
		bool silent = true;
		for (size_t f = 0; f < n; ++f) {
			if (current_ != target) {
				current_ += (target - current_) * step_;
				if (std::fabs(target - current_) < 1e-6) current_ = target;
			}
			double level = current_;
			if (fading) {
				if (fade_dir_ != 0) {
					fade_ += fade_dir_ * fade_step_;
					if (fade_ <= 0.0) {
						fade_ = 0.0;
						fade_dir_ = 0;
						silent_.store(true, std::memory_order_relaxed);
					} else if (fade_ >= 1.0) {
						fade_ = 1.0;
						fade_dir_ = 0;
					}
				}
				level *= 0.5 - 0.5 * std::cos(3.14159265358979323846 * fade_);
			}
			silent = silent && level == 0.0;
			for (unsigned c = 0; c < channels_; ++c) x[f * channels_ + c] *= level;
		}
		// out: the device's bits, with dither; 32 bits need none (the error lies 190 dB down)
		if (silent) {
			std::memset(p, 0, count * width);         // volume at nothing: digital silence, not dither noise
		} else if (bits <= 24) {
			dithers_[bits - 8].process(x, n, q);
			const unsigned up = container_bits(container_) - bits;
			switch (container_) {
			case Container::S16:
				for (size_t i = 0; i < count; ++i) {
					const auto v = (uint16_t)((uint32_t)q[i] << up);
					p[2 * i] = (uint8_t)v;
					p[2 * i + 1] = (uint8_t)(v >> 8);
				}
				break;
			case Container::S24_3:
				for (size_t i = 0; i < count; ++i) {
					const uint32_t v = (uint32_t)q[i] << up;
					p[3 * i] = (uint8_t)v;
					p[3 * i + 1] = (uint8_t)(v >> 8);
					p[3 * i + 2] = (uint8_t)(v >> 16);
				}
				break;
			case Container::S24_LOW:
				for (size_t i = 0; i < count; ++i) {
					const int32_t v = q[i] * (1 << up);            // sign and all, at the bottom of the word
					std::memcpy(p + 4 * i, &v, 4);
				}
				break;
			case Container::S32:
				for (size_t i = 0; i < count; ++i) {
					const int32_t v = (int32_t)((uint32_t)q[i] << (32 - bits));
					std::memcpy(p + 4 * i, &v, 4);
				}
				break;
			case Container::F32: {
				const double unit = 1.0 / (double)(1u << (bits - 1));
				for (size_t i = 0; i < count; ++i) {
					const auto v = (float)(q[i] * unit);
					std::memcpy(p + 4 * i, &v, 4);
				}
				break;
			}
			}
		} else {
			for (size_t i = 0; i < count; ++i) {
				const double scaled = std::nearbyint(x[i] * 2147483648.0);
				const auto v = (int32_t)std::clamp(scaled, -2147483648.0, 2147483647.0);
				std::memcpy(p + 4 * i, &v, 4);
			}
		}
		done += n;
	}
	return true;
}

}  // namespace arietta
