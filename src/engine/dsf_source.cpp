// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dsf_source.h"

#include <cstring>
#include <filesystem>

#include "engine/dsd_util.h"
#include "engine/file_seek.h"

namespace arietta {

namespace {
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t le64(const uint8_t* p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
}  // namespace

DsfSource::DsfSource(const std::string& path) {
	f_ = std::fopen(path.c_str(), "rb");
	if (!f_) throw SourceError("cannot open " + path);
	auto fail = [&](const char* why) {
		std::fclose(f_);
		f_ = nullptr;
		throw SourceError(std::string("not a valid DSF file (") + why + "): " + path);
	};

	uint8_t h[28];
	if (std::fread(h, 1, 28, f_) != 28 || std::memcmp(h, "DSD ", 4) != 0) fail("no DSD header");
	uint64_t off = le64(h + 4);  // DSD chunk size (28)
	bool have_fmt = false;
	for (int guard = 0; guard < 16; ++guard) {
		uint8_t ch[12];
		if (!seek_to(f_, off) || std::fread(ch, 1, 12, f_) != 12) fail("truncated");
		uint64_t size = le64(ch + 4);
		if (size < 12) fail("bad chunk size");
		if (std::memcmp(ch, "fmt ", 4) == 0) {
			uint8_t fm[40];
			if (size < 52 || std::fread(fm, 1, 40, f_) != 40) fail("short fmt chunk");
			// fm: version, format id, channel type, channel count, rate, bits, sample count(8), block size, reserved
			if (le32(fm + 4) != 0) fail("compressed DSF is not supported");
			format_.kind = SampleKind::DSD;
			format_.channels = le32(fm + 12);
			{
				// The channel type names the loudspeakers; it counts only if it fits the channel count.
				using C = Channel;
				static const ChannelLayout types[8] = {{}, {C::Mono}, {C::FL, C::FR}, {C::FL, C::FR, C::FC}, {C::FL, C::FR, C::BL, C::BR},
				                                       {C::FL, C::FR, C::FC, C::LFE}, {C::FL, C::FR, C::FC, C::BL, C::BR},
				                                       {C::FL, C::FR, C::FC, C::LFE, C::BL, C::BR}};
				static const uint32_t counts[8] = {0, 1, 2, 3, 4, 4, 5, 6};
				const uint32_t type = le32(fm + 8);
				if (type >= 1 && type <= 7 && counts[type] == format_.channels) format_.layout = types[type];
			}
			format_.rate = le32(fm + 16);
			format_.bits = 1;
			uint32_t bits = le32(fm + 20);
			lsb_first_ = (bits == 1);
			if (bits != 1 && bits != 8) fail("unknown bit order");
			sample_count_ = le64(fm + 24);
			block_size_ = le32(fm + 32);
			if (format_.channels == 0 || format_.channels > 8 || block_size_ == 0 || block_size_ > (1u << 20)) fail("bad fmt values");
			have_fmt = true;
		} else if (std::memcmp(ch, "data", 4) == 0) {
			if (!have_fmt) fail("data before fmt");
			data_offset_ = off + 12;
			data_bytes_ = size - 12;
			break;
		}
		off += size;
	}
	if (data_offset_ == 0) fail("no data chunk");
	if (format_.rate == 0) fail("bad sample rate");

	total_ = (sample_count_ + 7) / 8;
	const uint64_t groups = data_bytes_ / ((uint64_t)block_size_ * format_.channels);
	total_ = std::min<uint64_t>(total_, groups * block_size_);
	group_.resize((size_t)block_size_ * format_.channels);
	info_.title = std::filesystem::path(path).stem().generic_string();
}

DsfSource::~DsfSource() {
	if (f_) std::fclose(f_);
}

double DsfSource::duration() const { return format_.rate ? (double)sample_count_ / format_.rate : 0.0; }

bool DsfSource::load_group(uint64_t group) {
	if (group == group_index_) return true;
	const uint64_t gbytes = group_.size();
	if (!seek_to(f_, data_offset_ + group * gbytes)) return false;
	if (std::fread(group_.data(), 1, gbytes, f_) != gbytes) return false;
	if (lsb_first_)
		for (auto& b : group_) b = kBitReverse[b];
	group_index_ = group;
	return true;
}

size_t DsfSource::read(uint8_t* dst, size_t max_bytes) {
	const unsigned nch = format_.channels;
	size_t out = 0;
	while (out + nch <= max_bytes && pos_ < total_) {
		const uint64_t group = pos_ / block_size_;
		if (!load_group(group)) throw SourceError("read error in DSF data");
		uint64_t i = pos_ % block_size_;
		const uint64_t in_block = std::min<uint64_t>(block_size_ - i, total_ - pos_);
		const uint64_t can = std::min<uint64_t>(in_block, (max_bytes - out) / nch);
		for (uint64_t n = 0; n < can; ++n, ++i)
			for (unsigned c = 0; c < nch; ++c) dst[out++] = group_[(size_t)c * block_size_ + i];
		pos_ += can;
	}
	return out;
}

bool DsfSource::seek(double seconds) {
	if (seconds < 0) seconds = 0;
	// To the nearest byte, as the parts of a file are counted (RangeSource): a place given in seconds
	// may lie a hair before the byte it means.
	uint64_t p = (uint64_t)std::llround(std::min(seconds * format_.rate / 8.0, (double)total_));
	if (p > total_) p = total_;
	pos_ = p;
	return true;
}

}  // namespace arietta
