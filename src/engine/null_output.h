// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An output that plays into nothing, at the speed of a real one: for showing and testing a program
// that plays, where no sound must be made. It takes every format and reports the audio as played
// as time passes.
#include <chrono>
#include <mutex>

#include "engine/output.h"

namespace arietta {

class NullOutput final : public Output {
public:
	bool open(const AudioFormat& fmt, std::string* error) override;
	void close() override;
	bool is_open() const override;
	const AudioFormat& format() const override { return fmt_; }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override;
	void finish() override;
	bool finished() const override;
	void discard() override;
	void set_paused(bool paused) override;
	double bytes_per_second() const override;
	uint64_t written_bytes() const override;
	uint64_t played_bytes() const override;
	bool failed() const override { return false; }
	std::string last_error() const override { return {}; }
	bool set_gain(double linear) override;
	OutputPath path() const override;

private:
	void advance() const;              // counts what "played" since the last look; call with the mutex held

	AudioFormat fmt_;
	mutable std::mutex mutex_;
	bool open_ = false, paused_ = false, finishing_ = false;
	uint64_t written_ = 0;
	mutable double played_ = 0;        // in bytes, with the part of a byte that time has reached
	mutable std::chrono::steady_clock::time_point seen_;
};

}  // namespace arietta
