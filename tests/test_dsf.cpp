// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// DsfSource against a synthetic DSF file whose bytes we control.
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "engine/dsd_util.h"
#include "engine/dsf_source.h"

using namespace arietta;

namespace {

void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> (8 * i))); }
void put64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; ++i) v.push_back((uint8_t)(x >> (8 * i))); }

// Two channels, block size 8, 3 blocks per channel, last block half used. LSB-first (bits = 1).
// Left byte k = k, right byte k = 0x80 + k (in file bit order).
std::string make_dsf(uint64_t samples_per_channel) {
	const uint32_t bs = 8, blocks = 3, ch = 2;
	std::vector<uint8_t> data;
	for (uint32_t b = 0; b < blocks; ++b)
		for (uint32_t c = 0; c < ch; ++c)
			for (uint32_t i = 0; i < bs; ++i) data.push_back((uint8_t)((c ? 0x80 : 0) + b * bs + i));
	std::vector<uint8_t> f;
	f.insert(f.end(), {'D', 'S', 'D', ' '}); put64(f, 28); put64(f, 0); put64(f, 0);
	f.insert(f.end(), {'f', 'm', 't', ' '}); put64(f, 52);
	put32(f, 1); put32(f, 0); put32(f, 2); put32(f, ch); put32(f, 2822400); put32(f, 1);
	put64(f, samples_per_channel); put32(f, bs); put32(f, 0);
	f.insert(f.end(), {'d', 'a', 't', 'a'}); put64(f, 12 + data.size());
	f.insert(f.end(), data.begin(), data.end());
	auto path = (std::filesystem::temp_directory_path() / "arietta-test.dsf").generic_string();
	std::FILE* fp = std::fopen(path.c_str(), "wb");
	std::fwrite(f.data(), 1, f.size(), fp);
	std::fclose(fp);
	return path;
}

}  // namespace

TEST(Dsf, ParsesHeader) {
	DsfSource s(make_dsf(20 * 8));
	EXPECT_EQ(s.format().kind, SampleKind::DSD);
	EXPECT_EQ(s.format().rate, 2822400u);
	EXPECT_EQ(s.format().channels, 2u);
	EXPECT_EQ(s.block_size(), 8u);
	EXPECT_TRUE(s.lsb_first());
}

TEST(Dsf, ReadsInterleavedMsbFirstAndStopsAtSampleCount) {
	DsfSource s(make_dsf(20 * 8));  // 20 bytes per channel: 2.5 blocks
	std::vector<uint8_t> out(1000);
	size_t n = s.read(out.data(), out.size());
	ASSERT_EQ(n, 40u);
	for (int k = 0; k < 20; ++k) {
		EXPECT_EQ(out[2 * k], kBitReverse[k]) << k;
		EXPECT_EQ(out[2 * k + 1], kBitReverse[0x80 + k]) << k;
	}
	EXPECT_EQ(s.read(out.data(), out.size()), 0u);
}

TEST(Dsf, SmallReadsAndSeek) {
	DsfSource s(make_dsf(24 * 8));
	std::vector<uint8_t> out(6);
	ASSERT_EQ(s.read(out.data(), 5), 4u);  // rounded down to whole frames (2 channels)
	EXPECT_EQ(out[2], kBitReverse[1]);
	// Seek to byte 13 per channel: 13 * 8 samples / 2822400 Hz
	ASSERT_TRUE(s.seek(13.0 * 8 / 2822400 + 1e-9));
	ASSERT_EQ(s.read(out.data(), 2), 2u);
	EXPECT_EQ(out[0], kBitReverse[13]);
	EXPECT_EQ(out[1], kBitReverse[0x80 + 13]);
}

TEST(Dsf, RejectsGarbage) {
	auto path = (std::filesystem::temp_directory_path() / "arietta-bad.dsf").generic_string();
	std::FILE* fp = std::fopen(path.c_str(), "wb");
	std::fputs("not a dsf file at all", fp);
	std::fclose(fp);
	EXPECT_THROW(DsfSource{path}, SourceError);
}

// A DSF file of more than 2 GiB (DSD64 stereo passes it at 50 minutes, DSD256 at 12.7): read at
// its end and after a jump there. std::fseek takes a long, which is 32 bits on 64-bit Windows,
// and the reader cast its offsets to one: there it failed past 2 GiB and, past 4 GiB, read from
// the wrong place (B4 of the audit of 2026-12-11; passes on Linux, failed under Wine). The file is
// sparse: its header, then nothing written but the last block of each channel.
TEST(Dsf, AFileOfMoreThanTwoGibibytes) {
	const uint32_t bs = 4096, ch = 2;
	const uint64_t per_channel = 1342177280;           // 1.25 GiB a channel, 2.5 GiB of DSD
	const uint64_t blocks = per_channel / bs;
	const uint64_t data = blocks * bs * ch;
	std::vector<uint8_t> f;
	f.insert(f.end(), {'D', 'S', 'D', ' '}); put64(f, 28); put64(f, 92 + data); put64(f, 0);
	f.insert(f.end(), {'f', 'm', 't', ' '}); put64(f, 52);
	put32(f, 1); put32(f, 0); put32(f, 2); put32(f, ch); put32(f, 2822400); put32(f, 1);
	put64(f, per_channel * 8); put32(f, bs); put32(f, 0);
	f.insert(f.end(), {'d', 'a', 't', 'a'}); put64(f, 12 + data);
	const auto path = std::filesystem::temp_directory_path() / "arietta-large.dsf";
	{
		std::FILE* fp = std::fopen(path.generic_string().c_str(), "wb");
		ASSERT_TRUE(fp);
		std::fwrite(f.data(), 1, f.size(), fp);
		std::fclose(fp);
	}
	std::error_code fault;
	std::filesystem::resize_file(path, 92 + data, fault);
	if (fault) GTEST_SKIP() << "no file of 2.5 GiB can be made here: " << fault.message();
	struct Gone {
		std::filesystem::path p;
		~Gone() { std::error_code e; std::filesystem::remove(p, e); }
	} gone{path};
	{
		// The last block of each channel, written where it lies (the stream counts in 64 bits everywhere).
		std::fstream out(path, std::ios::in | std::ios::out | std::ios::binary);
		ASSERT_TRUE(out);
		for (uint32_t c = 0; c < ch; ++c) {
			out.seekp((std::streamoff)(92 + (blocks - 1) * bs * ch + (uint64_t)c * bs));
			const std::vector<char> block(bs, (char)(c == 0 ? 0x01 : 0x02));
			out.write(block.data(), (std::streamsize)block.size());
		}
		ASSERT_TRUE(out);
	}
	DsfSource s(path.generic_string());
	EXPECT_NEAR(s.duration(), per_channel * 8.0 / 2822400, 1e-6);
	// A jump into the last block, and a read to the end.
	ASSERT_TRUE(s.seek(s.duration() - 0.005));
	std::vector<uint8_t> out(4096);
	const size_t n = s.read(out.data(), out.size());
	ASSERT_GT(n, 0u);
	size_t wrong = 0;
	for (size_t i = 0; i + 1 < n; i += 2) wrong += out[i] != kBitReverse[0x01] || out[i + 1] != kBitReverse[0x02];
	EXPECT_EQ(wrong, 0u) << "of " << n / 2 << " frames read at the end";
}
