// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Frames of Dolby Digital, Dolby Digital Plus, DTS and Dolby TrueHD for the tests, made here by
// FFmpeg's encoders from noise (no recording is needed, and none is in the repository), and the
// bursts the Dolby Digital frames must travel in, written down a second time the plain way, for
// comparing. (FFmpeg's encoders of DTS and TrueHD are "experimental": what they make is checked
// by FFmpeg's own decoder in the tests, which is all a test needs of them.)
#include <gtest/gtest.h>

#include <cstdint>
#include <initializer_list>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

namespace dolby_test {

using Bytes = std::vector<uint8_t>;

// The first of FFmpeg's encoders named that this FFmpeg does not have, or none.
inline const char* lacking(std::initializer_list<const char*> encoders) {
	for (const char* name : encoders)
		if (!avcodec_find_encoder_by_name(name)) return name;
	return nullptr;
}

// A test whose frames this FFmpeg cannot make is skipped, and says why: a distribution's FFmpeg
// may leave encoders out (Fedora's "ffmpeg-free" has no Dolby Digital Plus at all). Put at the
// start of a test, with the encoders it uses ("ac3", "eac3", "dca", "truehd").
#define DOLBY_TEST_NEEDS(...)                                                                              \
	do {                                                                                                   \
		if (const char* lacking_encoder = dolby_test::lacking({__VA_ARGS__}))                              \
			GTEST_SKIP() << "this FFmpeg has no encoder " << lacking_encoder << " to make the test's frames"; \
	} while (0)

// `seconds` of quiet noise in six channels, as frames of the codec (each 1536 samples).
inline std::vector<Bytes> frames(bool plus, double seconds, unsigned seed = 1, int rate = 48000, int channels = 6) {
	const AVCodec* codec = avcodec_find_encoder_by_name(plus ? "eac3" : "ac3");
	if (!codec) throw std::runtime_error("this FFmpeg has no encoder for the test frames");
	AVCodecContext* ctx = avcodec_alloc_context3(codec);
	ctx->sample_rate = rate;
	ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
	ctx->bit_rate = plus ? 384000 : 448000;
	av_channel_layout_default(&ctx->ch_layout, channels);
	if (avcodec_open2(ctx, codec, nullptr) < 0) {
		avcodec_free_context(&ctx);
		throw std::runtime_error("the encoder for the test frames did not open");
	}
	std::vector<Bytes> out;
	AVFrame* frame = av_frame_alloc();
	AVPacket* packet = av_packet_alloc();
	frame->nb_samples = ctx->frame_size;
	frame->format = ctx->sample_fmt;
	av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
	frame->sample_rate = rate;
	av_frame_get_buffer(frame, 0);
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> noise(-0.05f, 0.05f);
	const auto take = [&] {
		while (avcodec_receive_packet(ctx, packet) == 0) {
			out.emplace_back(packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
	};
	const int64_t total = (int64_t)(seconds * rate);
	for (int64_t at = 0; at < total; at += frame->nb_samples) {
		av_frame_make_writable(frame);
		for (int c = 0; c < channels; ++c) {
			float* samples = (float*)frame->extended_data[c];
			for (int i = 0; i < frame->nb_samples; ++i) samples[i] = noise(rng);
		}
		frame->pts = at;
		avcodec_send_frame(ctx, frame);
		take();
	}
	avcodec_send_frame(ctx, nullptr);
	take();
	av_frame_free(&frame);
	av_packet_free(&packet);
	avcodec_free_context(&ctx);
	return out;
}

// `seconds` of quiet noise, as the packets of FFmpeg's encoder `name` ("dca", "truehd").
inline std::vector<Bytes> encoded(const char* name, double seconds, unsigned seed, int rate, int channels, int64_t bit_rate = 0) {
	const AVCodec* codec = avcodec_find_encoder_by_name(name);
	if (!codec) throw std::runtime_error(std::string("this FFmpeg has no encoder ") + name);
	AVCodecContext* ctx = avcodec_alloc_context3(codec);
	ctx->sample_rate = rate;
	ctx->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
	const AVSampleFormat* formats = nullptr;
	int count = 0;
	avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, (const void**)&formats, &count);
	ctx->sample_fmt = count > 0 ? formats[0] : AV_SAMPLE_FMT_S32;
	if (bit_rate) ctx->bit_rate = bit_rate;
	else if (std::string(name) == "dca") ctx->bit_rate = 768000;
	av_channel_layout_default(&ctx->ch_layout, channels);
	if (channels == 6) av_channel_layout_from_mask(&ctx->ch_layout, AV_CH_LAYOUT_5POINT1);
	if (avcodec_open2(ctx, codec, nullptr) < 0) {
		avcodec_free_context(&ctx);
		throw std::runtime_error(std::string("the encoder ") + name + " did not open");
	}
	std::vector<Bytes> out;
	AVFrame* frame = av_frame_alloc();
	AVPacket* packet = av_packet_alloc();
	frame->nb_samples = ctx->frame_size > 0 ? ctx->frame_size : 1024;
	frame->format = ctx->sample_fmt;
	av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout);
	frame->sample_rate = rate;
	av_frame_get_buffer(frame, 0);
	std::mt19937 rng(seed);
	std::uniform_int_distribution<int32_t> noise(-(1 << 26), 1 << 26);
	const bool planar = av_sample_fmt_is_planar(ctx->sample_fmt);
	const bool wide = av_get_bytes_per_sample(ctx->sample_fmt) == 4;
	const auto take = [&] {
		while (avcodec_receive_packet(ctx, packet) == 0) {
			out.emplace_back(packet->data, packet->data + packet->size);
			av_packet_unref(packet);
		}
	};
	const int64_t total = (int64_t)(seconds * rate);
	for (int64_t at = 0; at < total; at += frame->nb_samples) {
		av_frame_make_writable(frame);
		for (int c = 0; c < channels; ++c)
			for (int i = 0; i < frame->nb_samples; ++i) {
				const int32_t v = noise(rng);
				const size_t place = planar ? (size_t)i : (size_t)i * channels + c;
				uint8_t* plane = frame->extended_data[planar ? c : 0];
				if (wide) ((int32_t*)plane)[place] = v;
				else ((int16_t*)plane)[place] = (int16_t)(v >> 16);
			}
		frame->pts = at;
		avcodec_send_frame(ctx, frame);
		take();
	}
	avcodec_send_frame(ctx, nullptr);
	take();
	av_frame_free(&frame);
	av_packet_free(&packet);
	avcodec_free_context(&ctx);
	return out;
}

// Frames of DTS (its core: 512 samples each, 16-bit words, high byte first).
inline std::vector<Bytes> dts_frames(double seconds, unsigned seed, int rate = 48000, int channels = 6, int64_t bit_rate = 0) { return encoded("dca", seconds, seed, rate, channels, bit_rate); }

// A DTS-HD substream of `size` bytes: its head as the standard has it (narrow or wide sizes),
// then noise. Put behind a core, the two are a frame of DTS-HD as far as carrying it goes.
inline Bytes dts_substream(size_t size, unsigned seed, bool wide = false) {
	Bytes out(size);
	std::mt19937 rng(seed);
	for (uint8_t& b : out) b = (uint8_t)rng();
	out[0] = 0x64; out[1] = 0x58; out[2] = 0x20; out[3] = 0x25;
	// 8 bits for the maker, 2 for the number, 1 for the width, the head's and the whole's sizes less one.
	const uint64_t head = 16;
	const uint64_t bits = wide ? (1ull << 32 | (head - 1) << 20 | (size - 1)) << 5      // 8+2+1+12+20 = 43 bits, to 48
	                           : ((head - 1) << 16 | (size - 1)) << 5;                  // 8+2+1+8+16 = 35 bits, to 40
	const int bytes = wide ? 6 : 5;
	for (int i = 0; i < bytes; ++i) out[4 + i] = (uint8_t)(bits >> (8 * (bytes - 1 - i)));
	return out;
}

// Access units of Dolby TrueHD, one by one (the encoder's packets may hold several).
inline std::vector<Bytes> truehd_units(double seconds, unsigned seed, int rate = 48000, int channels = 6) {
	std::vector<Bytes> units;
	for (const Bytes& p : encoded("truehd", seconds, seed, rate, channels))
		for (size_t at = 0; at + 4 <= p.size();) {
			const size_t bytes = (size_t)((p[at] & 0x0F) << 8 | p[at + 1]) * 2;
			if (bytes < 4 || at + bytes > p.size()) throw std::runtime_error("the encoder made a unit that does not add up");
			units.emplace_back(p.begin() + (std::ptrdiff_t)at, p.begin() + (std::ptrdiff_t)(at + bytes));
			at += bytes;
		}
	return units;
}

// A file of nothing but frames (".ac3", ".eac3").
inline Bytes joined(const std::vector<Bytes>& frames) {
	Bytes out;
	for (const Bytes& f : frames) out.insert(out.end(), f.begin(), f.end());
	return out;
}

// One burst as IEC 61937 has it, for frames of six blocks each (what the encoders above make):
// the two words that begin every burst, the kind of data, the length (in bits for Dolby Digital,
// in bytes for Dolby Digital Plus), the frame with its bytes in pairs the other way round, and
// zeros to the burst's length (1536 frames of two 16-bit words; four times that for Plus).
inline Bytes burst(bool plus, const Bytes& frame) {
	Bytes out(plus ? 24576 : 6144, 0);
	const unsigned kind = plus ? 0x15 : 0x01 | (unsigned)(frame[5] & 7) << 8;
	const unsigned length = plus ? (unsigned)frame.size() : (unsigned)frame.size() * 8;
	const unsigned head[4] = {0xF872, 0x4E1F, kind, length};
	for (int i = 0; i < 4; ++i) {
		out[(size_t)i * 2] = (uint8_t)head[i];
		out[(size_t)i * 2 + 1] = (uint8_t)(head[i] >> 8);
	}
	for (size_t i = 0; i < frame.size(); ++i) out[8 + (i ^ 1)] = frame[i];
	return out;
}
inline Bytes bursts(bool plus, const std::vector<Bytes>& frames) {
	Bytes out;
	for (const Bytes& f : frames) {
		const Bytes one = burst(plus, f);
		out.insert(out.end(), one.begin(), one.end());
	}
	return out;
}

// DTS as a DTS CD holds it: each frame's bits in 14-bit words, sign-extended into 16-bit samples,
// low byte first (or the other way round, `turned`).
inline Bytes dts_cd(const std::vector<Bytes>& frames, bool turned = false) {
	Bytes out;
	const auto put = [&](uint16_t w) {
		uint16_t v = (w & 0x2000) ? (uint16_t)(w | 0xC000) : w;
		if (turned) v = (uint16_t)(v << 8 | v >> 8);
		out.push_back((uint8_t)v);
		out.push_back((uint8_t)(v >> 8));
	};
	size_t words = 0;
	for (const Bytes& f : frames) {
		uint32_t acc = 0;
		unsigned bits = 0;
		for (uint8_t b : f) {
			acc = acc << 8 | b;
			bits += 8;
			if (bits >= 14) {
				put((uint16_t)(acc >> (bits - 14) & 0x3FFF));
				++words;
				bits -= 14;
				acc &= (1u << bits) - 1;
			}
		}
		if (bits > 0) {
			put((uint16_t)(acc << (14 - bits) & 0x3FFF));      // the last word of a frame, filled up with zeros
			++words;
		}
	}
	if (words % 2) put(0);                                         // whole stereo frames
	return out;
}

// The frames of a DTS CD: 44.1 kHz, 1234.8 kbit/s, which makes frames of 1792 bytes that fill the
// time of their 512 samples exactly in 14-bit words of two channels.
inline std::vector<Bytes> dts_cd_frames(double seconds, unsigned seed) { return dts_frames(seconds, seed, 44100, 6, 1234800); }

}  // namespace dolby_test
