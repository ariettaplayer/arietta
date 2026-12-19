// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstring>
#include <vector>

#include "engine/audio_format.h"
#include "engine/volume.h"

namespace arietta {

// The direct outputs count positions, delays and free space in device bytes.
// For float to integer conversion the queue stores the original samples instead,
// so the current volume and fades can act on peaks before clipping. Storage is
// allocated before playback. The producer and consumer publish positions outside.
class OutputRing {
public:
	// ALSA preallocates and locks its storage. Windows asks for a frame count.
	std::vector<uint8_t> storage;

	void configure(size_t stride, const AudioFormat& input, bool integer_pcm, size_t frames = 0) {
		stride_ = stride;
		format_ = input.pcm;
		convert_ = integer_pcm && floating_pcm(format_);
		stored_ = convert_ ? input.frame_bytes() : stride_;
		if (frames) storage.resize(frames * stored_);
		capacity_ = storage.size() / stored_ * stride_;
	}

	size_t size() const { return capacity_; }
	bool stores_float() const { return convert_; }

	// The caller only writes whole frames. Return how far to advance the input.
	size_t write(uint64_t pos, const uint8_t* src, size_t bytes) {
		const size_t at = offset(pos % capacity_);
		const size_t n = offset(bytes);
		const size_t first = std::min(n, offset(capacity_) - at);
		std::memcpy(storage.data() + at, src, first);
		if (n > first) std::memcpy(storage.data(), src + first, n - first);
		return n;
	}

	void read(uint64_t pos, uint8_t* dst, size_t frames, VolumeKernel* volume) const {
		const size_t at = size_t(pos % capacity_);
		const size_t first = std::min(frames, (capacity_ - at) / stride_);
		if (convert_) {
			volume->process(dst, first, storage.data() + offset(at), format_);
			if (frames > first) volume->process(dst + first * stride_, frames - first, storage.data(), format_);
		} else {
			std::memcpy(dst, storage.data() + at, first * stride_);
			if (frames > first) std::memcpy(dst + first * stride_, storage.data(), (frames - first) * stride_);
			if (volume) volume->process(dst, frames);
		}
	}

private:
	size_t offset(size_t bytes) const { return convert_ ? bytes / stride_ * stored_ : bytes; }
	size_t stride_ = 0, stored_ = 0, capacity_ = 0;
	PcmFormat format_ = PcmFormat::S16;
	bool convert_ = false;
};

}  // namespace arietta
