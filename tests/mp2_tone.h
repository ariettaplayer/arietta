// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cmath>
#include <cstdint>

#include "test_files.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace test_files {

// MPEG audio Layer II of a tone, by FFmpeg's encoder: frames that each say their own rate and
// channels, so that pieces of other kinds put one behind the other are one file that changes its
// kind of audio, as a recording of a broadcast does. Empty without the encoder.
inline Bytes mp2_tone(unsigned rate, int channels, double seconds, double hz, int bit_rate = 0) {
	const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MP2);
	if (!codec) return {};
	AVCodecContext* ctx = avcodec_alloc_context3(codec);
	ctx->sample_rate = (int)rate;
	ctx->sample_fmt = AV_SAMPLE_FMT_S16;
	ctx->bit_rate = channels == 1 ? 96000 : 192000;
	av_channel_layout_default(&ctx->ch_layout, channels);
	Bytes out;
	if (bit_rate > 0) ctx->bit_rate = bit_rate;
	if (avcodec_open2(ctx, codec, nullptr) < 0) {
		avcodec_free_context(&ctx);
		return out;
	}
	AVFrame* frame = av_frame_alloc();
	AVPacket* packet = av_packet_alloc();
	frame->nb_samples = 1152;
	frame->format = AV_SAMPLE_FMT_S16;
	av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
	frame->sample_rate = (int)rate;
	av_frame_get_buffer(frame, 0);
	const auto take = [&] {
		while (avcodec_receive_packet(ctx, packet) == 0) {
			out.insert(out.end(), packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
	};
	const int64_t frames = (int64_t)std::ceil(seconds * rate / 1152);
	for (int64_t f = 0; f < frames; ++f) {
		av_frame_make_writable(frame);
		int16_t* s = (int16_t*)frame->data[0];
		for (int i = 0; i < 1152; ++i)
			for (int c = 0; c < channels; ++c) s[i * channels + c] = (int16_t)std::lround(8000 * std::sin(2 * M_PI * hz * (double)(f * 1152 + i) / rate));
		frame->pts = f * 1152;
		avcodec_send_frame(ctx, frame);
		take();
	}
	avcodec_send_frame(ctx, nullptr);
	take();
	av_packet_free(&packet);
	av_frame_free(&frame);
	avcodec_free_context(&ctx);
	return out;
}

}  // namespace test_files
