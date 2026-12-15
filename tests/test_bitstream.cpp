// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Coded audio for a receiver (bitstream.h): the frames are read rightly, the bursts are what the
// standard says and what FFmpeg's own reader of bursts takes apart again, a track comes as its
// stream with nothing changed, and what a receiver says it decodes is understood.
#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
}

#include "dolby_test_frames.h"
#include "engine/bitstream.h"
#include "engine/bitstream_source.h"
#include "engine/device_caps.h"
#include "engine/source.h"
#include "test_files.h"

using namespace arietta;
using dolby_test::Bytes;

namespace {

// A frame of Dolby Digital Plus that is nothing but its head: for trying how frames are gathered.
// `kind`: 0 a stream of its own, 1 more channels for the one before. `fill` marks the frame.
Bytes plus_frame(unsigned kind, unsigned substream, unsigned blocks, size_t bytes, uint8_t fill) {
	Bytes f(bytes, fill);
	const unsigned size_code = (unsigned)(bytes / 2 - 1);
	const unsigned block_code = blocks == 1 ? 0 : blocks == 2 ? 1 : blocks == 3 ? 2 : 3;
	f[0] = 0x0B;
	f[1] = 0x77;
	f[2] = (uint8_t)(kind << 6 | substream << 3 | size_code >> 8);
	f[3] = (uint8_t)size_code;
	f[4] = (uint8_t)(0 << 6 | block_code << 4 | 7 << 1 | 1);       // 48 kHz, the blocks, five channels and one for bass
	f[5] = (uint8_t)(16 << 3);                                      // bsid 16: Dolby Digital Plus
	return f;
}

// The frames that lie in one burst of Dolby Digital Plus (its length is said in bytes).
Bytes payload(const Bytes& stream, size_t burst) {
	const uint8_t* b = stream.data() + burst * 24576;
	const size_t length = (size_t)b[6] | (size_t)b[7] << 8;
	Bytes out(length);
	for (size_t i = 0; i < length; ++i) out[i] = b[8 + (i ^ 1)];
	return out;
}

Bytes operator+(Bytes a, const Bytes& b) {
	a.insert(a.end(), b.begin(), b.end());
	return a;
}

// What FFmpeg's reader of IEC 61937 makes of a stream of bursts: the frames in them.
struct Memory {
	const Bytes* data;
	size_t at = 0;
};
int read_memory(void* opaque, uint8_t* to, int size) {
	auto* m = static_cast<Memory*>(opaque);
	const size_t n = std::min<size_t>((size_t)size, m->data->size() - m->at);
	if (n == 0) return AVERROR_EOF;
	std::memcpy(to, m->data->data() + m->at, n);
	m->at += n;
	return (int)n;
}
bool read_back(const Bytes& stream, std::vector<Bytes>& frames, AVCodecID& codec) {
	const AVInputFormat* format = av_find_input_format("spdif");
	if (!format) return false;
	Memory memory{&stream};
	auto* buffer = static_cast<uint8_t*>(av_malloc(32768));
	AVIOContext* io = avio_alloc_context(buffer, 32768, 0, &memory, read_memory, nullptr, nullptr);
	AVFormatContext* ctx = avformat_alloc_context();
	ctx->pb = io;
	bool ok = avformat_open_input(&ctx, nullptr, format, nullptr) == 0;
	if (ok) {
		AVPacket* packet = av_packet_alloc();
		while (av_read_frame(ctx, packet) == 0) {
			codec = ctx->streams[packet->stream_index]->codecpar->codec_id;
			frames.emplace_back(packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
		av_packet_free(&packet);
		avformat_close_input(&ctx);
	}
	av_freep(&io->buffer);
	avio_context_free(&io);
	return ok;
}

// What FFmpeg's muxer of such streams (libavformat's "spdif", which players that hand streams
// to receivers use) makes of the same packets: what ours must make too.
Bytes ffmpeg_bursts(AVCodecID id, const std::vector<Bytes>& packets, int dtshd_rate = 0) {
	AVFormatContext* ctx = nullptr;
	if (avformat_alloc_output_context2(&ctx, nullptr, "spdif", nullptr) < 0 || !ctx) return {};
	AVStream* st = avformat_new_stream(ctx, nullptr);
	st->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
	st->codecpar->codec_id = id;
	st->codecpar->sample_rate = 48000;
	av_channel_layout_default(&st->codecpar->ch_layout, 2);
	Bytes out;
	const int size = 1 << 16;
	auto* buffer = static_cast<uint8_t*>(av_malloc(size));
	ctx->pb = avio_alloc_context(buffer, size, 1, &out, nullptr, [](void* to, const uint8_t* data, int n) -> int {
		static_cast<Bytes*>(to)->insert(static_cast<Bytes*>(to)->end(), data, data + n);
		return n;
	}, nullptr);
	AVDictionary* options = nullptr;
	if (dtshd_rate) av_dict_set_int(&options, "dtshd_rate", dtshd_rate, 0);
	if (avformat_write_header(ctx, &options) >= 0) {
		AVPacket* p = av_packet_alloc();
		for (const Bytes& b : packets) {
			av_new_packet(p, (int)b.size());
			std::memcpy(p->data, b.data(), b.size());
			av_write_frame(ctx, p);
			av_packet_unref(p);
		}
		av_packet_free(&p);
		av_write_trailer(ctx);
	}
	av_dict_free(&options);
	avio_flush(ctx->pb);
	av_freep(&ctx->pb->buffer);
	avio_context_free(&ctx->pb);
	avformat_free_context(ctx);
	return out;
}

Bytes turned(const Bytes& in) {
	Bytes out = in;
	for (size_t i = 0; i + 1 < out.size(); i += 2) std::swap(out[i], out[i + 1]);
	return out;
}

// Packs a stream given in pieces of `piece` bytes, however they cut its frames.
Bytes packed(Coding coding, const Bytes& stream, size_t piece, uint64_t* passed_over = nullptr) {
	BurstPacker packer(coding);
	Bytes out;
	for (size_t at = 0; at < stream.size(); at += piece) packer.put(stream.data() + at, std::min(piece, stream.size() - at), out);
	packer.finish(out);
	if (passed_over) *passed_over = packer.passed_over();
	return out;
}

// The units of TrueHD out of its bursts: each burst's head, the frame's three codes in their
// places, and between them the units, with zeros where time passed without one.
std::vector<Bytes> units_in_bursts(const Bytes& bursts, std::string* fault) {
	static const uint8_t start[4] = {0x07, 0x9E, 0x00, 0x03}, middle[4] = {0xC3, 0xC1, 0x42, 0x49}, end[4] = {0xC3, 0xC2, 0xC0, 0xC4};
	Bytes between;
	for (size_t b = 0; b + 61440 <= bursts.size(); b += 61440) {
		const uint8_t* p = bursts.data() + b;
		const auto word = [&](size_t i) { return (unsigned)(p[2 * i] | p[2 * i + 1] << 8); };
		if (word(0) != 0xF872 || word(1) != 0x4E1F || word(2) != 0x16 || word(3) != 61424) {
			*fault = "the head of burst " + std::to_string(b / 61440);
			return {};
		}
		Bytes frame(61424);
		for (size_t i = 0; i < frame.size(); ++i) frame[i] = p[8 + (i ^ 1)];
		if (!std::equal(start, start + 4, frame.begin()) || !std::equal(middle, middle + 4, frame.begin() + 30708) || !std::equal(end, end + 4, frame.begin() + 61408)) {
			*fault = "the codes of frame " + std::to_string(b / 61440);
			return {};
		}
		between.insert(between.end(), frame.begin() + 20, frame.begin() + 30708);
		between.insert(between.end(), frame.begin() + 30720, frame.begin() + 61408);
	}
	std::vector<Bytes> units;
	for (size_t at = 0; at + 2 <= between.size();) {
		if (between[at] == 0 && between[at + 1] == 0) {
			at += 2;
			continue;
		}
		const size_t bytes = (size_t)((between[at] & 0x0F) << 8 | between[at + 1]) * 2;
		if (bytes < 4 || at + bytes > between.size()) break;
		units.emplace_back(between.begin() + (std::ptrdiff_t)at, between.begin() + (std::ptrdiff_t)(at + bytes));
		at += bytes;
	}
	return units;
}

}  // namespace

TEST(Bitstream, TheHeadOfAFrameSaysWhatItIs) {
	DOLBY_TEST_NEEDS("ac3", "eac3");
	for (const bool plus : {false, true}) {
		const std::vector<Bytes> frames = dolby_test::frames(plus, 0.2);
		ASSERT_GE(frames.size(), 6u);
		for (const Bytes& f : frames) {
			const DolbyFrame head = dolby_frame(f.data(), f.size());
			ASSERT_TRUE(head.valid);
			EXPECT_EQ(head.plus, plus);
			EXPECT_EQ(head.bytes, f.size());
			EXPECT_EQ(head.rate, 48000u);
			EXPECT_EQ(head.blocks, 6u);
			EXPECT_TRUE(head.independent);
			EXPECT_EQ(head.substream, 0u);
		}
	}
	// The other rates of Dolby Digital have frame sizes of their own.
	for (const int rate : {44100, 32000}) {
		const std::vector<Bytes> frames = dolby_test::frames(false, 0.2, 2, rate);
		for (const Bytes& f : frames) {
			const DolbyFrame head = dolby_frame(f.data(), f.size());
			ASSERT_TRUE(head.valid);
			EXPECT_EQ(head.bytes, f.size()) << rate;
			EXPECT_EQ(head.rate, (uint32_t)rate);
		}
	}
	// What is no frame.
	const uint8_t nothing[8] = {0x0B, 0x78, 0, 0, 0, 0, 0, 0};
	EXPECT_FALSE(dolby_frame(nothing, sizeof nothing).valid);
	const uint8_t short_one[4] = {0x0B, 0x77, 0, 0};
	EXPECT_FALSE(dolby_frame(short_one, sizeof short_one).valid);
}

TEST(Bitstream, TheCarrierOfAStream) {
	AudioFormat f = coded_format(Coding::Eac3, 48000, 6, true);
	EXPECT_EQ(f.kind, SampleKind::Coded);
	EXPECT_EQ(f.rate, 192000u);                                   // four times the stream's rate
	EXPECT_EQ(f.channels, 2u);
	EXPECT_EQ(f.frame_bytes(), 4u);
	EXPECT_EQ(f.describe(), "Dolby Digital Plus · 48 kHz · 6 ch, with Atmos");
	f = coded_format(Coding::Ac3, 44100, 2, false);
	EXPECT_EQ(f.rate, 44100u);
	EXPECT_EQ(f.describe(), "Dolby Digital · 44.1 kHz · 2 ch");
	// What no digital output can carry is no format: such a stream is decoded.
	EXPECT_EQ(coded_format(Coding::Eac3, 32000, 6, false).channels, 0u);
	// DTS: its core at the core's rate (a stream of 96 kHz has its core at 48), two channels.
	f = coded_format(Coding::Dts, 96000, 6, false);
	EXPECT_EQ(f.rate, 48000u);
	EXPECT_EQ(f.channels, 2u);
	EXPECT_EQ(coded_format(Coding::Dts, 44100, 6, false).rate, 44100u);
	EXPECT_EQ(coded_format(Coding::Dts, 32000, 2, false).rate, 32000u);
	EXPECT_EQ(coded_format(Coding::Dts, 22050, 2, false).channels, 0u);
	// DTS-HD and TrueHD: eight channels at four times the core's (or the 48 and 44.1 kHz) rate.
	f = coded_format(Coding::DtsHd, 96000, 8, true);
	EXPECT_EQ(f.rate, 192000u);
	EXPECT_EQ(f.channels, 8u);
	EXPECT_EQ(f.frame_bytes(), 16u);
	EXPECT_EQ(f.describe(), "DTS-HD · 96 kHz · 8 ch, with DTS:X");
	EXPECT_EQ(coded_format(Coding::DtsHd, 44100, 6, false).rate, 176400u);
	EXPECT_EQ(coded_format(Coding::DtsHd, 32000, 6, false).channels, 0u);
	for (const uint32_t rate : {48000u, 96000u, 192000u}) EXPECT_EQ(coded_format(Coding::TrueHd, rate, 8, true).rate, 192000u);
	for (const uint32_t rate : {44100u, 88200u, 176400u}) EXPECT_EQ(coded_format(Coding::TrueHd, rate, 8, true).rate, 176400u);
	EXPECT_EQ(coded_format(Coding::TrueHd, 48000, 8, true).channels, 8u);
	EXPECT_EQ(coded_format(Coding::TrueHd, 32000, 8, true).channels, 0u);
	// Two streams are one stream for the output when coding and rates are the same.
	EXPECT_TRUE(coded_format(Coding::Eac3, 48000, 6, true).same_stream_format(coded_format(Coding::Eac3, 48000, 2, false)));
	EXPECT_FALSE(coded_format(Coding::Eac3, 48000, 6, true).same_stream_format(coded_format(Coding::Ac3, 48000, 6, false)));
}

// The heads of DTS frames, of what DTS-HD adds to them, and of TrueHD's units, as FFmpeg's
// encoders make them and as the standards have them.
TEST(Bitstream, TheHeadsOfDtsAndTrueHd) {
	const std::vector<Bytes> dts = dolby_test::dts_frames(0.2, 3);
	ASSERT_FALSE(dts.empty());
	for (const Bytes& f : dts) {
		const DtsFrame head = dts_frame(f.data(), f.size());
		ASSERT_TRUE(head.valid);
		EXPECT_FALSE(head.swapped);
		EXPECT_EQ(head.bytes, f.size());
		EXPECT_EQ(head.rate, 48000u);
		EXPECT_EQ(head.samples, 512u);
	}
	const Bytes other_way = turned(dts[0]);
	const DtsFrame head = dts_frame(other_way.data(), other_way.size());
	EXPECT_TRUE(head.valid);
	EXPECT_TRUE(head.swapped);
	EXPECT_EQ(head.bytes, dts[0].size());
	EXPECT_FALSE(dts_frame(dts[0].data(), 9).valid);
	EXPECT_EQ(dts_substream_bytes(dts[0].data(), dts[0].size()), 0u);
	for (const bool wide : {false, true}) {
		const Bytes extra = dolby_test::dts_substream(1234, 5, wide);
		EXPECT_EQ(dts_substream_bytes(extra.data(), extra.size()), 1234u) << wide;
	}
	EXPECT_EQ(dts_core_rate(96000), 48000u);
	EXPECT_EQ(dts_core_rate(88200), 44100u);
	EXPECT_EQ(dts_core_rate(22050), 0u);

	for (const int rate : {48000, 96000, 44100}) {
		const std::vector<Bytes> units = dolby_test::truehd_units(0.2, 4, rate);
		ASSERT_FALSE(units.empty());
		const TrueHdUnit first = truehd_unit(units[0].data(), units[0].size());
		ASSERT_TRUE(first.valid);
		EXPECT_TRUE(first.major_sync);
		EXPECT_EQ(first.rate, (uint32_t)rate);
		EXPECT_EQ(first.samples, rate == 96000 ? 80u : 40u);
		for (size_t i = 0; i < units.size(); ++i) {
			const TrueHdUnit u = truehd_unit(units[i].data(), units[i].size());
			EXPECT_TRUE(u.valid);
			EXPECT_EQ(u.bytes, units[i].size());
		}
		// Cut short: no unit, but how long it says it is.
		const TrueHdUnit cut = truehd_unit(units[0].data(), units[0].size() - 1);
		EXPECT_FALSE(cut.valid);
		EXPECT_EQ(cut.bytes, units[0].size());
	}
}

// DTS goes as FFmpeg's muxer lays it, whether the frames come one by one or in pieces that cut
// them, and in words of either byte order.
TEST(Bitstream, DtsAsFfmpegLaysIt) {
	for (const int rate : {48000, 44100}) {
		const std::vector<Bytes> frames = dolby_test::dts_frames(1.0, 7, rate);
		const Bytes expected = ffmpeg_bursts(AV_CODEC_ID_DTS, frames);
		ASSERT_EQ(expected.size(), frames.size() * 2048);              // 512 samples, two words each
		BurstPacker packer(Coding::Dts);
		Bytes out;
		for (const Bytes& f : frames) packer.put(f.data(), f.size(), out);
		packer.finish(out);
		EXPECT_EQ(out, expected) << rate;
		EXPECT_EQ(packer.audio_rate(), (uint32_t)rate);
		EXPECT_EQ(out[4], 0x0B);                                       // the kind: 512 samples
		const Bytes all = dolby_test::joined(frames);
		for (const size_t piece : {(size_t)777, (size_t)4096, (size_t)1}) {
			uint64_t lost = 0;
			EXPECT_EQ(packed(Coding::Dts, all, piece, &lost), expected) << piece;
			EXPECT_EQ(lost, 0u);
			EXPECT_EQ(packed(Coding::Dts, turned(all), piece, &lost), expected) << "the other byte order, " << piece;
			EXPECT_EQ(lost, 0u);
		}
	}
}

// A unit that never ends is given up, not gathered to the end of the file: one frame of the first
// stream of Dolby Digital Plus and nothing after it but frames of more channels; one DTS core and
// nothing after it but substreams. Until 2026-12-11 every byte of the rest was gathered before
// it was found too big for a burst (a film's worth, gigabytes), and nothing came out meanwhile
// (outputs' second pass of the audit of 2026-12-11).
TEST(Bitstream, AUnitThatNeverEndsIsGivenUp) {
	{
		BurstPacker packer(Coding::Eac3);
		Bytes out;
		const Bytes first = plus_frame(0, 0, 6, 400, 0x61), more = plus_frame(1, 0, 6, 1000, 0x62);
		packer.put(first.data(), first.size(), out);
		for (int i = 0; i < 10000; ++i) packer.put(more.data(), more.size(), out);
		EXPECT_GT(packer.passed_over(), 0u);
		EXPECT_LE(packer.held(), 24576u);
		EXPECT_TRUE(out.empty());
	}
	{
		const std::vector<Bytes> cores = dolby_test::dts_frames(0.1, 9);
		ASSERT_FALSE(cores.empty());
		BurstPacker packer(Coding::DtsHd);
		Bytes out;
		packer.put(cores[0].data(), cores[0].size(), out);
		const Bytes extra = dolby_test::dts_substream(4000, 3);
		for (int i = 0; i < 2000; ++i) packer.put(extra.data(), extra.size(), out);
		EXPECT_GT(packer.passed_over(), 0u);
		EXPECT_LE(packer.held(), (size_t(1) << 20) + 4000);
	}
}

// DTS-HD: the core with its substream behind DTS-HD's head, in eight channels at 192 kHz; and
// the core alone, for a receiver that takes DTS and not DTS-HD. Both as FFmpeg's muxer lays them.
TEST(Bitstream, DtsHdAsFfmpegLaysIt) {
	const std::vector<Bytes> cores = dolby_test::dts_frames(1.0, 8);
	std::vector<Bytes> frames;
	for (size_t i = 0; i < cores.size(); ++i) {
		Bytes f = cores[i];
		const Bytes extra = dolby_test::dts_substream(3000 + i * 6, (unsigned)i, i % 2 == 1);
		f.insert(f.end(), extra.begin(), extra.end());
		frames.push_back(f);
	}
	const Bytes hd = ffmpeg_bursts(AV_CODEC_ID_DTS, frames, 768000);
	ASSERT_EQ(hd.size(), frames.size() * 32768);                      // 2048 frames of eight words each
	BurstPacker packer(Coding::DtsHd);
	Bytes out;
	for (const Bytes& f : frames) packer.put(f.data(), f.size(), out);
	packer.finish(out);
	EXPECT_EQ(out, hd);
	EXPECT_EQ(packer.passed_over(), 0u);
	EXPECT_EQ(out[4] | out[5] << 8, 0x0411);                           // DTS-HD, its length of time 8192 words
	const Bytes all = dolby_test::joined(frames);
	EXPECT_EQ(packed(Coding::DtsHd, all, 1000), hd);
	// The core alone: what FFmpeg makes of these frames, and of the cores by themselves.
	const Bytes core = ffmpeg_bursts(AV_CODEC_ID_DTS, frames);
	EXPECT_EQ(core, ffmpeg_bursts(AV_CODEC_ID_DTS, cores));
	EXPECT_EQ(packed(Coding::Dts, all, 1000), core);
	// A substream with no core before it (some streams begin so) is passed over.
	Bytes stray = dolby_test::dts_substream(500, 1);
	stray.insert(stray.end(), all.begin(), all.end());
	uint64_t lost = 0;
	EXPECT_EQ(packed(Coding::DtsHd, stray, 1000, &lost), hd);
	EXPECT_EQ(lost, 1u);
}

// Dolby TrueHD: each unit where its time says, 24 units' time to a frame, with the frame's
// codes in their places, as FFmpeg's muxer lays them; and the units of a frame left unfinished
// at the end go out too (FFmpeg's leaves them out).
TEST(Bitstream, TrueHdAsFfmpegLaysIt) {
	for (const int rate : {48000, 96000, 44100}) {
		const std::vector<Bytes> units = dolby_test::truehd_units(1.0, 11, rate);
		const Bytes expected = ffmpeg_bursts(AV_CODEC_ID_TRUEHD, units);
		ASSERT_GE(expected.size(), 61440u * 40) << rate;
		ASSERT_EQ(expected.size() % 61440, 0u);
		const Bytes all = dolby_test::joined(units);
		BurstPacker packer(Coding::TrueHd);
		Bytes out;
		for (size_t at = 0; at < all.size(); at += 1000) packer.put(all.data() + at, std::min<size_t>(1000, all.size() - at), out);
		EXPECT_EQ(out, expected) << rate;
		packer.finish(out);
		EXPECT_EQ(packer.passed_over(), 0u);
		EXPECT_EQ(packer.audio_rate(), (uint32_t)rate);
		ASSERT_GE(out.size(), expected.size());
		EXPECT_LE(out.size(), expected.size() + 61440);
		EXPECT_TRUE(std::equal(expected.begin(), expected.end(), out.begin()));
		// Taken apart again: every unit, in order, nothing else.
		std::string fault;
		const std::vector<Bytes> back = units_in_bursts(out, &fault);
		EXPECT_TRUE(fault.empty()) << fault;
		EXPECT_EQ(back, units) << rate;
		// A frame lasts the time of 24 units: so many frames for so many units.
		EXPECT_NEAR((double)out.size() / 61440, units.size() / 24.0, 1.0);
	}
	// Damage in the middle (a stretch of zeros, as a damaged piece of a file reads): what follows
	// is taken up again at the next unit that describes the stream, and nothing after that is
	// lost. (A unit's head is not checked further here: FFmpeg's reader checks each unit's parity
	// before it hands it on.)
	const std::vector<Bytes> units = dolby_test::truehd_units(2.0, 12);
	Bytes damaged;
	size_t resumed = 0;
	for (size_t i = 0; i < units.size(); ++i) {
		if (i == 300) damaged.insert(damaged.end(), 333, 0);
		damaged.insert(damaged.end(), units[i].begin(), units[i].end());
		const TrueHdUnit u = truehd_unit(units[i].data(), units[i].size());
		if (i > 300 && resumed == 0 && u.major_sync) resumed = i;
	}
	ASSERT_GT(resumed, 300u);
	uint64_t lost = 0;
	std::string fault;
	const std::vector<Bytes> back = units_in_bursts(packed(Coding::TrueHd, damaged, 4096, &lost), &fault);
	EXPECT_TRUE(fault.empty()) << fault;
	EXPECT_EQ(lost, 1u);
	const std::vector<Bytes> expected_units = [&] {
		std::vector<Bytes> v(units.begin(), units.begin() + 300);
		v.insert(v.end(), units.begin() + (std::ptrdiff_t)resumed, units.end());
		return v;
	}();
	EXPECT_EQ(back, expected_units);
}

// Whatever comes in (noise, noise full of sync words, streams cut off anywhere), the packers
// make whole bursts and nothing else, and never read or write beyond what they have (the
// tests run under the sanitizers too).
TEST(Bitstream, AnythingCanBePackedWithoutHarm) {
	std::mt19937 rng(77);
	const uint8_t syncs[][8] = {{0x7F, 0xFE, 0x80, 0x01}, {0xFE, 0x7F, 0x01, 0x80}, {0x64, 0x58, 0x20, 0x25}, {0x0B, 0x77}, {0, 0, 0, 0, 0xF8, 0x72, 0x6F, 0xBA}};
	const Bytes dts = dolby_test::joined(dolby_test::dts_frames(0.3, 78));
	const Bytes thd = dolby_test::joined(dolby_test::truehd_units(0.3, 79));
	for (int round = 0; round < 60; ++round) {
		Bytes input(1 + rng() % 40000);
		for (uint8_t& b : input) b = (uint8_t)rng();
		if (round % 3 != 0)
			for (int k = 0; k < 200; ++k) {
				const auto& s = syncs[rng() % std::size(syncs)];
				const size_t at = rng() % input.size();
				for (size_t i = 0; i < 8 && at + i < input.size(); ++i)
					if (s[i] || i < 4) input[at + i] = s[i];
			}
		if (round % 5 == 1) input.insert(input.begin(), dts.begin(), dts.begin() + (std::ptrdiff_t)(rng() % dts.size()));
		if (round % 5 == 2) input.insert(input.begin(), thd.begin(), thd.begin() + (std::ptrdiff_t)(rng() % thd.size()));
		for (const Coding coding : {Coding::Ac3, Coding::Eac3, Coding::Dts, Coding::DtsHd, Coding::TrueHd}) {
			const size_t piece = 1 + rng() % 5000;
			const Bytes out = packed(coding, input, piece);
			const size_t whole = BurstPacker::burst_bytes(coding);
			if (whole) EXPECT_EQ(out.size() % whole, 0u) << (int)coding << " round " << round;
			else EXPECT_EQ(out.size() % (coding == Coding::DtsHd ? 16 : 4), 0u) << (int)coding << " round " << round;
			// Every burst begins with its sync words (DTS may go without, where a frame fills its time).
			if (whole && !out.empty()) {
				EXPECT_EQ(out[0], 0x72);
				EXPECT_EQ(out[1], 0xF8);
			}
		}
	}
}

// Which coding goes to the receiver: the stream's own where it is taken; DTS-HD as its DTS core
// where only DTS is, or where the output cannot carry eight channels at 192 kHz; a track that
// joins the stream being played goes on in it; nothing where nothing fits.
TEST(Bitstream, WhichCodingGoesToTheReceiver) {
	DeviceCaps caps;
	caps.channels = 8;
	caps.rates = {32000, 44100, 48000, 88200, 96000, 176400, 192000};
	caps.streams = {{Coding::Ac3, 6, {32000, 44100, 48000}}, {Coding::Dts, 6, {44100, 48000}}, {Coding::DtsHd, 8, {44100, 48000, 96000, 192000}}, {Coding::TrueHd, 8, {48000, 96000, 192000}}};
	const auto as = [&](Coding c, uint32_t rate, uint32_t channels) { return caps.hand_over_as({c, rate, channels, false}, nullptr); };
	EXPECT_EQ(as(Coding::Ac3, 48000, 6), Coding::Ac3);
	EXPECT_EQ(as(Coding::Eac3, 48000, 6), Coding::None);              // not named by the receiver
	EXPECT_EQ(as(Coding::Dts, 96000, 6), Coding::Dts);                // 96/24: its core at 48
	EXPECT_EQ(as(Coding::DtsHd, 96000, 8), Coding::DtsHd);
	EXPECT_EQ(as(Coding::TrueHd, 96000, 8), Coding::TrueHd);
	EXPECT_EQ(as(Coding::TrueHd, 44100, 8), Coding::None);            // 176.4 kHz: not among its TrueHD rates
	EXPECT_EQ(as(Coding::None, 48000, 2), Coding::None);
	// A receiver that decodes DTS and not DTS-HD.
	DeviceCaps dts_only = caps;
	dts_only.streams = {{Coding::Dts, 6, {48000}}};
	EXPECT_EQ(dts_only.hand_over_as({Coding::DtsHd, 48000, 8, true}, nullptr), Coding::Dts);
	EXPECT_EQ(dts_only.hand_over_as({Coding::TrueHd, 48000, 8, true}, nullptr), Coding::None);
	// An output of two channels (or one that does not run at 192 kHz): no DTS-HD, no TrueHD.
	DeviceCaps two = caps;
	two.channels = 2;
	EXPECT_EQ(two.hand_over_as({Coding::DtsHd, 48000, 8, false}, nullptr), Coding::Dts);
	EXPECT_EQ(two.hand_over_as({Coding::TrueHd, 48000, 8, false}, nullptr), Coding::None);
	EXPECT_EQ(two.hand_over_as({Coding::Ac3, 48000, 6, false}, nullptr), Coding::Ac3);
	DeviceCaps slow = caps;
	slow.rates = {44100, 48000, 96000};
	EXPECT_EQ(slow.hand_over_as({Coding::TrueHd, 48000, 8, false}, nullptr), Coding::None);
	EXPECT_TRUE(slow.takes_coding(Coding::Dts));
	EXPECT_FALSE(slow.takes_coding(Coding::DtsHd));
	EXPECT_FALSE(slow.takes_coding(Coding::TrueHd));
	// A track that joins what plays goes on in it, whatever the output says meanwhile.
	DeviceCaps none;
	const AudioFormat playing = coded_format(Coding::TrueHd, 48000, 8, true);
	EXPECT_EQ(none.hand_over_as({Coding::TrueHd, 48000, 6, false}, &playing), Coding::TrueHd);
	EXPECT_EQ(none.hand_over_as({Coding::TrueHd, 96000, 6, false}, &playing), Coding::None);    // another rate is another stream
	const AudioFormat pcm = AudioFormat{};
	EXPECT_EQ(none.hand_over_as({Coding::Ac3, 48000, 6, false}, &pcm), Coding::None);
}

TEST(Bitstream, FramesAreLaidIntoBursts) {
	DOLBY_TEST_NEEDS("ac3", "eac3");
	for (const bool plus : {false, true}) {
		const std::vector<Bytes> frames = dolby_test::frames(plus, 1.0, 3);
		BurstPacker packer(plus ? Coding::Eac3 : Coding::Ac3);
		Bytes out;
		for (const Bytes& f : frames) packer.put(f.data(), f.size(), out);
		// Dolby Digital: a burst for each frame at once. Plus: a unit waits for the next to begin.
		EXPECT_EQ(out.size(), (frames.size() - (plus ? 1 : 0)) * BurstPacker::burst_bytes(plus ? Coding::Eac3 : Coding::Ac3));
		packer.finish(out);
		EXPECT_EQ(out, dolby_test::bursts(plus, frames)) << (plus ? "Dolby Digital Plus" : "Dolby Digital");
		EXPECT_EQ(packer.passed_over(), 0u);
		// The frames cut up any way, several to a piece: the same bursts.
		BurstPacker again(plus ? Coding::Eac3 : Coding::Ac3);
		Bytes in_pieces;
		const Bytes all = dolby_test::joined(frames);
		size_t at = 0;
		for (size_t i = 0; i < frames.size(); i += 3) {
			size_t n = 0;
			for (size_t k = i; k < std::min(i + 3, frames.size()); ++k) n += frames[k].size();
			again.put(all.data() + at, n, in_pieces);
			at += n;
		}
		again.finish(in_pieces);
		EXPECT_EQ(in_pieces, out);
	}
}

// Six blocks make a unit, in one frame or several; frames with more channels for a frame belong
// to it; the unit is whole when the first stream's next frame comes.
TEST(Bitstream, AUnitOfDolbyDigitalPlusMayBeSeveralFrames) {
	BurstPacker packer(Coding::Eac3);
	Bytes out;
	// Three frames of two blocks, each followed by a frame of more channels for it.
	Bytes unit_one;
	for (uint8_t i = 0; i < 3; ++i) {
		const Bytes main = plus_frame(0, 0, 2, 200, (uint8_t)(0x10 + i)), more = plus_frame(1, 0, 2, 120, (uint8_t)(0x20 + i));
		packer.put(main.data(), main.size(), out);
		packer.put(more.data(), more.size(), out);
		unit_one = unit_one + main + more;
	}
	EXPECT_TRUE(out.empty());                                     // whole, but the next has not begun
	// One frame of six blocks with a second stream of its own beside it.
	const Bytes six = plus_frame(0, 0, 6, 400, 0x31), second = plus_frame(0, 1, 6, 100, 0x32);
	packer.put(six.data(), six.size(), out);
	ASSERT_EQ(out.size(), 24576u);
	EXPECT_EQ(payload(out, 0), unit_one);
	packer.put(second.data(), second.size(), out);
	EXPECT_EQ(out.size(), 24576u);
	// Six frames of one block, handed over in one piece, with rubbish before them.
	Bytes ones = {0x00, 0x0B, 0x00};
	Bytes unit_three;
	for (uint8_t i = 0; i < 6; ++i) unit_three = unit_three + plus_frame(0, 0, 1, 64, (uint8_t)(0x40 + i));
	ones = ones + unit_three;
	packer.put(ones.data(), ones.size(), out);
	ASSERT_EQ(out.size(), 2 * 24576u);
	EXPECT_EQ(payload(out, 1), six + second);
	EXPECT_EQ(packer.passed_over(), 1u);                          // the rubbish, once
	packer.finish(out);
	ASSERT_EQ(out.size(), 3 * 24576u);
	EXPECT_EQ(payload(out, 2), unit_three);
	// A unit that never became whole is not sent; more channels without their frame neither.
	const Bytes half = plus_frame(0, 0, 3, 64, 0x50), orphan = plus_frame(1, 0, 6, 64, 0x51);
	packer.put(orphan.data(), orphan.size(), out);
	packer.put(half.data(), half.size(), out);
	packer.finish(out);
	EXPECT_EQ(out.size(), 3 * 24576u);
	// After a jump what was gathered is forgotten.
	packer.put(half.data(), half.size(), out);
	packer.reset();
	packer.put(six.data(), six.size(), out);
	packer.finish(out);
	ASSERT_EQ(out.size(), 4 * 24576u);
	EXPECT_EQ(payload(out, 3), six);
}

// Another program's reader of such streams takes the bursts apart into the very frames.
TEST(Bitstream, FfmpegReadsTheBurstsBack) {
	DOLBY_TEST_NEEDS("ac3", "eac3");
	for (const bool plus : {false, true}) {
		const std::vector<Bytes> frames = dolby_test::frames(plus, 2.0, 5);
		BurstPacker packer(plus ? Coding::Eac3 : Coding::Ac3);
		Bytes stream;
		for (const Bytes& f : frames) packer.put(f.data(), f.size(), stream);
		packer.finish(stream);
		std::vector<Bytes> back;
		AVCodecID codec = AV_CODEC_ID_NONE;
		if (!read_back(stream, back, codec)) GTEST_SKIP() << "this FFmpeg reads no IEC 61937";
		if (plus && codec != AV_CODEC_ID_EAC3) continue;           // an FFmpeg whose reader knows no Dolby Digital Plus
		EXPECT_EQ(codec, plus ? AV_CODEC_ID_EAC3 : AV_CODEC_ID_AC3);
		ASSERT_EQ(back.size(), frames.size());
		for (size_t i = 0; i < frames.size(); ++i) ASSERT_EQ(back[i], frames[i]) << i;
	}
}

TEST(Bitstream, WhatAReceiverSaysItDecodes) {
	// A description as a graphics card passes it on: four bytes of head, sixteen of the part all
	// have, the monitor's name, then three bytes for each kind of audio.
	Bytes eld(4 + 16, 0);
	const std::string name = "RECEIVER";
	eld[4] = (uint8_t)(3 << 5 | name.size());
	const uint8_t kinds[][3] = {
		{(uint8_t)(1 << 3 | 7), 0x7F, 0x07},      // PCM, eight channels
		{(uint8_t)(7 << 3 | 5), 0x1E, 192},       // DTS, six channels, 44.1 to 96 kHz
		{(uint8_t)(2 << 3 | 5), 0x07, 80},        // Dolby Digital, six channels, 32 to 48 kHz
		{(uint8_t)(10 << 3 | 5), 0x06, 0x01},     // Dolby Digital Plus, six channels, 44.1 and 48 kHz
		{(uint8_t)(10 << 3 | 7), 0x04, 0x01},     // ... and eight channels at 48 kHz
		{(uint8_t)(12 << 3 | 7), 0x7E, 0x00},     // Dolby TrueHD
		{(uint8_t)(9 << 3 | 5), 0x02, 0x00},      // DSD: not something handed over this way
	};
	eld[5] = (uint8_t)(std::size(kinds) << 4);
	eld.insert(eld.end(), name.begin(), name.end());
	for (const auto& k : kinds) eld.insert(eld.end(), k, k + 3);
	const std::vector<StreamTaken> taken = streams_in_eld(eld.data(), eld.size());
	ASSERT_EQ(taken.size(), 4u);
	EXPECT_EQ(taken[0].coding, Coding::Dts);
	EXPECT_EQ(taken[1].coding, Coding::Ac3);
	EXPECT_EQ(taken[1].rates, (std::vector<uint32_t>{32000, 44100, 48000}));
	EXPECT_EQ(taken[2].coding, Coding::Eac3);
	EXPECT_EQ(taken[2].channels, 8u);                             // the most of its two descriptions
	EXPECT_EQ(taken[2].rates, (std::vector<uint32_t>{44100, 48000}));
	EXPECT_EQ(taken[3].coding, Coding::TrueHd);
	DeviceCaps caps;
	caps.streams = taken;
	EXPECT_TRUE(caps.takes_stream(coded_format(Coding::Eac3, 48000, 6, true)));
	EXPECT_TRUE(caps.takes_stream(coded_format(Coding::Ac3, 32000, 2, false)));
	EXPECT_FALSE(caps.takes_stream(coded_format(Coding::Eac3, 32000, 6, false)));     // no carrier for it
	EXPECT_FALSE(DeviceCaps{}.takes_stream(coded_format(Coding::Eac3, 48000, 6, true)));
	// A description cut short, or none: nothing, and no reading beyond it.
	EXPECT_TRUE(streams_in_eld(eld.data(), 10).empty());
	EXPECT_EQ(streams_in_eld(eld.data(), eld.size() - 3).size(), 4u);                 // the last kind is cut off: the others stand
	EXPECT_EQ(streams_in_eld(eld.data(), eld.size() - 4).size(), 3u);                 // ... and one cut into is not read
	EXPECT_TRUE(streams_in_eld(nullptr, 0).empty());
	// What is connected calls itself by a name there, by which an output is known (alsa_output.h).
	EXPECT_EQ(monitor_in_eld(eld.data(), eld.size()), "RECEIVER");
	EXPECT_EQ(monitor_in_eld(eld.data(), 4 + 16 + 3), "REC");                          // cut short: what is there
	EXPECT_TRUE(monitor_in_eld(eld.data(), 4 + 16).empty());
	EXPECT_TRUE(monitor_in_eld(eld.data(), 10).empty());
	EXPECT_TRUE(monitor_in_eld(nullptr, 0).empty());
	Bytes padded(4 + 16, 0);
	const std::string filled = "A SCREEN\0\0  ";                                        // filled up as some do
	padded[4] = (uint8_t)filled.size();
	padded.insert(padded.end(), filled.begin(), filled.end());
	EXPECT_EQ(monitor_in_eld(padded.data(), padded.size()), "A SCREEN");
}

// A track as its stream: the frames of the file, each in its burst, nothing added or left out;
// its names and its length are the track's; a jump lands on a frame.
TEST(BitstreamSource, ATrackAsItsStream) {
	DOLBY_TEST_NEEDS("ac3", "eac3");
	for (const bool plus : {false, true}) {
		const std::vector<Bytes> frames = dolby_test::frames(plus, 3.0, 9);
		const std::string path = test_files::write_file(plus ? "stream.eac3" : "stream.ac3", dolby_test::joined(frames));
		const std::unique_ptr<Source> decoded = open_source({path});
		const CodedStream coded = decoded->coded_stream();
		ASSERT_EQ(coded.coding, plus ? Coding::Eac3 : Coding::Ac3);
		EXPECT_EQ(coded.rate, 48000u);
		EXPECT_EQ(coded.channels, 6u);
		EXPECT_FALSE(coded.objects);
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		EXPECT_EQ(stream->format().kind, SampleKind::Coded);
		EXPECT_EQ(stream->format().rate, plus ? 192000u : 48000u);
		EXPECT_EQ(stream->format().channels, 2u);
		EXPECT_EQ(stream->codec(), decoded->codec());
		EXPECT_EQ(stream->info().title, decoded->info().title);
		Bytes all;
		uint8_t piece[5000];
		for (size_t n; (n = stream->read(piece, sizeof piece)) > 0;) {
			EXPECT_EQ(n % 4, 0u);
			all.insert(all.end(), piece, piece + n);
		}
		EXPECT_EQ(all, dolby_test::bursts(plus, frames));
		EXPECT_EQ(stream->damaged_frames(), 0u);
		// The stream runs at the speed of time: its bytes are the track's length.
		EXPECT_NEAR((double)all.size() / (stream->format().rate * 4.0), frames.size() * 1536 / 48000.0, 1e-9);
		// A jump: on from the frame that holds the place asked for.
		ASSERT_TRUE(stream->seek(1.0));
		const size_t burst = BurstPacker::burst_bytes(plus ? Coding::Eac3 : Coding::Ac3);
		Bytes after(burst);
		size_t got = 0;
		while (got < burst) {
			const size_t n = stream->read(after.data() + got, burst - got);
			ASSERT_GT(n, 0u);
			got += n;
		}
		const size_t at = (size_t)(1.0 * 48000 / 1536);            // the frame second 1 lies in
		EXPECT_EQ(after, dolby_test::burst(plus, frames[at])) << (plus ? "plus" : "plain");
	}
	// A part of a file, and a file of anything else, are no stream.
	const std::string wav = test_files::write_file("no-stream.wav", test_files::wav(2, 48000, 16, Bytes(4800, 1)));
	const std::unique_ptr<Source> plain = open_source({wav});
	EXPECT_EQ(plain->coded_stream().coding, Coding::None);
	EXPECT_THROW(open_bitstream({wav}, *plain), SourceError);
}

// What a decoder would say of a file of DTS-HD (FFmpeg's sees DTS-HD only in frames whose
// additions it can decode, and the tests make up their additions).
class SaysDtsHd final : public Source {
public:
	explicit SaysDtsHd(const Source& real) : real_(real) {}
	const AudioFormat& format() const override { return real_.format(); }
	std::string codec() const override { return "DTS-HD"; }
	const TrackInfo& info() const override { return real_.info(); }
	double duration() const override { return real_.duration(); }
	size_t read(uint8_t*, size_t) override { return 0; }
	bool seek(double) override { return false; }
	CodedStream coded_stream() const override { return {Coding::DtsHd, 48000, 6, true}; }

private:
	const Source& real_;
};

// A track of DTS-HD as its stream: the whole of each frame in eight channels at 192 kHz, or the
// core alone at 48 kHz (and without objects) for a receiver that takes only that.
TEST(BitstreamSource, DtsHdWholeOrItsCore) {
	const std::vector<Bytes> cores = dolby_test::dts_frames(1.0, 14);
	std::vector<Bytes> frames;
	for (size_t i = 0; i < cores.size(); ++i) {
		Bytes f = cores[i];
		const Bytes extra = dolby_test::dts_substream(2500, (unsigned)i + 100);
		f.insert(f.end(), extra.begin(), extra.end());
		frames.push_back(f);
	}
	const std::string path = test_files::write_file("stream-hd.dts", dolby_test::joined(frames));
	const std::unique_ptr<Source> real = open_source({path});
	const SaysDtsHd decoded(*real);
	const auto all_of = [](Source& s) {
		Bytes all;
		uint8_t piece[7000];
		for (size_t n; (n = s.read(piece, sizeof piece)) > 0;) all.insert(all.end(), piece, piece + n);
		return all;
	};
	const std::unique_ptr<Source> whole = open_bitstream({path}, decoded);
	EXPECT_EQ(whole->format().coding, Coding::DtsHd);
	EXPECT_EQ(whole->format().rate, 192000u);
	EXPECT_EQ(whole->format().channels, 8u);
	EXPECT_TRUE(whole->format().objects);
	EXPECT_EQ(all_of(*whole), ffmpeg_bursts(AV_CODEC_ID_DTS, frames, 768000));
	const std::unique_ptr<Source> core = open_bitstream({path}, decoded, Coding::Dts);
	EXPECT_EQ(core->format().coding, Coding::Dts);
	EXPECT_EQ(core->format().rate, 48000u);
	EXPECT_EQ(core->format().channels, 2u);
	EXPECT_FALSE(core->format().objects);
	EXPECT_EQ(all_of(*core), ffmpeg_bursts(AV_CODEC_ID_DTS, cores));
	EXPECT_THROW(open_bitstream({path}, decoded, Coding::TrueHd), SourceError);
}

// DTS and TrueHD tracks as their streams: what the packer makes of the file's frames; the
// formats of their carriers; a jump; and the core of a stream for a receiver that takes only that.
TEST(BitstreamSource, DtsAndTrueHdTracksAsTheirStreams) {
	{
		const std::vector<Bytes> frames = dolby_test::dts_frames(2.0, 12);
		const std::string path = test_files::write_file("stream.dts", dolby_test::joined(frames));
		const std::unique_ptr<Source> decoded = open_source({path});
		const CodedStream coded = decoded->coded_stream();
		ASSERT_EQ(coded.coding, Coding::Dts);
		EXPECT_EQ(coded.rate, 48000u);
		EXPECT_EQ(coded.channels, 6u);
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		EXPECT_EQ(stream->format().rate, 48000u);
		EXPECT_EQ(stream->format().channels, 2u);
		Bytes all;
		uint8_t piece[3000];
		for (size_t n; (n = stream->read(piece, sizeof piece)) > 0;) all.insert(all.end(), piece, piece + n);
		EXPECT_EQ(all, ffmpeg_bursts(AV_CODEC_ID_DTS, frames));
		ASSERT_TRUE(stream->seek(1.0));
		Bytes after(2048);
		size_t got = 0;
		while (got < after.size()) {
			const size_t n = stream->read(after.data() + got, after.size() - got);
			ASSERT_GT(n, 0u);
			got += n;
		}
		EXPECT_EQ(after, ffmpeg_bursts(AV_CODEC_ID_DTS, {frames[(size_t)(1.0 * 48000 / 512)]}));
		// DTS-HD is not DTS: this stream cannot be handed over as such.
		EXPECT_THROW(open_bitstream({path}, *decoded, Coding::DtsHd), SourceError);
	}
	{
		const std::vector<Bytes> units = dolby_test::truehd_units(2.0, 13, 96000);
		const std::string path = test_files::write_file("stream.thd", dolby_test::joined(units));
		const std::unique_ptr<Source> decoded = open_source({path});
		const CodedStream coded = decoded->coded_stream();
		ASSERT_EQ(coded.coding, Coding::TrueHd);
		EXPECT_EQ(coded.rate, 96000u);
		EXPECT_EQ(coded.channels, 6u);
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		EXPECT_EQ(stream->format().rate, 192000u);
		EXPECT_EQ(stream->format().channels, 8u);
		EXPECT_EQ(stream->format().frame_bytes(), 16u);
		Bytes all;
		uint8_t piece[5000];
		for (size_t n; (n = stream->read(piece, sizeof piece)) > 0;) {
			EXPECT_EQ(n % 16, 0u);
			all.insert(all.end(), piece, piece + n);
		}
		std::string fault;
		EXPECT_EQ(units_in_bursts(all, &fault), units);
		EXPECT_TRUE(fault.empty()) << fault;
		EXPECT_EQ(stream->damaged_frames(), 0u);
		// The stream lasts as long as the track, give or take the last frame's time (1/50 s).
		EXPECT_NEAR((double)all.size() / (192000 * 16.0), units.size() / 1200.0, 0.021);
	}
}

// On streams of one's own (real Dolby Digital Plus with objects, say): the bursts hold the file's
// stream to the byte, and last as long as the track. Named in ARIETTA_TEST_STREAM_FILES (several
// with ":" between them); the files are only read.
TEST(BitstreamSource, OnStreamsOfOnesOwn) {
	const char* named = std::getenv("ARIETTA_TEST_STREAM_FILES");
	if (!named || !*named) GTEST_SKIP() << "set ARIETTA_TEST_STREAM_FILES to try it on real streams";
	std::string list = named;
	for (size_t from = 0; from <= list.size();) {
		const size_t to = std::min(list.find(':', from), list.size());
		const std::string path = list.substr(from, to - from);
		from = to + 1;
		if (path.empty()) continue;
		const std::unique_ptr<Source> decoded = open_source({path});
		const CodedStream coded = decoded->coded_stream();
		ASSERT_NE(coded.coding, Coding::None) << path;
		if (coded.coding != Coding::Ac3 && coded.coding != Coding::Eac3) {
			std::printf("%s: %s, which this check does not take apart; left out\n", path.c_str(), coding_name(coded.coding));
			continue;
		}
		const std::unique_ptr<Source> stream = open_bitstream({path}, *decoded);
		const size_t burst = BurstPacker::burst_bytes(coded.coding);
		// The file's stream as FFmpeg's reader of the container hands it out.
		Bytes file_stream;
		size_t packets = 0, frames = 0;
		{
			AVFormatContext* ctx = nullptr;
			ASSERT_EQ(avformat_open_input(&ctx, ("file:" + path).c_str(), nullptr, nullptr), 0);
			ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
			const int audio = av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
			AVPacket* packet = av_packet_alloc();
			while (av_read_frame(ctx, packet) == 0) {
				if (packet->stream_index == audio) {
					file_stream.insert(file_stream.end(), packet->data, packet->data + packet->size);
					++packets;
					for (int at = 0; at < packet->size;) {
						const DolbyFrame f = dolby_frame(packet->data + at, (size_t)(packet->size - at));
						if (!f.valid) break;
						++frames;
						at += (int)f.bytes;
					}
				}
				av_packet_unref(packet);
			}
			av_packet_free(&packet);
			avformat_close_input(&ctx);
		}
		// The same out of the bursts.
		Bytes from_bursts, one(burst);
		size_t bursts = 0;
		for (;;) {
			size_t got = 0;
			while (got < burst) {
				const size_t n = stream->read(one.data() + got, burst - got);
				if (n == 0) break;
				got += n;
			}
			if (got == 0) break;
			ASSERT_EQ(got, burst) << path;
			ASSERT_EQ(one[0], 0x72);
			ASSERT_EQ(one[1], 0xF8);
			ASSERT_EQ(one[2], 0x1F);
			ASSERT_EQ(one[3], 0x4E);
			const size_t field = (size_t)one[6] | (size_t)one[7] << 8;
			const size_t length = coded.coding == Coding::Ac3 ? field / 8 : field;
			ASSERT_LE(length + 8, burst);
			for (size_t i = 0; i < length; ++i) from_bursts.push_back(one[8 + (i ^ 1)]);
			++bursts;
		}
		std::printf("          %s: %s; %zu packets, %zu frames, %zu bursts, %.1f s of %.1f s; passed over: %llu\n", path.substr(path.rfind('/') + 1).c_str(),
		            stream->format().describe().c_str(), packets, frames, bursts, (double)bursts * burst / (stream->format().rate * 4.0), decoded->duration(),
		            (unsigned long long)stream->damaged_frames());
		EXPECT_EQ(from_bursts.size(), file_stream.size()) << path;
		EXPECT_TRUE(from_bursts == file_stream) << path << ": the stream in the bursts is not the file's";
		EXPECT_EQ(stream->damaged_frames(), 0u);
		EXPECT_NEAR((double)bursts * burst / (stream->format().rate * 4.0), decoded->duration(), 0.1) << path;
	}
}

// Pause bursts (IEC 61937-1): four words of head (the two sync words, "pause", 32 bits of
// payload), the gap's length in the first of a run only, zeros to the next; one every 3 carrier
// frames for Dolby Digital and DTS, every 4 for the codings carried at four times the rate.
TEST(Bitstream, PauseBursts) {
	EXPECT_EQ(pause_period(Coding::Ac3), 3u);
	EXPECT_EQ(pause_period(Coding::Dts), 3u);
	EXPECT_EQ(pause_period(Coding::DtsHd), 3u);
	EXPECT_EQ(pause_period(Coding::Eac3), 4u);
	EXPECT_EQ(pause_period(Coding::TrueHd), 4u);
	const auto words = [](const Bytes& b) {
		std::vector<unsigned> w(b.size() / 2);
		for (size_t i = 0; i < w.size(); ++i) w[i] = b[2 * i] | b[2 * i + 1] << 8;
		return w;
	};
	{
		Bytes b(9 * 2 * 2, 0xEE);
		pause_bursts(Coding::Ac3, 2, 9, 1234, b.data());
		const std::vector<unsigned> w = words(b);
		ASSERT_EQ(w.size(), 18u);
		const std::vector<unsigned> first = {0xF872, 0x4E1F, 3, 32, 1234, 0}, then = {0xF872, 0x4E1F, 3, 32, 0, 0};
		EXPECT_EQ(std::vector<unsigned>(w.begin(), w.begin() + 6), first);
		EXPECT_EQ(std::vector<unsigned>(w.begin() + 6, w.begin() + 12), then);
		EXPECT_EQ(std::vector<unsigned>(w.begin() + 12, w.end()), then);
		EXPECT_TRUE(burst_begins(b.data(), 2));
		EXPECT_TRUE(burst_begins(b.data() + 6 * 2, 2));
		EXPECT_FALSE(burst_begins(b.data() + 2 * 2, 2));
	}
	{
		// Dolby Digital Plus: two channels, a burst every four frames, the gap at most 65535.
		Bytes b(8 * 2 * 2);
		pause_bursts(Coding::Eac3, 2, 8, 100000, b.data());
		const std::vector<unsigned> w = words(b);
		EXPECT_EQ(w[4], 0xFFFFu);
		EXPECT_EQ(w[6], 0u);
		EXPECT_EQ(w[7], 0u);
		EXPECT_EQ(w[8], 0xF872u);
		EXPECT_EQ(w[12], 0u);
	}
	{
		// TrueHD: eight carrier channels, so a burst every 32 words.
		Bytes b(8 * 8 * 2);
		pause_bursts(Coding::TrueHd, 8, 8, 5, b.data());
		const std::vector<unsigned> w = words(b);
		EXPECT_EQ(w[0], 0xF872u);
		EXPECT_EQ(w[4], 5u);
		for (size_t i = 6; i < 32; ++i) EXPECT_EQ(w[i], 0u) << i;
		EXPECT_EQ(w[32], 0xF872u);
		EXPECT_EQ(w[36], 0u);
	}
	// The sync words at the top of 32-bit samples.
	const uint8_t wide[8] = {0, 0, 0x72, 0xF8, 0, 0, 0x1F, 0x4E};
	EXPECT_TRUE(burst_begins(wide, 4));
	EXPECT_FALSE(burst_begins(wide, 2));
}
