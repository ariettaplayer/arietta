// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Sony DSF (.dsf): block-planar DSD (usually 4096 bytes per channel per block), usually LSB first.
#include <cstdio>
#include <string>
#include <vector>

#include "engine/source.h"

namespace arietta {

class DsfSource final : public Source {
public:
	explicit DsfSource(const std::string& path);
	~DsfSource() override;
	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return "DSF"; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override;
	size_t read(uint8_t* dst, size_t max_bytes) override;
	bool seek(double seconds) override;

	// Parsed header facts (exposed for tests).
	uint64_t sample_count() const { return sample_count_; }
	uint32_t block_size() const { return block_size_; }
	bool lsb_first() const { return lsb_first_; }

private:
	bool load_group(uint64_t group);

	std::FILE* f_ = nullptr;
	AudioFormat format_;
	TrackInfo info_;
	uint64_t data_offset_ = 0;     // first byte of audio data
	uint64_t data_bytes_ = 0;      // size of audio data in the file
	uint64_t sample_count_ = 0;    // 1-bit samples per channel
	uint32_t block_size_ = 4096;   // bytes per channel per block
	bool lsb_first_ = true;
	std::vector<uint8_t> group_;   // one block per channel
	uint64_t group_index_ = UINT64_MAX;
	uint64_t pos_ = 0;             // bytes per channel already delivered
	uint64_t total_ = 0;           // bytes per channel in the track
};

}  // namespace arietta
