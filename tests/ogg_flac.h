// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "test_files.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace test_files {

// FLAC in Ogg by FFmpeg's encoder and muxer, 16 bits in two channels, with a title: a whole file, or one of
// the streams a station sends one behind the other. Empty where this FFmpeg cannot write it.
inline Bytes ogg_flac(const std::vector<int16_t>& stereo, int rate, const std::string& title = {}, const std::string& artist = {}) {
	Bytes out;
	const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
	AVFormatContext* mux = nullptr;
	if (!codec || avformat_alloc_output_context2(&mux, nullptr, "ogg", nullptr) < 0 || !mux) return out;
	AVCodecContext* enc = avcodec_alloc_context3(codec);
	enc->sample_rate = rate;
	enc->sample_fmt = AV_SAMPLE_FMT_S16;
	enc->time_base = {1, rate};
	enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	av_channel_layout_default(&enc->ch_layout, 2);
	AVStream* st = avformat_new_stream(mux, nullptr);
	uint8_t* bytes = nullptr;
	AVFrame* frame = av_frame_alloc();
	AVPacket* packet = av_packet_alloc();
	bool ok = avcodec_open2(enc, codec, nullptr) >= 0 && avcodec_parameters_from_context(st->codecpar, enc) >= 0;
	st->time_base = {1, rate};
	if (!title.empty()) av_dict_set(&st->metadata, "title", title.c_str(), 0);
	if (!artist.empty()) av_dict_set(&st->metadata, "artist", artist.c_str(), 0);
	ok = ok && avio_open_dyn_buf(&mux->pb) >= 0 && avformat_write_header(mux, nullptr) >= 0;
	const auto take = [&] {
		while (avcodec_receive_packet(enc, packet) == 0) {
			packet->stream_index = 0;
			av_packet_rescale_ts(packet, enc->time_base, st->time_base);
			av_interleaved_write_frame(mux, packet);
		}
	};
	const size_t frames = stereo.size() / 2;
	for (size_t at = 0; ok && at < frames; at += (size_t)enc->frame_size) {
		av_frame_unref(frame);
		frame->nb_samples = (int)std::min<size_t>((size_t)enc->frame_size, frames - at);
		frame->format = AV_SAMPLE_FMT_S16;
		frame->sample_rate = rate;
		av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);
		av_frame_get_buffer(frame, 0);
		std::memcpy(frame->data[0], stereo.data() + at * 2, (size_t)frame->nb_samples * 4);
		frame->pts = (int64_t)at;
		avcodec_send_frame(enc, frame);
		take();
	}
	if (ok) {
		avcodec_send_frame(enc, nullptr);
		take();
		av_write_trailer(mux);
	}
	if (mux->pb) {
		const int n = avio_close_dyn_buf(mux->pb, &bytes);
		if (ok) out.assign(bytes, bytes + n);
		av_free(bytes);
		mux->pb = nullptr;
	}
	av_packet_free(&packet);
	av_frame_free(&frame);
	avcodec_free_context(&enc);
	avformat_free_context(mux);
	return out;
}

}  // namespace test_files
