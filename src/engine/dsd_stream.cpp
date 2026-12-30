// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dsd_stream.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "engine/dsd_util.h"

namespace arietta {

namespace {

void text(std::vector<uint8_t>& out, const char* four) { out.insert(out.end(), four, four + 4); }
void le(std::vector<uint8_t>& out, uint64_t v, int bytes) {
	for (int i = 0; i < bytes; ++i) out.push_back((uint8_t)(v >> (8 * i)));
}
void be(std::vector<uint8_t>& out, uint64_t v, int bytes) {
	for (int i = bytes - 1; i >= 0; --i) out.push_back((uint8_t)(v >> (8 * i)));
}
// A chunk of a DSDIFF file: its name, its size (the highest byte first), what it holds, and a
// byte more if that is an odd number of bytes.
void chunk(std::vector<uint8_t>& out, const char* four, const std::vector<uint8_t>& holds) {
	text(out, four);
	be(out, holds.size(), 8);
	out.insert(out.end(), holds.begin(), holds.end());
	if (holds.size() & 1) out.push_back(0);
}

}  // namespace

std::vector<uint8_t> dsf_stream_header(unsigned channels, uint32_t rate, uint64_t bytes) {
	// Whole blocks of a week, or what there is.
	const uint64_t blocks = bytes > 0 ? bytes / channels / DsfBlocks::kBlock : (uint64_t)rate / 8 * kDsdStreamSeconds / DsfBlocks::kBlock;
	const uint64_t audio = blocks * DsfBlocks::kBlock * channels;
	std::vector<uint8_t> h;
	text(h, "DSD ");
	le(h, 28, 8);
	le(h, 92 + audio, 8);                          // the whole "file"
	le(h, 0, 8);                                   // no tags behind the audio
	text(h, "fmt ");
	le(h, 52, 8);
	le(h, 1, 4);                                   // the version of the form
	le(h, 0, 4);                                   // plain DSD
	le(h, channels == 1 ? 1 : channels == 2 ? 2 : channels == 3 ? 3 : channels == 4 ? 4 : channels == 5 ? 6 : 7, 4);       // which loudspeakers: mono, stereo, ... 5.1
	le(h, channels, 4);
	le(h, rate, 4);
	le(h, 1, 4);                                   // the first sample in the lowest bit of each byte
	le(h, blocks * DsfBlocks::kBlock * 8, 8);      // samples of one channel
	le(h, DsfBlocks::kBlock, 4);
	le(h, 0, 4);
	text(h, "data");
	le(h, 12 + audio, 8);
	return h;
}

std::vector<uint8_t> dsdiff_stream_header(unsigned channels, uint32_t rate, uint64_t bytes) {
	const uint64_t audio = bytes > 0 ? bytes : (uint64_t)rate / 8 * kDsdStreamSeconds * channels;
	std::vector<uint8_t> body;
	text(body, "DSD ");
	std::vector<uint8_t> version;
	be(version, 0x01050000, 4);
	chunk(body, "FVER", version);
	std::vector<uint8_t> properties;
	text(properties, "SND ");
	std::vector<uint8_t> fs;
	be(fs, rate, 4);
	chunk(properties, "FS  ", fs);
	std::vector<uint8_t> chnl;
	be(chnl, channels, 2);
	static const char* const stereo[] = {"SLFT", "SRGT"};
	static const char* const five[] = {"MLFT", "MRGT", "C   ", "LS  ", "RS  "};
	static const char* const five_one[] = {"MLFT", "MRGT", "C   ", "LFE ", "LS  ", "RS  "};
	for (unsigned c = 0; c < channels; ++c) {
		if (channels == 2) text(chnl, stereo[c]);
		else if (channels == 5) text(chnl, five[c]);
		else if (channels == 6) text(chnl, five_one[c]);
		else {
			const std::string numbered = "C" + std::string(c < 10 ? "00" : c < 100 ? "0" : "") + std::to_string(c);
			text(chnl, numbered.c_str());
		}
	}
	chunk(properties, "CHNL", chnl);
	std::vector<uint8_t> cmpr;
	text(cmpr, "DSD ");
	const char* const name = "not compressed";
	cmpr.push_back((uint8_t)std::strlen(name));
	cmpr.insert(cmpr.end(), name, name + std::strlen(name));
	chunk(properties, "CMPR", cmpr);
	chunk(body, "PROP", properties);
	// The audio's chunk: its name and size here, the audio behind.
	text(body, "DSD ");
	be(body, audio, 8);
	std::vector<uint8_t> h;
	text(h, "FRM8");
	be(h, body.size() + audio, 8);
	h.insert(h.end(), body.begin(), body.end());
	return h;
}

void DsfBlocks::pack(const uint8_t* block, std::vector<uint8_t>& out) const {
	const size_t at = out.size();
	out.resize(at + kBlock * channels_);
	for (unsigned c = 0; c < channels_; ++c) {
		uint8_t* to = out.data() + at + (size_t)c * kBlock;
		const uint8_t* from = block + c;
		for (size_t i = 0; i < kBlock; ++i) to[i] = kBitReverse[from[i * channels_]];
	}
}

void DsfBlocks::put(const uint8_t* data, size_t bytes, std::vector<uint8_t>& out) {
	const size_t whole = block_bytes();
	// What was held from before is filled up first.
	if (!held_.empty()) {
		const size_t take = std::min(bytes, whole - held_.size());
		held_.insert(held_.end(), data, data + take);
		data += take;
		bytes -= take;
		if (held_.size() < whole) return;
		pack(held_.data(), out);
		held_.clear();
	}
	while (bytes >= whole) {
		pack(data, out);
		data += whole;
		bytes -= whole;
	}
	held_.assign(data, data + bytes);
}

void DsfBlocks::finish(std::vector<uint8_t>& out) {
	if (held_.empty()) return;
	held_.resize(block_bytes(), 0x69);             // DSD silence, as Arietta holds it
	pack(held_.data(), out);
	held_.clear();
}

}  // namespace arietta
