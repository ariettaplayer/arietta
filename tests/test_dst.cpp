// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The DST frame decoder (third_party/dstdec) and the threaded wrapper around it, tested with frames
// made by the encoder in dst_test_encoder.h.
#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/version.h>
}

#include "dst_test_encoder.h"
#include "dstdec.h"
#include "engine/dst_decoder.h"

namespace {

using dstdec::Result;

// DSD that a decent predictor can follow (one byte value repeated, a random byte now and then), or noise.
std::vector<uint8_t> make_dsd(std::mt19937& rng, size_t bytes, unsigned channels, bool predictable) {
	static const uint8_t base[3] = {0x69, 0x55, 0x96};
	std::vector<uint8_t> v(bytes);
	for (size_t i = 0; i < bytes; ++i)
		v[i] = !predictable ? (uint8_t)rng() : (rng() % 40 == 0 ? (uint8_t)rng() : base[(i % channels) % 3]);
	return v;
}

dst_test::FrameParams random_params(std::mt19937& rng, unsigned bytes_per_channel, bool predictable) {
	dst_test::FrameParams fp;
	fp.channels = 1 + rng() % 6;
	fp.bytes_per_channel = bytes_per_channel;
	fp.one_table_set_per_channel = rng() % 2;
	fp.half_probability = rng() % 2;
	fp.rice_method = (int)(rng() % 4) - 1;
	fp.rice_lsb_bits = rng() % 6;
	const unsigned sets = fp.one_table_set_per_channel ? fp.channels : 1;
	for (unsigned e = 0; e < sets; ++e) {
		std::vector<int> f(rng() % 6 == 0 ? 128 : 8 + rng() % 40);
		for (auto& c : f) c = predictable ? (int)(rng() % 7) - 3 : (int)(rng() % 400) - 200;
		if (predictable) f[7] = 60 + (int)(rng() % 60);   // the main tap looks 8 bits back
		fp.filters.push_back(f);
		std::vector<int> p(rng() % 8 == 0 ? 1 : 1 + rng() % 64);
		for (size_t i = 0; i < p.size(); ++i) p[i] = predictable ? (i < 7 ? 100 >> i : 1) : 1 + (int)(rng() % 128);
		fp.probabilities.push_back(p);
	}
	return fp;
}

bool all_silence(const std::vector<uint8_t>& v) {
	return std::all_of(v.begin(), v.end(), [](uint8_t b) { return b == dstdec::kDsdSilence; });
}

}  // namespace

TEST(DstFrame, DecodesWhatTheTestEncoderMade) {
	std::mt19937 rng(2026);
	for (int t = 0; t < 120; ++t) {
		const bool predictable = t % 3 != 0;
		const auto fp = random_params(rng, 40 + rng() % 300, predictable);
		const size_t total = (size_t)fp.channels * fp.bytes_per_channel;
		const auto dsd = make_dsd(rng, total, fp.channels, predictable);
		const auto frame = dst_test::encode_frame(fp, dsd.data());

		dstdec::FrameDecoder dec;
		ASSERT_TRUE(dec.configure(fp.channels, fp.bytes_per_channel));
		std::vector<uint8_t> out(total, 0);
		ASSERT_EQ(dec.decode(frame.data(), frame.size(), out.data()), Result::Ok) << "case " << t;
		ASSERT_EQ(out, dsd) << "case " << t << ", " << fp.channels << " channels";
	}
}

TEST(DstFrame, OneDecoderHandlesFramesInAnyOrder) {
	// Frames do not depend on each other: decoding B, A, B with one decoder gives the same as A, B.
	std::mt19937 rng(7);
	dst_test::FrameParams fp = random_params(rng, 200, true);
	const size_t total = (size_t)fp.channels * fp.bytes_per_channel;
	const auto a = make_dsd(rng, total, fp.channels, true), b = make_dsd(rng, total, fp.channels, true);
	const auto fa = dst_test::encode_frame(fp, a.data()), fb = dst_test::encode_frame(fp, b.data());
	dstdec::FrameDecoder dec;
	ASSERT_TRUE(dec.configure(fp.channels, fp.bytes_per_channel));
	std::vector<uint8_t> out(total);
	for (const auto* which : {&fb, &fa, &fb}) {
		ASSERT_EQ(dec.decode(which->data(), which->size(), out.data()), Result::Ok);
		EXPECT_EQ(out, which == &fa ? a : b);
	}
}

TEST(DstFrame, StoredFrame) {
	std::mt19937 rng(3);
	const unsigned ch = 2, per = 100;
	const auto dsd = make_dsd(rng, ch * per, ch, false);
	dstdec::FrameDecoder dec;
	ASSERT_TRUE(dec.configure(ch, per));
	std::vector<uint8_t> out(ch * per, 0);

	auto frame = dst_test::stored_frame(dsd.data(), dsd.size());
	EXPECT_EQ(dec.decode(frame.data(), frame.size(), out.data()), Result::Ok);
	EXPECT_EQ(out, dsd);

	// One byte short: damaged. It must not be played as if it were audio.
	EXPECT_EQ(dec.decode(frame.data(), frame.size() - 1, out.data()), Result::Invalid);
	EXPECT_TRUE(all_silence(out));

	frame[0] = 0x01;   // reserved header bits must be zero
	EXPECT_EQ(dec.decode(frame.data(), frame.size(), out.data()), Result::Invalid);
	EXPECT_TRUE(all_silence(out));
}

TEST(DstFrame, FramesWithSeveralSegmentsAreReportedAsUnsupported) {
	dstdec::FrameDecoder dec;
	ASSERT_TRUE(dec.configure(2, 64));
	std::vector<uint8_t> out(128, 0);
	// DST coded, then one of the three "single segment" flags cleared.
	for (uint8_t first : {0x80, 0xC0, 0xE0}) {
		std::vector<uint8_t> frame(40, 0xFF);
		frame[0] = first;
		EXPECT_EQ(dec.decode(frame.data(), frame.size(), out.data()), Result::Unsupported);
		EXPECT_TRUE(all_silence(out));
	}
}

TEST(DstFrame, RejectsBadSetup) {
	dstdec::FrameDecoder dec;
	EXPECT_FALSE(dec.configure(0, 4704));
	EXPECT_FALSE(dec.configure(7, 4704));
	EXPECT_FALSE(dec.configure(2, 0));
	uint8_t in[4] = {0xF0, 0, 0, 0}, out[4] = {1, 2, 3, 4};
	EXPECT_EQ(dec.decode(in, sizeof in, out), Result::Invalid);   // not configured: output untouched
	ASSERT_TRUE(dec.configure(2, 2));
	EXPECT_EQ(dec.decode(in, 1, out), Result::Invalid);            // too short to be a frame
	EXPECT_EQ(dec.decode(nullptr, 0, out), Result::Invalid);
	EXPECT_EQ(out[0], dstdec::kDsdSilence);
}

// Whatever the bytes are, the decoder must stay inside its buffers (the sanitizer build checks that)
// and a failed frame must come out as silence.
TEST(DstFrame, GarbageIsSurvivedAndGivesSilence) {
	std::mt19937 rng(99);
	std::vector<uint8_t> in, out;
	int ok = 0, failed = 0;
	for (int t = 0; t < 4000; ++t) {
		const unsigned ch = 1 + rng() % 6, per = 8 + rng() % 120;
		dstdec::FrameDecoder dec;
		ASSERT_TRUE(dec.configure(ch, per));
		in.resize(rng() % 600);
		for (auto& b : in) b = (uint8_t)rng();
		// Most random frames die at the first flags. Force many past them, into the tables and the
		// arithmetic decoder, and some into a small filter so that decoding runs to the end.
		if (!in.empty() && t % 4 != 0) in[0] |= 0xF0;
		if (in.size() > 4 && t % 8 == 1) { in[1] = 0xC0; in[2] = 0x00; in[3] = 0x10; }
		out.assign((size_t)ch * per, 0xEE);
		const Result r = dec.decode(in.data(), in.size(), out.data());
		if (r == Result::Ok) {
			++ok;
		} else {
			++failed;
			ASSERT_TRUE(all_silence(out)) << "case " << t;
		}
	}
	EXPECT_GT(ok, 0);
	EXPECT_GT(failed, 0);
}

TEST(DstFrame, TruncatedAndBitFlippedFramesAreSurvived) {
	std::mt19937 rng(5);
	const auto fp = random_params(rng, 120, true);
	const size_t total = (size_t)fp.channels * fp.bytes_per_channel;
	const auto dsd = make_dsd(rng, total, fp.channels, true);
	const auto frame = dst_test::encode_frame(fp, dsd.data());
	dstdec::FrameDecoder dec;
	ASSERT_TRUE(dec.configure(fp.channels, fp.bytes_per_channel));
	std::vector<uint8_t> out(total);
	for (size_t n = 0; n <= frame.size(); ++n) {
		const Result r = dec.decode(frame.data(), n, out.data());
		if (r != Result::Ok) ASSERT_TRUE(all_silence(out)) << "length " << n;
	}
	for (int t = 0; t < 2000; ++t) {
		auto bad = frame;
		bad[rng() % bad.size()] ^= (uint8_t)(1u << (rng() % 8));
		const Result r = dec.decode(bad.data(), bad.size(), out.data());
		if (r != Result::Ok) ASSERT_TRUE(all_silence(out));
	}
}

// Our port against the DST decoder of the FFmpeg we are linked with, when that can output DSD.
TEST(DstFrame, AgreesWithTheSystemFfmpegDecoder) {
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(61, 7, 100)
	const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_DST);
	if (!codec) GTEST_SKIP() << "this FFmpeg has no DST decoder";
	av_log_set_level(AV_LOG_QUIET);
	std::mt19937 rng(11);
	int compared = 0;
	for (int t = 0; t < 12; ++t) {
		auto fp = random_params(rng, 4704, true);   // FFmpeg only knows the standard frame size
		// FFmpeg n9.1 misreads frames whose probability table has length one; see dstdec.cpp.
		for (auto& p : fp.probabilities)
			if (p.size() == 1) p.push_back(64);
		const size_t total = (size_t)fp.channels * fp.bytes_per_channel;
		const auto dsd = make_dsd(rng, total, fp.channels, true);
		const auto frame = dst_test::encode_frame(fp, dsd.data());

		AVCodecContext* ctx = avcodec_alloc_context3(codec);
		ctx->sample_rate = 352800;
		av_channel_layout_default(&ctx->ch_layout, (int)fp.channels);
		ctx->request_sample_fmt = AV_SAMPLE_FMT_DSD;
		ASSERT_GE(avcodec_open2(ctx, codec, nullptr), 0);
		if (ctx->sample_fmt != AV_SAMPLE_FMT_DSD) {
			avcodec_free_context(&ctx);
			GTEST_SKIP() << "this FFmpeg's DST decoder does not output DSD";
		}
		AVPacket* pkt = av_packet_alloc();
		AVFrame* fr = av_frame_alloc();
		ASSERT_GE(av_new_packet(pkt, (int)frame.size()), 0);
		std::copy(frame.begin(), frame.end(), pkt->data);
		ASSERT_GE(avcodec_send_packet(ctx, pkt), 0);
		ASSERT_GE(avcodec_receive_frame(ctx, fr), 0);
		ASSERT_EQ((size_t)fr->nb_samples * fp.channels, total);
		const std::vector<uint8_t> theirs(fr->data[0], fr->data[0] + total);
		av_frame_free(&fr);
		av_packet_free(&pkt);
		avcodec_free_context(&ctx);

		dstdec::FrameDecoder dec;
		ASSERT_TRUE(dec.configure(fp.channels, fp.bytes_per_channel));
		std::vector<uint8_t> ours(total);
		ASSERT_EQ(dec.decode(frame.data(), frame.size(), ours.data()), Result::Ok);
		EXPECT_EQ(ours, theirs) << "case " << t;
		EXPECT_EQ(ours, dsd) << "case " << t;
		++compared;
	}
	EXPECT_EQ(compared, 12);
#else
	GTEST_SKIP() << "needs FFmpeg 9 or later (a DSD sample format)";
#endif
}

TEST(DstDecoder, KeepsTheOrderAndCountsDamage) {
	const unsigned ch = 2, per = 50;
	const size_t total = ch * per;
	for (unsigned threads : {1u, 3u}) {
		arietta::DstDecoder dec(ch, per, threads);
		EXPECT_EQ(dec.depth(), 2u * threads);
		std::vector<std::vector<uint8_t>> want;
		for (unsigned i = 0; i < 200; ++i) {
			std::vector<uint8_t> dsd(total, (uint8_t)i);
			if (i % 10 == 3) {
				dec.push_silence();
				want.emplace_back(total, dstdec::kDsdSilence);
			} else if (i % 10 == 6) {
				dec.push_decoded(dsd);
				want.push_back(dsd);
			} else if (i % 10 == 9) {
				dec.push(std::vector<uint8_t>(30, 0x80));   // several segments: not supported
				want.emplace_back(total, dstdec::kDsdSilence);
			} else {
				dec.push(dst_test::stored_frame(dsd.data(), dsd.size()));
				want.push_back(dsd);
			}
		}
		EXPECT_EQ(dec.pending(), 200u);
		std::vector<uint8_t> got;
		for (unsigned i = 0; i < 200; ++i) {
			ASSERT_TRUE(dec.pop(got)) << i;
			ASSERT_EQ(got, want[i]) << "frame " << i << " with " << threads << " thread(s)";
		}
		EXPECT_FALSE(dec.pop(got));   // nothing queued: returns at once
		EXPECT_EQ(dec.pending(), 0u);
		EXPECT_EQ(dec.damaged_frames(), 20u);
		EXPECT_EQ(dec.unsupported_frames(), 20u);
	}
}

TEST(DstDecoder, ClearForgetsQueuedFrames) {
	const unsigned ch = 1, per = 32;
	arietta::DstDecoder dec(ch, per, 2);
	std::vector<uint8_t> a(per, 0x11), b(per, 0x22), got;
	for (int i = 0; i < 50; ++i) dec.push(dst_test::stored_frame(a.data(), a.size()));
	dec.clear();
	EXPECT_EQ(dec.pending(), 0u);
	EXPECT_FALSE(dec.pop(got));
	dec.push(dst_test::stored_frame(b.data(), b.size()));
	ASSERT_TRUE(dec.pop(got));
	EXPECT_EQ(got, b);
}
