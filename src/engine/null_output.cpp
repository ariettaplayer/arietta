// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/null_output.h"

#include <algorithm>
#include <thread>

namespace arietta {

namespace {

double rate_of(const AudioFormat& f) {
	// DSD is carried a byte (eight samples) per channel at a time.
	if (f.kind == SampleKind::DSD) return (double)f.rate / 8.0 * f.channels;
	return (double)f.rate * (double)f.frame_bytes();
}

}  // namespace

void NullOutput::advance() const {
	const auto now = std::chrono::steady_clock::now();
	if (open_ && !paused_) played_ = std::min((double)written_, played_ + std::chrono::duration<double>(now - seen_).count() * rate_of(fmt_));
	seen_ = now;
}

bool NullOutput::open(const AudioFormat& fmt, std::string* error) {
	if (fmt.kind == SampleKind::Coded) {
		if (error) *error = "nothing here decodes a coded stream";
		return false;
	}
	std::lock_guard lock(mutex_);
	fmt_ = fmt;
	open_ = true;
	paused_ = finishing_ = false;
	written_ = 0;
	played_ = 0;
	seen_ = std::chrono::steady_clock::now();
	return true;
}

void NullOutput::close() {
	std::lock_guard lock(mutex_);
	open_ = false;
}

// As with the outputs that make sound: DSD has no volume, and the player has to know.
bool NullOutput::set_gain(double linear) {
	std::lock_guard lock(mutex_);
	return linear == 1.0 || !open_ || fmt_.kind != SampleKind::DSD;
}

bool NullOutput::is_open() const {
	std::lock_guard lock(mutex_);
	return open_;
}

bool NullOutput::write(const uint8_t*, size_t bytes, const std::atomic<bool>& abort) {
	// Two seconds are held, as a real output holds them; more has to wait.
	for (;;) {
		if (abort.load()) return false;
		{
			std::lock_guard lock(mutex_);
			if (!open_) return false;
			advance();
			if ((double)written_ - played_ < 2.0 * rate_of(fmt_)) {
				written_ += bytes;
				finishing_ = false;
				return true;
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
}

void NullOutput::finish() {
	std::lock_guard lock(mutex_);
	finishing_ = true;
}

bool NullOutput::finished() const {
	std::lock_guard lock(mutex_);
	advance();
	return !open_ || (finishing_ && !paused_ && played_ >= (double)written_);
}

void NullOutput::discard() {
	std::lock_guard lock(mutex_);
	advance();
	// What was queued is gone: the next audio written is the next to be "heard".
	written_ = (uint64_t)played_;
	played_ = (double)written_;
}

void NullOutput::set_paused(bool paused) {
	std::lock_guard lock(mutex_);
	advance();
	paused_ = paused;
}

double NullOutput::bytes_per_second() const { return rate_of(fmt_); }

uint64_t NullOutput::written_bytes() const {
	std::lock_guard lock(mutex_);
	return written_;
}

uint64_t NullOutput::played_bytes() const {
	std::lock_guard lock(mutex_);
	advance();
	return (uint64_t)played_;
}

OutputPath NullOutput::path() const {
	OutputPath p;
	p.way.head = fact(Phrase::NoSound);
	p.text = p.way.head.words;
	p.device = "nothing";
	return p;
}

}  // namespace arietta
