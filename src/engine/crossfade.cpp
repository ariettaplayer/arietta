// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "crossfade.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace arietta {

bool can_crossfade(const AudioFormat& stream) { return stream.kind == SampleKind::PCM && stream.channels > 0 && stream.rate > 0; }

namespace {

void read_samples(const AudioFormat& f, const uint8_t* p, size_t count, double* x) {
	switch (f.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < count; ++i) x[i] = (int16_t)((uint16_t)p[2 * i] | (uint16_t)p[2 * i + 1] << 8) / 32768.0;
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < count; ++i) {
			int32_t v;
			std::memcpy(&v, p + 4 * i, 4);
			x[i] = v / 2147483648.0;
		}
		break;
	case PcmFormat::F32:
		for (size_t i = 0; i < count; ++i) {
			float v;
			std::memcpy(&v, p + 4 * i, 4);
			x[i] = v;
		}
		break;
	case PcmFormat::F64: std::memcpy(x, p, count * 8); break;
	}
}


}  // namespace

void Crossfader::reset() {
	held_.clear();
	mixing_ = false;
	plain_ = extra_ = done_ = length_ = 0;
	dither_.reset();
}

void Crossfader::hold(const uint8_t* data, size_t bytes) { held_.insert(held_.end(), data, data + bytes); }

void Crossfader::give_up_front(size_t bytes, size_t frame, std::vector<uint8_t>& out) {
	if (frame > 0) bytes -= bytes % frame;
	bytes = std::min(bytes, held_.size());
	out.insert(out.end(), held_.begin(), held_.begin() + (ptrdiff_t)bytes);
	held_.erase(held_.begin(), held_.begin() + (ptrdiff_t)bytes);
}

size_t Crossfader::begin(const AudioFormat& stream, size_t extra, size_t plain) {
	format_ = stream;
	plain_ = plain;
	extra_ = extra;
	done_ = 0;
	length_ = held_.size() + extra;
	mixing_ = length_ > 0;
	const unsigned bits = stream.pcm == PcmFormat::S16 ? 16 : std::clamp(stream.bits ? stream.bits : 24u, 8u, 32u);
	dither_.reset();
	if (!floating_pcm(stream.pcm) && bits <= 24) dither_ = std::make_unique<Dither>(stream.channels, bits, stream.rate);
	return length_;
}

void Crossfader::lay_over(const uint8_t* next, size_t bytes, std::vector<uint8_t>& out) {
	// `bytes` of the fade from `done_` on, with `next` laid over what is held (or nothing, where
	// `next` is null).
	const size_t frame = format_.frame_bytes();
	const size_t frames = bytes / frame, count = frames * format_.channels;
	if (frames == 0) return;
	a_.resize(count);
	b_.assign(count, 0.0);
	read_samples(format_, held_.data() + done_, count, a_.data());
	if (next) read_samples(format_, next, count, b_.data());
	const size_t total = length_ / frame, first = done_ / frame;
	for (size_t i = 0; i < frames; ++i) {
		const double t = ((double)(first + i) + 0.5) / (double)total;
		const double in = 0.5 - 0.5 * std::cos(std::numbers::pi * t), away = 1.0 - in;
		for (size_t c = 0; c < format_.channels; ++c) {
			double& x = a_[i * format_.channels + c];
			x = x * away + b_[i * format_.channels + c] * in;
		}
	}
	const size_t at = out.size();
	out.resize(at + frames * frame);
	uint8_t* p = out.data() + at;
	if (format_.pcm == PcmFormat::F64) {
		std::memcpy(p, a_.data(), count * sizeof(double));
	} else if (format_.pcm == PcmFormat::F32) {
		for (size_t i = 0; i < count; ++i) {
			const float v = (float)a_[i];
			std::memcpy(p + 4 * i, &v, 4);
		}
	} else if (dither_) {
		ints_.resize(count);
		dither_->process(a_.data(), frames, ints_.data());
		const unsigned shift = format_.pcm == PcmFormat::S16 ? 0 : 32 - dither_->bits();
		for (size_t i = 0; i < count; ++i) {
			if (format_.pcm == PcmFormat::S16) {
				const uint16_t u = (uint16_t)(int16_t)ints_[i];
				p[2 * i] = (uint8_t)u;
				p[2 * i + 1] = (uint8_t)(u >> 8);
			} else {
				const int32_t v = (int32_t)((uint32_t)ints_[i] << shift);
				std::memcpy(p + 4 * i, &v, 4);
			}
		}
	} else {
		for (size_t i = 0; i < count; ++i) {
			const double s = std::round(a_[i] * 2147483648.0);
			const int32_t v = (int32_t)std::clamp(s, -2147483648.0, 2147483647.0);
			std::memcpy(p + 4 * i, &v, 4);
		}
	}
	done_ += frames * frame;
}

void Crossfader::mix(const uint8_t* data, size_t bytes, std::vector<uint8_t>& out) {
	if (!mixing_) {
		out.insert(out.end(), data, data + bytes);
		return;
	}
	// The end of the track before, still coming out of the stages: what comes before the fade ...
	if (plain_ > 0) {
		const size_t take = std::min(plain_, bytes);
		out.insert(out.end(), data, data + take);
		plain_ -= take;
		data += take;
		bytes -= take;
	}
	// ... and what is part of it.
	if (extra_ > 0) {
		const size_t take = std::min(extra_, bytes);
		held_.insert(held_.end(), data, data + take);
		extra_ -= take;
		data += take;
		bytes -= take;
	}
	if (bytes == 0) return;
	const size_t frame = format_.frame_bytes();
	const size_t over = std::min(bytes - bytes % frame, length_ - done_);
	lay_over(data, over, out);
	data += over;
	bytes -= over;
	if (done_ >= length_) {
		held_.clear();
		mixing_ = false;
		dither_.reset();
	}
	out.insert(out.end(), data, data + bytes);
}

void Crossfader::release(std::vector<uint8_t>& out) {
	if (mixing_) {
		// The next track ended before the fade did (or the stream ends): the rest fades out alone.
		extra_ = 0;
		length_ = std::min(length_, held_.size());
		if (done_ < length_) lay_over(nullptr, length_ - done_, out);
	} else {
		out.insert(out.end(), held_.begin(), held_.end());
	}
	reset();
}

}  // namespace arietta
