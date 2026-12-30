// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// DSDIFF files, plain and DST-compressed, built by the tests themselves.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

#include <random>

#include "dst_test_encoder.h"
#include "engine/dst_decoder.h"
#include "engine/source.h"
#include "test_files.h"

using namespace arietta;
using test_files::Bytes;

namespace {

constexpr unsigned kFrame = 4704;   // DSD bytes per channel in 1/75 s of DSD64
constexpr uint8_t kSilence = 0x69;  // DSD silence, as a frame that cannot be played comes out

Bytes pattern(size_t n, unsigned seed) {
	std::mt19937 rng(seed);
	Bytes v(n);
	for (auto& b : v) b = (uint8_t)rng();
	return v;
}

// A DST file whose frames alternate between compressed and stored, plus the DSD they decode to.
struct DstFile {
	std::vector<Bytes> frames;
	Bytes dsd;
};
DstFile make_dst(unsigned channels, unsigned count, unsigned seed) {
	std::mt19937 rng(seed);
	dst_test::FrameParams fp;
	fp.channels = channels;
	fp.bytes_per_channel = kFrame;
	fp.filters = {{0, 0, 0, 0, 0, 0, 0, 80, 2, -1}};
	fp.probabilities = {{100, 60, 30, 12, 5, 2, 1}};
	DstFile d;
	const size_t total = (size_t)channels * kFrame;
	for (unsigned i = 0; i < count; ++i) {
		Bytes dsd(total);
		// mostly one repeated byte, different for every frame so that a mix-up of frames shows
		for (size_t k = 0; k < total; ++k) dsd[k] = rng() % 50 == 0 ? (uint8_t)rng() : (uint8_t)(0x40 + i);
		d.frames.push_back(i % 4 == 3 ? dst_test::stored_frame(dsd.data(), total) : dst_test::encode_frame(fp, dsd.data()));
		d.dsd.insert(d.dsd.end(), dsd.begin(), dsd.end());
	}
	return d;
}

}  // namespace

TEST(Dsdiff, PlainDsdKeepsALastPartShorterThanOneFrame) {
	const unsigned ch = 2;
	const Bytes dsd = pattern((size_t)kFrame * ch * 3 + 1000, 1);   // 3 frames and a bit
	auto src = open_source({test_files::write_file("odd.dff", test_files::dsdiff_plain(ch, dsd))});
	EXPECT_EQ(src->codec(), "DSDIFF (DSD)");
	EXPECT_EQ(src->format().kind, SampleKind::DSD);
	EXPECT_EQ(src->format().rate, 2822400u);
	EXPECT_EQ(src->format().channels, ch);
	EXPECT_NEAR(src->duration(), dsd.size() / (2822400.0 / 8 * ch), 1e-9);
	EXPECT_EQ(test_files::read_all(*src), dsd);
	EXPECT_EQ(src->damaged_frames(), 0u);
}

TEST(Dsdiff, PlainDsdSeeksToAFrameBoundary) {
	const unsigned ch = 2;
	const size_t frame = (size_t)kFrame * ch;
	const Bytes dsd = pattern(frame * 6 + 500, 2);
	auto src = open_source({test_files::write_file("seek.dff", test_files::dsdiff_plain(ch, dsd))});
	ASSERT_TRUE(src->seek(4.5 / 75));
	EXPECT_EQ(test_files::read_all(*src), Bytes(dsd.begin() + (long)(frame * 4), dsd.end()));
}

TEST(Dsdiff, MultichannelPlainDsd) {
	const unsigned ch = 6;
	const Bytes dsd = pattern((size_t)kFrame * ch * 2, 3);
	auto src = open_source({test_files::write_file("six.dff", test_files::dsdiff_plain(ch, dsd))});
	EXPECT_EQ(src->format().channels, 6u);
	EXPECT_EQ(test_files::read_all(*src), dsd);
}

TEST(Dsdiff, DstFileDecodesToTheOriginalDsd) {
	for (unsigned ch : {1u, 2u, 5u}) {
		const DstFile d = make_dst(ch, 30, 10 + ch);
		auto src = open_source({test_files::write_file("dst" + std::to_string(ch) + ".dff", test_files::dsdiff_dst(ch, d.frames, true))});
		EXPECT_EQ(src->codec(), "DSDIFF (DST)");
		EXPECT_EQ(src->format().channels, ch);
		EXPECT_NEAR(src->duration(), 30 / 75.0, 1e-9);
		EXPECT_EQ(test_files::read_all(*src, 5000), d.dsd) << ch << " channels";
		EXPECT_EQ(src->damaged_frames(), 0u);
	}
}

namespace {

// The checksum as DSDIFF 1.5 (3.4.3) defines it, written out as it says: the frame's bits, most
// significant first, with 32 zero bits behind them, divided by x^32 + x^31 + x^4 + 1 modulo 2.
uint32_t crc_as_defined(const Bytes& dsd) {
	std::vector<bool> bits;
	for (uint8_t b : dsd)
		for (int k = 7; k >= 0; --k) bits.push_back((b >> k) & 1);
	bits.insert(bits.end(), 32, false);
	const uint64_t g = (uint64_t{1} << 32) | (uint64_t{1} << 31) | (1u << 4) | 1u;
	uint64_t r = 0;   // 33 bits at most
	for (bool bit : bits) {
		r = r << 1 | (bit ? 1 : 0);
		if (r >> 32) r ^= g;
	}
	return (uint32_t)r;
}

std::vector<uint32_t> crcs_of(const DstFile& d, unsigned channels) {
	const size_t frame = (size_t)kFrame * channels;
	std::vector<uint32_t> out;
	for (size_t at = 0; at < d.dsd.size(); at += frame) out.push_back(crc_as_defined(Bytes(d.dsd.begin() + (long)at, d.dsd.begin() + (long)(at + frame))));
	return out;
}

}  // namespace

TEST(Dsdiff, TheChecksumOfAFrameIsTheOneTheFormatDefines) {
	EXPECT_EQ(dsd_frame_crc(nullptr, 0), 0u);
	for (unsigned seed : {1u, 2u, 3u}) {
		const Bytes data = pattern(seed * 1000 + 7, seed);
		EXPECT_EQ(dsd_frame_crc(data.data(), data.size()), crc_as_defined(data)) << seed;
	}
	// One bit up: x^39 modulo the polynomial, worked out by hand, is x^31 + x^11..x^8 + x^3..x^0.
	const Bytes one = {0x80};
	EXPECT_EQ(dsd_frame_crc(one.data(), 1), 0x80000F0Fu);
	EXPECT_EQ(crc_as_defined(one), 0x80000F0Fu);
}

// The checksum a file keeps beside each DST frame is checked against what the frame decodes to.
// A frame that decodes without a fault but to other DSD (bits changed on the way, in a stored
// frame here) is played as silence and counted, once a frame of the file has agreed with its
// checksum: before that, the checksums may be of another kind and are not held against the music.
TEST(Dsdiff, DstFramesAreCheckedAgainstTheirChecksums) {
	const unsigned ch = 2, count = 24;
	const size_t frame = (size_t)kFrame * ch;
	const DstFile d = make_dst(ch, count, 31);
	const std::vector<uint32_t> crcs = crcs_of(d, ch);
	// All agree: everything as it was.
	{
		auto src = open_source({test_files::write_file("crc.dff", test_files::dsdiff_dst(ch, d.frames, true, 2822400, &crcs))});
		EXPECT_EQ(test_files::read_all(*src, 5000), d.dsd);
		EXPECT_EQ(src->damaged_frames(), 0u);
	}
	// Frame 7 (stored) and frame 3 (stored) have a bit changed: both are silence, and counted.
	{
		std::vector<Bytes> frames = d.frames;
		frames[7].back() ^= 0x10;
		frames[3][100] ^= 0x01;
		Bytes expected = d.dsd;
		for (unsigned i : {3u, 7u}) std::fill(expected.begin() + (long)(frame * i), expected.begin() + (long)(frame * (i + 1)), kSilence);
		auto src = open_source({test_files::write_file("crc-bad.dff", test_files::dsdiff_dst(ch, frames, true, 2822400, &crcs))});
		EXPECT_TRUE(test_files::read_all(*src, 5000) == expected);
		EXPECT_EQ(src->damaged_frames(), 2u);
		// And after a seek back to the start, the same (the checksums stay believed).
		ASSERT_TRUE(src->seek(0));
		EXPECT_TRUE(test_files::read_all(*src, 5000) == expected);
	}
	// The first frame's checksum is wrong: nothing has agreed yet, so it plays as it decodes; a
	// later wrong one does not.
	{
		std::vector<uint32_t> wrong = crcs;
		wrong[0] ^= 1;
		std::vector<Bytes> frames = d.frames;
		frames[11].back() ^= 0x10;
		Bytes expected = d.dsd;
		expected[frame * 12 - 1] ^= 0x10;   // what frame 11 decodes to now ...
		std::fill(expected.begin() + (long)(frame * 11), expected.begin() + (long)(frame * 12), kSilence);   // ... and is not played
		auto src = open_source({test_files::write_file("crc-first.dff", test_files::dsdiff_dst(ch, frames, true, 2822400, &wrong))});
		EXPECT_TRUE(test_files::read_all(*src, 5000) == expected);
		EXPECT_EQ(src->damaged_frames(), 1u);
	}
	// Checksums of another kind altogether: never believed, the music plays.
	{
		std::vector<uint32_t> other = crcs;
		for (auto& c : other) c = ~c;
		auto src = open_source({test_files::write_file("crc-other.dff", test_files::dsdiff_dst(ch, d.frames, true, 2822400, &other))});
		EXPECT_EQ(test_files::read_all(*src, 5000), d.dsd);
		EXPECT_EQ(src->damaged_frames(), 0u);
	}
	// The decoder counts what agreed and what did not.
	{
		DstDecoder decoder(ch, kFrame, 2);
		for (unsigned i = 0; i < 8; ++i) decoder.push(d.frames[i], i == 5 ? crcs[i] ^ 4 : crcs[i]);
		Bytes out;
		while (decoder.pop(out)) {}
		EXPECT_EQ(decoder.checksums_agreed(), 7u);
		EXPECT_EQ(decoder.checksums_failed(), 1u);
		EXPECT_EQ(decoder.damaged_frames(), 1u);
	}
}

// After a seek close to the end, the few frames that are left must all come out. (They used to be
// dropped when fewer frames were left than the old decoder had worker threads.)
TEST(Dsdiff, DstSeekCloseToTheEndStillPlaysToTheEnd) {
	const unsigned ch = 2, count = 40;
	const size_t frame = (size_t)kFrame * ch;
	const DstFile d = make_dst(ch, count, 21);
	auto src = open_source({test_files::write_file("tail.dff", test_files::dsdiff_dst(ch, d.frames, true))});
	for (unsigned from : {36u, 20u, 1u, 38u}) {
		ASSERT_TRUE(src->seek((from + 0.5) / 75));
		EXPECT_EQ(test_files::read_all(*src), Bytes(d.dsd.begin() + (long)(frame * from), d.dsd.end())) << "from frame " << from;
	}
}

// A file cut short (a copy broken off) plays to the cut, whatever its head says was to come behind.
TEST(Dsdiff, AFileCutShortPlaysToTheCut) {
	const unsigned ch = 2, count = 40;
	const size_t frame = (size_t)kFrame * ch;
	const DstFile d = make_dst(ch, count, 23);
	const Bytes indexed = test_files::dsdiff_dst(ch, d.frames, true);
	for (const double part : {0.5, 0.9}) {
		SCOPED_TRACE(part);
		auto src = open_source({test_files::write_file("cut-dst.dff", Bytes(indexed.begin(), indexed.begin() + (long)((double)indexed.size() * part)))});
		const Bytes got = test_files::read_all(*src);
		const size_t whole = got.size() / frame;
		EXPECT_NEAR((double)whole, count * part, 4);
		EXPECT_NEAR(src->duration(), (double)whole / 75, 4.0 / 75);
		const size_t sure = (whole - 1) * frame;                          // (the frame the cut lies in may be silence)
		ASSERT_LE(sure, d.dsd.size());
		EXPECT_TRUE(std::equal(got.begin(), got.begin() + (long)sure, d.dsd.begin()));
	}
	// Plain DSD with something behind it, cut in the middle.
	const Bytes dsd = pattern(frame * count, 24);
	Bytes plain = test_files::dsdiff_plain(ch, dsd);
	const size_t size = plain.size();
	const Bytes tail = {'C', 'O', 'M', 'T', 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0};
	plain.insert(plain.end(), tail.begin(), tail.end());
	uint64_t form = 0;
	for (int i = 0; i < 8; ++i) form = form << 8 | plain[4 + (size_t)i];
	form += tail.size();
	for (int i = 0; i < 8; ++i) plain[4 + (size_t)i] = (uint8_t)(form >> (56 - 8 * i));
	plain.resize(size / 2);
	auto src = open_source({test_files::write_file("cut-plain.dff", plain)});
	const Bytes got = test_files::read_all(*src);
	EXPECT_NEAR((double)got.size(), (double)dsd.size() / 2, (double)frame);
	EXPECT_TRUE(std::equal(got.begin(), got.end(), dsd.begin()));
}

TEST(Dsdiff, DstWithoutIndexSeeksAndPlaysToTheEnd) {
	const unsigned ch = 2, count = 40;
	const size_t frame = (size_t)kFrame * ch;
	const DstFile d = make_dst(ch, count, 22);
	auto src = open_source({test_files::write_file("noindex.dff", test_files::dsdiff_dst(ch, d.frames, false))});
	ASSERT_TRUE(src->seek(30.0 / 75));
	const Bytes rest = test_files::read_all(*src);
	// Without the index the position is an estimate, but what plays is whole frames up to the last one.
	ASSERT_GT(rest.size(), 0u);
	ASSERT_EQ(rest.size() % frame, 0u);
	ASSERT_LE(rest.size(), d.dsd.size());
	EXPECT_EQ(rest, Bytes(d.dsd.end() - (long)rest.size(), d.dsd.end()));
}

TEST(Dsdiff, DamagedDstFramePlaysAsSilenceAndIsCounted) {
	const unsigned ch = 2, count = 12;
	const size_t frame = (size_t)kFrame * ch;
	DstFile d = make_dst(ch, count, 23);
	d.frames[5].assign(200, 0x80);   // "several segments" header followed by nothing useful
	std::fill(d.dsd.begin() + (long)(frame * 5), d.dsd.begin() + (long)(frame * 6), 0x69);
	auto src = open_source({test_files::write_file("damaged.dff", test_files::dsdiff_dst(ch, d.frames, true))});
	EXPECT_EQ(test_files::read_all(*src), d.dsd);
	EXPECT_EQ(src->damaged_frames(), 1u);
}

// Megabytes of what is no frame between two frames (a damaged file): the reader looks for the
// next frame's mark and plays on from there. It looked a byte at a time, with two system calls
// for each byte, which took minutes on a badly damaged file.
TEST(Dsdiff, WhatIsNoFrameIsPassedOverQuickly) {
	const unsigned ch = 2, count = 12;
	const size_t frame = (size_t)kFrame * ch;
	DstFile d = make_dst(ch, count, 24);
	// A "frame" of 8 MiB with no frame's mark in it, whose chunk is then renamed: nothing to play.
	Bytes junk(8u << 20);
	for (size_t i = 0; i < junk.size(); ++i) junk[i] = uint8_t((i * 7 + i / 251) % 256 == 'D' ? 'E' : (i * 7 + i / 251) % 256);
	std::vector<Bytes> frames(d.frames.begin(), d.frames.begin() + 6);
	frames.push_back(junk);
	frames.insert(frames.end(), d.frames.begin() + 6, d.frames.end());
	Bytes file = test_files::dsdiff_dst(ch, frames, false);
	const Bytes mark = {'D', 'S', 'T', 'F'};
	auto at = file.begin();
	for (int n = 0; n <= 6; ++n) at = std::search(n == 0 ? at : at + 1, file.end(), mark.begin(), mark.end());
	ASSERT_NE(at, file.end());
	std::copy_n("JUNK", 4, at);
	auto src = open_source({test_files::write_file("junk.dff", file)});
	const auto start = std::chrono::steady_clock::now();
	const Bytes all = test_files::read_all(*src);
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	// Every real frame, in order (where the junk stood, nothing; what the reader makes of the
	// missing frame's time is the source's matter).
	ASSERT_GE(all.size(), d.dsd.size());
	EXPECT_TRUE(std::equal(d.dsd.begin(), d.dsd.begin() + (long)(frame * 6), all.begin()));
	EXPECT_TRUE(std::equal(d.dsd.begin() + (long)(frame * 6), d.dsd.end(), all.end() - (long)(d.dsd.size() - frame * 6)));
	EXPECT_LT(seconds, 3.0);
	std::printf("8 MiB that are no frame passed over in %.2f s\n", seconds);
}

// Sizes in a file can be anything. Each of these kept the reader at work for good, asked it for
// gigabytes or overflowed its arithmetic (found by the fuzzer); now each is done at once.
// A DSDIFF file's sample rate and DST frame rate size the frames before a byte of audio is read:
// a file that says 0xFFFFFFF8 a second, or one DST frame a second, would have the player fill a
// vector of gigabytes. Only the rates of DSD (64 to 1024 times 44.1 or 48 kHz) and 75 frames a
// second are taken; a file that says otherwise is refused at once.
TEST(Dsdiff, RatesFromTheFileAreNotBelieved) {
	const Bytes dsd = pattern(9408 * 3, 9);
	EXPECT_THROW(open_source({test_files::write_file("rate-huge.dff", test_files::dsdiff_plain(2, dsd, 0xFFFFFFF8u))}), SourceError);
	EXPECT_THROW(open_source({test_files::write_file("rate-three.dff", test_files::dsdiff_plain(2, dsd, 2822400u * 3))}), SourceError);
	EXPECT_THROW(open_source({test_files::write_file("rate-low.dff", test_files::dsdiff_plain(2, dsd, 44100u * 8))}), SourceError);
	for (const uint32_t rate : {2822400u, 3072000u, 5644800u, 45158400u}) {
		auto src = open_source({test_files::write_file("rate-" + std::to_string(rate) + ".dff", test_files::dsdiff_plain(2, Bytes(rate / 8 * 2 / 75 * 2, 0x69), rate))});
		EXPECT_EQ(src->format().rate, rate);
	}
	// A DST file of one frame a second.
	const std::vector<Bytes> frames(3, Bytes(64, 0));
	Bytes slow = test_files::dsdiff_dst(2, frames, false);
	const auto frte = std::search(slow.begin(), slow.end(), std::begin("FRTE"), std::begin("FRTE") + 4);
	ASSERT_NE(frte, slow.end());
	frte[12 + 4] = 0;
	frte[12 + 5] = 1;
	EXPECT_THROW(open_source({test_files::write_file("frames-slow.dff", slow)}), SourceError);
}

TEST(Dsdiff, ChunkSizesFromTheFileAreNotBelieved) {
	const Bytes dsd = pattern(9408 * 3, 8);
	const auto chunk_of_size = [](Bytes& out, const char* id, uint64_t size, const Bytes& data) {
		test_files::put_text(out, id);
		test_files::put_be(out, size, 8);
		out.insert(out.end(), data.begin(), data.end());
	};
	const auto header = [] {
		Bytes body;
		test_files::put_text(body, "DSD ");
		test_files::put_chunk(body, "PROP", test_files::dsdiff_properties(2, 2822400, false));
		return body;
	};
	// A chunk whose size takes the reading back to its own beginning: before the audio, the file is
	// refused; behind it, the audio plays.
	{
		Bytes body = header();
		chunk_of_size(body, "JUNK", ~uint64_t{11}, {});
		test_files::put_chunk(body, "DSD ", dsd);
		EXPECT_THROW(open_source({test_files::write_file("back.dff", test_files::dsdiff_wrap(body))}), SourceError);
		Bytes behind = header();
		test_files::put_chunk(behind, "DSD ", dsd);
		chunk_of_size(behind, "JUNK", ~uint64_t{11}, {});
		auto src = open_source({test_files::write_file("back-behind.dff", test_files::dsdiff_wrap(behind))});
		EXPECT_EQ(test_files::read_all(*src), dsd);
	}
	// The same inside the properties, and inside the markers of an edited master.
	{
		Bytes prop = test_files::dsdiff_properties(2, 2822400, false);
		chunk_of_size(prop, "JUNK", ~uint64_t{11}, {});
		Bytes body;
		test_files::put_text(body, "DSD ");
		test_files::put_chunk(body, "PROP", prop);
		test_files::put_chunk(body, "DSD ", dsd);
		EXPECT_THROW(open_source({test_files::write_file("back-prop.dff", test_files::dsdiff_wrap(body))}), SourceError);
		Bytes diin;
		chunk_of_size(diin, "JUNK", ~uint64_t{11}, {});
		Bytes edited = header();
		test_files::put_chunk(edited, "DSD ", dsd);
		test_files::put_chunk(edited, "DIIN", diin);
		auto src = open_source({test_files::write_file("back-diin.dff", test_files::dsdiff_wrap(edited))});
		EXPECT_EQ(test_files::read_all(*src), dsd);
	}
	// A tag that says it is four gigabytes long: read as far as the file goes.
	{
		Bytes body = header();
		test_files::put_chunk(body, "DSD ", dsd);
		chunk_of_size(body, "ID3 ", 0xFFFFFFFFu, Bytes(20, 0));
		auto src = open_source({test_files::write_file("id3-huge.dff", test_files::dsdiff_wrap(body))});
		EXPECT_EQ(test_files::read_all(*src), dsd);
	}
	// Audio that says it is longer than the file (cut short, or nonsense): what is there, and the
	// length of what is there.
	for (const uint64_t claimed : {uint64_t{9408 * 30}, ~uint64_t{0} - 4096, uint64_t{1} << 63}) {
		Bytes body = header();
		chunk_of_size(body, "DSD ", claimed, dsd);
		auto src = open_source({test_files::write_file("dsd-claims.dff", test_files::dsdiff_wrap(body))});
		EXPECT_NEAR(src->duration(), 3 / 75.0, 1e-9) << claimed;
		EXPECT_EQ(test_files::read_all(*src), dsd) << claimed;
	}
}

TEST(Dsdiff, RejectsFilesWithoutUsableProperties) {
	// Audio before the property chunk: the reader has no sample rate or channel count for it.
	Bytes body;
	test_files::put_text(body, "DSD ");
	test_files::put_chunk(body, "DSD ", pattern(9408, 4));
	test_files::put_chunk(body, "PROP", test_files::dsdiff_properties(2, 2822400, false));
	EXPECT_THROW(open_source({test_files::write_file("noprop.dff", test_files::dsdiff_wrap(body))}), SourceError);

	// A zero sample rate.
	EXPECT_THROW(open_source({test_files::write_file("rate0.dff", test_files::dsdiff_plain(2, pattern(9408, 5), 0))}), SourceError);

	// Cut off inside the header.
	Bytes good = test_files::dsdiff_plain(2, pattern(9408 * 2, 6));
	good.resize(40);
	EXPECT_THROW(open_source({test_files::write_file("cut.dff", good)}), SourceError);
}
