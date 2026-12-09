// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/range_source.h"

#include <algorithm>
#include <cmath>

namespace arietta {

// Where a time lies in the stream of bytes, on a whole sample of all channels.
uint64_t RangeSource::bytes_at(double seconds) const {
	const AudioFormat& f = inner_->format();
	if (f.kind == SampleKind::DSD) return (uint64_t)std::llround(seconds * f.rate / 8.0) * f.channels;
	return (uint64_t)std::llround(seconds * f.rate) * f.frame_bytes();
}

RangeSource::RangeSource(std::unique_ptr<Source> inner, double from, double to, const TrackInfo* info) : inner_(std::move(inner)), from_(std::max(0.0, from)) {
	info_ = info ? *info : inner_->info();
	const double whole = inner_->duration();
	// First to the start: the audio may be of another kind there than at the file's beginning.
	if (from_ > 0 && !inner_->seek(from_)) throw SourceError("cannot go to the start of this part of the file");
	if (to > from_) {
		bounded_ = true;
		to_ = to;
		length_ = left_ = bytes_at(to) - bytes_at(from_);
		duration_ = to - from_;
	} else {
		duration_ = whole > from_ ? whole - from_ : 0;
	}
}

bool RangeSource::go_on(double& from) {
	double at = 0;
	if (!inner_->go_on(at)) return false;
	from = std::max(0.0, at - from_);
	// What is left of the part, counted in the new kind of audio.
	if (bounded_) {
		left_ = to_ > at ? bytes_at(to_) - bytes_at(at) : 0;
		length_ = bytes_at(to_) - bytes_at(from_);
	}
	return true;
}

size_t RangeSource::read(uint8_t* dst, size_t max_bytes) {
	if (bounded_) max_bytes = (size_t)std::min<uint64_t>(max_bytes, left_);
	if (max_bytes == 0) return 0;
	const size_t n = inner_->read(dst, max_bytes);
	if (bounded_) left_ -= n;
	return n;
}

bool RangeSource::seek(double seconds) {
	seconds = std::max(0.0, seconds);
	if (!inner_->seek(from_ + seconds)) return false;
	// (Counted in the kind of audio there, which the seek has taken up.)
	if (bounded_) left_ = to_ > from_ + seconds ? bytes_at(to_) - bytes_at(from_ + seconds) : 0;
	return true;
}

}  // namespace arietta
