// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// SACD ISO images and DSDIFF (.dff) files, plain DSD or DST-compressed, via the vendored
// Scarletbook / DSDIFF readers (third_party/sacd) and the DST decoder (third_party/dstdec).
#include <memory>
#include <vector>

#include "engine/source.h"

class sacd_media_file_t;
class sacd_reader_t;

namespace arietta {

class DstDecoder;

class SacdSource final : public Source {
public:
	enum class Kind { Iso, Dsdiff };
	SacdSource(const TrackRef& ref, Kind kind);
	~SacdSource() override;
	const AudioFormat& format() const override { return format_; }
	std::string codec() const override;
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	size_t read(uint8_t* dst, size_t max_bytes) override;
	bool seek(double seconds) override;
	uint64_t damaged_frames() const override;
	std::string not_read() const override;

	// Number of tracks in an ISO's area (for expand_path). Returns 0 if the area is missing.
	static unsigned iso_track_count(const std::string& path, TrackRef::Area area);

private:
	bool next_frame();

	Kind kind_;
	std::unique_ptr<sacd_media_file_t> media_;
	std::unique_ptr<sacd_reader_t> reader_;
	std::unique_ptr<DstDecoder> dst_;   // created when the first DST frame arrives
	bool is_dst_ = false;               // the container declares DST-compressed audio
	bool input_done_ = false;
	bool broken_off_ = false;           // DSDIFF: it ended where the file could not be read
	AudioFormat format_;
	TrackInfo info_;
	double duration_ = 0;
	size_t frame_bytes_ = 0;           // one SACD frame (1/75 s) for all channels
	uint64_t unreadable_ = 0;          // frames the reader could not deliver (played as silence)
	uint64_t frames_read_ = 0;         // frames taken from the reader since the start or the last seek
	uint64_t frame_limit_ = 0;         // ISO: stop after this many frames (0 = no limit)
	uint64_t media_bytes_ = 0;         // ISO: size of the image as stored in the file
	bool cut_short_ = false;           // ISO: the file ends before this track does
	uint64_t missing_frames_ = 0;      // ISO: frames of this track that are not in the file
	std::vector<uint8_t> frame_;
	std::vector<uint8_t> pending_;
	size_t pending_pos_ = 0;
	size_t drop_ = 0;                  // after a seek: the part of the first frame before the time asked for
};

}  // namespace arietta
