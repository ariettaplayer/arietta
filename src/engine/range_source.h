// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A part of a file as a track of its own (the tracks of a cue sheet). Its ends fall on whole
// samples, so the parts of a file played one after the other are the file, sample for sample.
#include <memory>

#include "engine/source.h"

namespace arietta {

class RangeSource final : public Source {
public:
	// `to` = 0: to the end of the file. Throws SourceError if the start cannot be reached.
	RangeSource(std::unique_ptr<Source> inner, double from, double to, const TrackInfo* info = nullptr);
	const AudioFormat& format() const override { return inner_->format(); }
	std::string codec() const override { return inner_->codec(); }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	bool length_known() const override { return duration_ > 0 && (bounded_ || inner_->length_known()); }
	size_t read(uint8_t* dst, size_t max_bytes) override;
	bool seek(double seconds) override;
	uint64_t damaged_frames() const override { return inner_->damaged_frames(); }
	std::string not_read() const override { return inner_->not_read(); }
	bool converted_from_dsd() const override { return inner_->converted_from_dsd(); }
	bool lossy() const override { return inner_->lossy(); }
	CodedStream coded_stream() const override { return inner_->coded_stream(); }
	bool again() const override { return inner_->again(); }
	bool go_on(double& from) override;

private:
	uint64_t bytes_at(double seconds) const;

	std::unique_ptr<Source> inner_;
	TrackInfo info_;
	double from_ = 0, duration_ = 0;
	bool bounded_ = false;
	uint64_t length_ = 0, left_ = 0;   // in bytes, if bounded
	double to_ = 0;                    // the end, in the file's seconds, if bounded
};

}  // namespace arietta
