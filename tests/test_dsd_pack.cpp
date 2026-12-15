// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>

#include <vector>

#include "engine/dsd_util.h"

using arietta::DopPacker;
using arietta::DsdPacker;
using arietta::dsd_layout_differs;
using arietta::kBitReverse;

TEST(BitReverse, Table) {
	EXPECT_EQ(kBitReverse[0x01], 0x80);
	EXPECT_EQ(kBitReverse[0x69], 0x96);
	EXPECT_EQ(kBitReverse[0xF0], 0x0F);
	for (int i = 0; i < 256; ++i) EXPECT_EQ(kBitReverse[kBitReverse[i]], i);
}

// Canonical stereo stream: L0 R0 L1 R1 L2 R2 L3 R3 ...
static std::vector<uint8_t> canonical(size_t steps) {
	std::vector<uint8_t> v;
	for (size_t i = 0; i < steps; ++i) {
		v.push_back((uint8_t)(0x10 + i));  // left
		v.push_back((uint8_t)(0xA0 + i));  // right
	}
	return v;
}

// Which of a device's ways of taking DSD pack it differently: a native DSD stream linked anew to a
// device of another way is given up (pw_output.cpp), since what waits in it was packed for the
// first and is noise in the second (lead 8 of the outputs' second pass of the audit of
// 2026-12-11). The change itself needs two DSD devices, which the private sound system has not.
TEST(DsdPacker, WhichLayoutsDiffer) {
	EXPECT_FALSE(dsd_layout_differs(4, false, 4, false));
	EXPECT_FALSE(dsd_layout_differs(0, false, 1, false));    // 0 is read as 1
	EXPECT_TRUE(dsd_layout_differs(4, false, -4, false));    // DSD_U32_BE and DSD_U32_LE
	EXPECT_TRUE(dsd_layout_differs(4, false, 4, true));      // the other order of the bits
	EXPECT_TRUE(dsd_layout_differs(1, false, 4, false));     // DSD_U8 and DSD_U32_BE
	EXPECT_TRUE(dsd_layout_differs(2, true, 4, true));
}

TEST(DsdPacker, U8IsIdentity) {
	DsdPacker p;
	p.configure(2, 1, false);
	auto in = canonical(4);
	std::vector<uint8_t> out(in.size());
	p.pack(in.data(), out.data(), in.size());
	EXPECT_EQ(out, in);
}

TEST(DsdPacker, U32BigEndian) {  // ALSA DSD_U32_BE: 4 bytes of L (earliest first), then 4 bytes of R
	DsdPacker p;
	p.configure(2, 4, false);
	EXPECT_EQ(p.stride(), 8u);
	auto in = canonical(8);
	std::vector<uint8_t> out(in.size());
	p.pack(in.data(), out.data(), in.size());
	const std::vector<uint8_t> want = {0x10, 0x11, 0x12, 0x13, 0xA0, 0xA1, 0xA2, 0xA3,
	                                   0x14, 0x15, 0x16, 0x17, 0xA4, 0xA5, 0xA6, 0xA7};
	EXPECT_EQ(out, want);
}

TEST(DsdPacker, U32LittleEndianAndLsb) {  // DSD_U32_LE (negative interleave) with LSB-first bits
	DsdPacker p;
	p.configure(2, -4, true);
	auto in = canonical(4);
	std::vector<uint8_t> out(in.size());
	p.pack(in.data(), out.data(), in.size());
	const std::vector<uint8_t> want = {kBitReverse[0x13], kBitReverse[0x12], kBitReverse[0x11], kBitReverse[0x10],
	                                   kBitReverse[0xA3], kBitReverse[0xA2], kBitReverse[0xA1], kBitReverse[0xA0]};
	EXPECT_EQ(out, want);
}

// DoP: per channel, two DSD bytes (the older one first) under a marker that alternates per sample.
TEST(DopPacker, LayoutAndMarkers) {
	DopPacker p(2);
	auto in = canonical(6);   // L: 0x10..0x15, R: 0xA0..0xA5
	std::vector<uint8_t> out(in.size() * 2, 0xEE);
	p.pack(in.data(), out.data(), in.size());
	const std::vector<uint8_t> want = {
		0x00, 0x11, 0x10, 0x05, 0x00, 0xA1, 0xA0, 0x05,   // first sample: L, R
		0x00, 0x13, 0x12, 0xFA, 0x00, 0xA3, 0xA2, 0xFA,
		0x00, 0x15, 0x14, 0x05, 0x00, 0xA5, 0xA4, 0x05,
	};
	EXPECT_EQ(out, want);
	// As 32-bit samples the marker is the top byte, then the older DSD byte, then the newer one.
	EXPECT_EQ((uint32_t)out[0] | (uint32_t)out[1] << 8 | (uint32_t)out[2] << 16 | (uint32_t)out[3] << 24, 0x05101100u);
}

TEST(DopPacker, MarkerRunsOnAcrossCallsAndResets) {
	DopPacker p(1);
	const uint8_t in[2] = {0x69, 0x69};
	uint8_t out[4];
	std::vector<uint8_t> markers;
	for (int i = 0; i < 5; ++i) {
		p.pack(in, out, 2);
		markers.push_back(out[3]);
	}
	EXPECT_EQ(markers, (std::vector<uint8_t>{0x05, 0xFA, 0x05, 0xFA, 0x05}));
	p.reset();
	p.pack(in, out, 2);
	EXPECT_EQ(out[3], 0x05);
}
