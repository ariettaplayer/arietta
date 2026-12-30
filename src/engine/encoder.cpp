// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/encoder.h"

#include "engine/channel_mask.h"
#include "engine/file_seek.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

namespace arietta {

const std::vector<EncodeKind>& encode_kinds() {
	static const std::vector<EncodeKind> all = {
		{EncodeAs::Flac, "flac", "FLAC", ".flac", "flac", "flac", true, 8, 24, 0},
		{EncodeAs::Alac, "alac", "ALAC", ".m4a", "alac", "ipod", true, 8, 24, 0},
		{EncodeAs::Wav, "wav", "WAV", ".wav", "pcm_s16le", "wav", true, 8, 32, 0},
		{EncodeAs::Opus, "opus", "Opus", ".opus", "libopus", "opus", false, 2, 0, 160},
		{EncodeAs::Aac, "aac", "AAC", ".m4a", "aac", "ipod", false, 2, 0, 256},
		{EncodeAs::Mp3, "mp3", "MP3", ".mp3", "libmp3lame", "mp3", false, 2, 0, 0},
	};
	return all;
}

const EncodeKind& encode_kind(EncodeAs as) {
	for (const EncodeKind& k : encode_kinds())
		if (k.as == as) return k;
	return encode_kinds().front();
}

const EncodeKind* encode_kind(const std::string& id) {
	for (const EncodeKind& k : encode_kinds())
		if (id == k.id) return &k;
	return nullptr;
}

bool can_encode(EncodeAs as) {
	const EncodeKind& k = encode_kind(as);
	return avcodec_find_encoder_by_name(k.encoder) != nullptr && av_guess_format(k.muxer, nullptr, nullptr) != nullptr;
}

std::vector<uint32_t> encode_rates(EncodeAs as) {
	std::vector<uint32_t> out;
	const AVCodec* codec = avcodec_find_encoder_by_name(encode_kind(as).encoder);
	if (!codec) return out;
	const void* configs = nullptr;
	int count = 0;
	if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_RATE, 0, &configs, &count) < 0 || !configs) return out;
	for (int i = 0; i < count; ++i) out.push_back((uint32_t)static_cast<const int*>(configs)[i]);
	std::sort(out.begin(), out.end());
	return out;
}

namespace {

std::string ffmpeg_error(int code) {
	char text[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(code, text, sizeof text);
	return text;
}

// FFmpeg's writing into a file that is open already. The first thing that goes wrong is kept until the end: not every
// container's writer asks what became of a jump back to its head, and one that did not get there writes on where it is.
struct Into {
	std::FILE* file = nullptr;
	int error = 0;
	int failed() {
		if (error == 0) error = AVERROR(errno != 0 ? errno : EIO);
		return error;
	}
};

#if LIBAVFORMAT_VERSION_MAJOR >= 61
int put_into(void* opaque, const uint8_t* data, int bytes) {
#else
int put_into(void* opaque, uint8_t* data, int bytes) {
#endif
	auto& into = *static_cast<Into*>(opaque);
	errno = 0;
	return into.error == 0 && std::fwrite(data, 1, (size_t)bytes, into.file) == (size_t)bytes ? bytes : into.failed();
}

int64_t move_in(void* opaque, int64_t offset, int whence) {
	auto& into = *static_cast<Into*>(opaque);
	std::FILE* const file = into.file;
	errno = 0;
	const int64_t at = told(file);
	const bool ended = (whence & (AVSEEK_SIZE | SEEK_END)) != 0 && seek_to_end(file);
	const int64_t end = ended ? told(file) : 0;
	if (at < 0 || end < 0) return into.failed();
	if (whence & AVSEEK_SIZE) return seek_to(file, (uint64_t)at) ? end : into.failed();
	const int64_t to = offset + ((whence & ~AVSEEK_FORCE) == SEEK_SET ? 0 : (whence & ~AVSEEK_FORCE) == SEEK_CUR ? at : end);
	if (to < 0) return AVERROR(EINVAL);
	return into.error == 0 && seek_to(file, (uint64_t)to) ? to : into.failed();
}

}  // namespace

struct Encoder::Impl {
	std::string path;
	Into into;                         // somebody else's file; then there is no path
	AudioFormat in;
	bool lossless = false;
	AVFormatContext* oc = nullptr;
	AVCodecContext* ctx = nullptr;
	AVStream* st = nullptr;
	AVFrame* frame = nullptr;
	AVPacket* packet = nullptr;
	int frame_size = 4096;             // samples per frame handed to the encoder
	bool small_last = true;            // the encoder takes a last frame that is shorter
	std::vector<uint8_t> pending;      // what has come and is not a whole frame yet
	int64_t pts = 0;
	bool finished = false;
	// The channel that goes to each place of the file: the kinds keep them in the order of the
	// loudspeakers' bits (WAV's order, FFmpeg's "native" order).
	std::vector<unsigned> order;

	~Impl() {
		if (oc && oc->pb && into.file) let_go();
		else if (oc && oc->pb && !(oc->oformat->flags & AVFMT_NOFILE)) avio_closep(&oc->pb);
		if (!finished && !path.empty()) std::remove(path.c_str());
		av_packet_free(&packet);
		av_frame_free(&frame);
		avcodec_free_context(&ctx);
		avformat_free_context(oc);
	}

	void let_go() {
		av_freep(&oc->pb->buffer);
		avio_context_free(&oc->pb);
	}

	// The samples of `frames` frames from `data` into the encoder's frame, in its own form.
	void fill(const uint8_t* data, int frames) {
		const unsigned channels = in.channels;
		const AVSampleFormat fmt = ctx->sample_fmt;
		const bool planar = av_sample_fmt_is_planar(fmt) != 0;
		const AVSampleFormat packed = av_get_packed_sample_fmt(fmt);
		const size_t in_bytes = in.pcm == PcmFormat::S16 ? 2 : 4;
		for (int f = 0; f < frames; ++f)
			for (unsigned c = 0; c < channels; ++c) {
				const uint8_t* at = data + ((size_t)f * channels + order[c]) * in_bytes;
				const size_t place = planar ? (size_t)f : (size_t)f * channels + c;
				uint8_t* plane = frame->data[planar ? c : 0];
				// Whole numbers stay whole numbers, the bits at the top (FFmpeg's way too); float is
				// made into them by rounding, and whole numbers into float exactly.
				int32_t whole = 0;
				float real = 0;
				if (in.pcm == PcmFormat::S16) {
					int16_t v;
					std::memcpy(&v, at, 2);
					whole = (int32_t)((uint32_t)(int32_t)v << 16);
					real = (float)v / 32768.0f;
				} else if (in.pcm == PcmFormat::S32) {
					std::memcpy(&whole, at, 4);
					real = (float)((double)whole / 2147483648.0);
				} else {
					std::memcpy(&real, at, 4);
					const double clipped = std::clamp((double)real, -1.0, 1.0);
					whole = (int32_t)std::clamp(std::llround(clipped * 2147483648.0), (long long)INT32_MIN, (long long)INT32_MAX);
				}
				if (packed == AV_SAMPLE_FMT_S16) {
					const int16_t v = in.pcm == PcmFormat::F32 ? (int16_t)std::clamp(std::lround(std::clamp((double)real, -1.0, 1.0) * 32768.0), -32768L, 32767L)
					                                           : (int16_t)(whole >> 16);
					std::memcpy(plane + place * 2, &v, 2);
				} else if (packed == AV_SAMPLE_FMT_S32) {
					std::memcpy(plane + place * 4, &whole, 4);
				} else {
					std::memcpy(plane + place * 4, &real, 4);
				}
			}
	}

	void encode(const AVFrame* f) {
		int e = avcodec_send_frame(ctx, f);
		if (e < 0) throw std::runtime_error("the encoder took no audio (" + ffmpeg_error(e) + ")");
		while ((e = avcodec_receive_packet(ctx, packet)) >= 0) {
			av_packet_rescale_ts(packet, ctx->time_base, st->time_base);
			packet->stream_index = st->index;
			e = av_interleaved_write_frame(oc, packet);
			av_packet_unref(packet);
			if (e < 0) throw std::runtime_error("the file could not be written (" + ffmpeg_error(e) + ")");
		}
		if (e != AVERROR(EAGAIN) && e != AVERROR_EOF) throw std::runtime_error("the encoder failed (" + ffmpeg_error(e) + ")");
	}

	void send(const uint8_t* data, int frames) {
		const int e = av_frame_make_writable(frame);
		if (e < 0) throw std::runtime_error("out of memory (" + ffmpeg_error(e) + ")");
		frame->nb_samples = frames;
		fill(data, frames);
		frame->pts = pts;
		pts += frames;
		encode(frame);
	}
};

Encoder::Encoder(const std::string& path, const AudioFormat& in, const EncodeOptions& options) : impl_(std::make_unique<Impl>()) { begin(path, nullptr, in, options); }

Encoder::Encoder(std::FILE* into, const AudioFormat& in, const EncodeOptions& options) : impl_(std::make_unique<Impl>()) { begin(std::string("new") + encode_kind(options.as).ending, into, in, options); }

void Encoder::begin(const std::string& path, std::FILE* into, const AudioFormat& in, const EncodeOptions& options) {
	Impl& m = *impl_;
	const EncodeKind& kind = encode_kind(options.as);
	if (in.kind != SampleKind::PCM || in.channels == 0 || in.channels > kMaxChannels || in.rate == 0) throw std::runtime_error("only PCM can be encoded");
	m.in = in;
	m.lossless = kind.lossless;
	unsigned bits = in.pcm == PcmFormat::S16 ? 16 : in.bits > 0 ? in.bits : 32;
	if (in.pcm == PcmFormat::F32) bits = 32;
	std::string encoder = kind.encoder;
	if (kind.lossless) {
		if (in.pcm == PcmFormat::F32 && options.as != EncodeAs::Wav) throw std::runtime_error(std::string(kind.name) + " keeps whole numbers: float is to be made into them first");
		if (bits > kind.most_bits) throw std::runtime_error(std::string(kind.name) + " keeps at most " + std::to_string(kind.most_bits) + " bits");
		if (options.as == EncodeAs::Wav) encoder = in.pcm == PcmFormat::F32 ? "pcm_f32le" : bits <= 16 ? "pcm_s16le" : bits <= 24 ? "pcm_s24le" : "pcm_s32le";
	} else if (in.channels > kind.most_channels) {
		throw std::runtime_error(std::string(kind.name) + " is made in at most " + std::to_string(kind.most_channels) + " channels here");
	}
	const AVCodec* codec = avcodec_find_encoder_by_name(encoder.c_str());
	if (!codec) throw std::runtime_error("this FFmpeg cannot make " + std::string(kind.name) + " (it has no encoder " + encoder + ")");

	int e = avformat_alloc_output_context2(&m.oc, nullptr, kind.muxer, path.c_str());
	if (e < 0 || !m.oc) throw std::runtime_error("this FFmpeg cannot write " + std::string(kind.name) + " files (" + ffmpeg_error(e) + ")");
	m.oc->flags |= AVFMT_FLAG_BITEXACT;
	m.ctx = avcodec_alloc_context3(codec);
	if (!m.ctx) throw std::runtime_error("out of memory");
	m.ctx->sample_rate = (int)in.rate;
	// The loudspeakers by their bits (FFmpeg's are Windows', which channel_mask.h knows), the
	// channels put in their order; where they cannot be named so, the usual meaning of the count.
	{
		const ChannelLayout speakers = in.speakers();
		std::vector<std::pair<uint32_t, unsigned>> bits_of;
		uint64_t mask = 0;
		for (unsigned c = 0; c < in.channels; ++c) {
			ChannelLayout one{};
			one[0] = speakers[c];
			const uint32_t bit = mask_of_layout(one, 1);
			if (bit == 0 || (mask & bit) != 0) {
				mask = 0;
				break;
			}
			mask |= bit;
			bits_of.push_back({bit, c});
		}
		std::sort(bits_of.begin(), bits_of.end());
		const void* configs = nullptr;
		int count = 0;
		bool taken = mask != 0;
		if (taken && avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_CHANNEL_LAYOUT, 0, &configs, &count) >= 0 && configs) {
			taken = false;
			for (int i = 0; i < count; ++i) {
				const AVChannelLayout& l = static_cast<const AVChannelLayout*>(configs)[i];
				if (l.order == AV_CHANNEL_ORDER_NATIVE && l.u.mask == mask) taken = true;
			}
		}
		if (taken) {
			av_channel_layout_from_mask(&m.ctx->ch_layout, mask);
			for (const auto& [bit, c] : bits_of) m.order.push_back(c);
		} else {
			av_channel_layout_default(&m.ctx->ch_layout, (int)in.channels);
			for (unsigned c = 0; c < in.channels; ++c) m.order.push_back(c);
		}
	}
	m.ctx->time_base = AVRational{1, (int)in.rate};
	m.ctx->flags |= AV_CODEC_FLAG_BITEXACT;

	// The encoder's own form of a sample, the nearest to what comes.
	const void* configs = nullptr;
	int count = 0;
	std::vector<AVSampleFormat> takes;
	if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &configs, &count) >= 0 && configs)
		for (int i = 0; i < count; ++i) takes.push_back(static_cast<const AVSampleFormat*>(configs)[i]);
	std::vector<AVSampleFormat> wanted;
	if (in.pcm == PcmFormat::F32) wanted = {AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S32P, AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P};
	else if (!kind.lossless) wanted = {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S32P, AV_SAMPLE_FMT_S32};
	else if (bits <= 16) wanted = {AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S32P};
	else wanted = {AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S32P};
	AVSampleFormat chosen = AV_SAMPLE_FMT_NONE;
	for (const AVSampleFormat f : wanted)
		if (chosen == AV_SAMPLE_FMT_NONE && (takes.empty() || std::find(takes.begin(), takes.end(), f) != takes.end())) chosen = f;
	if (chosen == AV_SAMPLE_FMT_NONE) throw std::runtime_error("the encoder " + encoder + " takes no form of sample Arietta has");
	m.ctx->sample_fmt = chosen;
	if (kind.lossless && in.pcm != PcmFormat::F32) m.ctx->bits_per_raw_sample = (int)bits;

	if (kind.lossless) {
		if (options.as == EncodeAs::Flac) m.ctx->compression_level = 8;
	} else {
		const unsigned kbps = options.kbps > 0 ? options.kbps : kind.usual_kbps;
		if (kbps > 0) {
			m.ctx->bit_rate = (int64_t)kbps * 1000;
		} else {
			// MP3 at LAME's best variable rate (what "V0" means).
			m.ctx->flags |= AV_CODEC_FLAG_QSCALE;
			m.ctx->global_quality = 0;
		}
	}
	if (m.oc->oformat->flags & AVFMT_GLOBALHEADER) m.ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	e = avcodec_open2(m.ctx, codec, nullptr);
	if (e < 0) throw std::runtime_error("the encoder " + encoder + " would not start (" + ffmpeg_error(e) + ")");

	m.st = avformat_new_stream(m.oc, nullptr);
	if (!m.st) throw std::runtime_error("out of memory");
	e = avcodec_parameters_from_context(m.st->codecpar, m.ctx);
	if (e < 0) throw std::runtime_error("the encoder's settings could not be handed on (" + ffmpeg_error(e) + ")");
	m.st->time_base = m.ctx->time_base;

	if (into) {
		m.into.file = into;
		constexpr int kBuffer = 64 * 1024;
		auto* buffer = static_cast<unsigned char*>(av_malloc(kBuffer));
		m.oc->pb = buffer ? avio_alloc_context(buffer, kBuffer, 1, &m.into, nullptr, put_into, move_in) : nullptr;
		if (!m.oc->pb) {
			av_free(buffer);
			throw std::runtime_error("out of memory");
		}
		m.oc->flags |= AVFMT_FLAG_CUSTOM_IO;
	} else {
		if (!(m.oc->oformat->flags & AVFMT_NOFILE)) {
			e = avio_open(&m.oc->pb, path.c_str(), AVIO_FLAG_WRITE);
			if (e < 0) throw std::runtime_error("the file could not be made (" + ffmpeg_error(e) + ")");
		}
		m.path = path;                 // from here on, a file that is not finished is removed
	}
	AVDictionary* mux = nullptr;
	if (options.as == EncodeAs::Mp3) av_dict_set(&mux, "id3v2_version", "3", 0);     // what car radios and phones read
	// MP4 says how much of the last frame is music in the movie's time scale, which is milliseconds
	// unless told: FFmpeg 7.1 then cut AAC 24 samples short (FFmpeg 9 counts finer by itself).
	if (std::string_view(kind.muxer) == "ipod") av_dict_set(&mux, "movie_timescale", std::to_string(in.rate).c_str(), 0);
	e = avformat_write_header(m.oc, &mux);
	av_dict_free(&mux);
	if (e < 0) throw std::runtime_error("the file's head could not be written (" + ffmpeg_error(e) + ")");

	const bool variable = (codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) != 0;
	m.frame_size = m.ctx->frame_size > 0 && !variable ? m.ctx->frame_size : 4096;
	m.small_last = variable || (codec->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME) != 0 || m.ctx->frame_size == 0;
	m.frame = av_frame_alloc();
	m.packet = av_packet_alloc();
	if (!m.frame || !m.packet) throw std::runtime_error("out of memory");
	m.frame->format = m.ctx->sample_fmt;
	m.frame->sample_rate = m.ctx->sample_rate;
	m.frame->nb_samples = m.frame_size;
	e = av_channel_layout_copy(&m.frame->ch_layout, &m.ctx->ch_layout);
	if (e >= 0) e = av_frame_get_buffer(m.frame, 0);
	if (e < 0) throw std::runtime_error("out of memory (" + ffmpeg_error(e) + ")");
}

Encoder::~Encoder() = default;

void Encoder::write(const uint8_t* data, size_t bytes) {
	Impl& m = *impl_;
	if (m.finished) throw std::runtime_error("the file is finished");
	const size_t frame = m.in.frame_bytes();
	const size_t whole = (size_t)m.frame_size * frame;
	size_t at = 0;
	// What waited from before is made whole first; then whole frames straight from what came.
	if (!m.pending.empty()) {
		const size_t take = std::min(bytes, whole - m.pending.size());
		m.pending.insert(m.pending.end(), data, data + take);
		at = take;
		if (m.pending.size() < whole) return;
		m.send(m.pending.data(), m.frame_size);
		m.pending.clear();
	}
	for (; bytes - at >= whole; at += whole) m.send(data + at, m.frame_size);
	m.pending.insert(m.pending.end(), data + at, data + bytes);
}

void Encoder::finish() {
	Impl& m = *impl_;
	if (m.finished) return;
	const size_t frame = m.in.frame_bytes();
	if (!m.pending.empty()) {
		int frames = (int)(m.pending.size() / frame);
		if (!m.small_last) {
			// An encoder that takes whole frames only: the rest made whole with silence.
			m.pending.resize((size_t)m.frame_size * frame, 0);
			frames = m.frame_size;
		}
		if (frames > 0) m.send(m.pending.data(), frames);
		m.pending.clear();
	}
	m.encode(nullptr);
	int e = av_write_trailer(m.oc);
	if (e < 0) throw std::runtime_error("the end of the file could not be written (" + ffmpeg_error(e) + ")");
	if (m.oc->pb && !(m.oc->oformat->flags & AVFMT_NOFILE)) {
		// (What the last writes met is asked for here: not every FFmpeg says it when it closes.)
		avio_flush(m.oc->pb);
		e = m.into.error < 0 ? m.into.error : m.oc->pb->error;
		if (e < 0 || (m.into.file && std::fflush(m.into.file) != 0)) throw std::runtime_error("the end of the file could not be written (" + ffmpeg_error(e < 0 ? e : AVERROR(errno)) + ")");
		if (m.into.file) {
			m.let_go();
			m.finished = true;
			return;
		}
		e = avio_closep(&m.oc->pb);
		if (e < 0) throw std::runtime_error("the file could not be closed (" + ffmpeg_error(e) + ")");
	}
	m.finished = true;
}

}  // namespace arietta
