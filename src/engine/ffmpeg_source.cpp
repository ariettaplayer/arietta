// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/ffmpeg_source.h"

#include "engine/dvd_image.h"
#include "engine/ffmpeg_errors.h"
#include "engine/float_samples.h"
#include "engine/level.h"
#include "engine/numbers.h"
#include "engine/raw_ticks.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/opt.h>
#include <libavutil/version.h>
}

// FFmpeg 9 (libavutil 61.7.100) added a sample format that carries DSD bits untouched. Before that its
// DSD decoders could only return PCM made from the DSD.
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(61, 7, 100) && !defined(ARIETTA_NO_FFMPEG_DSD)
#define ARIETTA_FFMPEG_DSD 1
#else
#define ARIETTA_FFMPEG_DSD 0
#endif

namespace arietta {

namespace {

std::string tag(AVDictionary* d1, AVDictionary* d2, const char* key) {
	for (AVDictionary* d : {d1, d2}) {
		if (const AVDictionaryEntry* e = av_dict_get(d, key, nullptr, 0)) return e->value;
	}
	return {};
}

bool is_dsd_format(int sample_format) {
#if ARIETTA_FFMPEG_DSD
	return sample_format == AV_SAMPLE_FMT_DSD;
#else
	(void)sample_format;
	return false;
#endif
}

PcmFormat out_format(AVSampleFormat f) {
	switch (av_get_packed_sample_fmt(f)) {
	case AV_SAMPLE_FMT_U8:
	case AV_SAMPLE_FMT_S16: return PcmFormat::S16;
	case AV_SAMPLE_FMT_S32:
	case AV_SAMPLE_FMT_S64: return PcmFormat::S32;
	default: return PcmFormat::F32;   // FLT, DBL
	}
}

// True if a WavPack file stores DSD: bit 31 of the flags in its first block header.
bool wavpack_holds_dsd(const std::string& path) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	unsigned char h[32] = {};
	const size_t got = std::fread(h, 1, sizeof h, f);
	std::fclose(f);
	return got == sizeof h && std::memcmp(h, "wvpk", 4) == 0 && (h[27] & 0x80) != 0;
}

// True if the audio in the file is DSD, whatever the decoder turns it into.
bool holds_dsd(AVCodecID id, const std::string& path) {
	switch (id) {
	case AV_CODEC_ID_DSD_LSBF:
	case AV_CODEC_ID_DSD_MSBF:
	case AV_CODEC_ID_DSD_LSBF_PLANAR:
	case AV_CODEC_ID_DSD_MSBF_PLANAR:
	case AV_CODEC_ID_DST: return true;
	case AV_CODEC_ID_WAVPACK: return wavpack_holds_dsd(path);
	default: return false;
	}
}


// Why the format FFmpeg found is not to be trusted, or nothing if it is (see the constructor).
std::string doubtful_format(const AVFormatContext* fmt, const std::string& path) {
	if (!fmt || !fmt->iformat || !fmt->iformat->name) return {};
	const std::string found = fmt->iformat->name;
	const bool name_agrees = fmt->iformat->extensions && av_match_ext(path.c_str(), fmt->iformat->extensions);
	if (name_agrees) return {};
	std::string ending;
	if (const size_t dot = path.rfind('.'); dot != std::string::npos && path.find('/', dot) == std::string::npos) ending = path.substr(dot);
	static const char* const by_marks_only[] = {"dts", "dtshd", "ac3", "eac3", "truehd", "mlp"};
	for (const char* format : by_marks_only)
		if (found == format)
			return "this file" + (ending.empty() ? std::string() : " is named " + ending + ", but") + " holds no audio that can be told for certain (at a guess " + found +
			       ", which is what damaged data often looks like)";
	if (fmt->probe_score <= AVPROBE_SCORE_RETRY && !ending.empty())
		return "this file is named " + ending + ", but what is in it could not be told for certain (at a guess " + found + "); it is damaged or wrongly named";
	return {};
}

}  // namespace

// The loudspeaker of each channel as the decoder gives it. Empty (all unknown) if the file names no
// layout, or names a place we have no word for: the usual meaning of the channel count is then taken.
ChannelLayout layout_of(const AVChannelLayout& l) {
	ChannelLayout out{};
	if (l.order == AV_CHANNEL_ORDER_UNSPEC || l.nb_channels <= 0 || l.nb_channels > (int)kMaxChannels) return out;
	for (int i = 0; i < l.nb_channels; ++i) {
		Channel c = Channel::Unknown;
		switch (av_channel_layout_channel_from_index(&l, (unsigned)i)) {
		case AV_CHAN_FRONT_LEFT: c = Channel::FL; break;
		case AV_CHAN_FRONT_RIGHT: c = Channel::FR; break;
		case AV_CHAN_FRONT_CENTER: c = Channel::FC; break;
		case AV_CHAN_LOW_FREQUENCY: c = Channel::LFE; break;
		case AV_CHAN_BACK_LEFT: c = Channel::BL; break;
		case AV_CHAN_BACK_RIGHT: c = Channel::BR; break;
		case AV_CHAN_SIDE_LEFT: c = Channel::SL; break;
		case AV_CHAN_SIDE_RIGHT: c = Channel::SR; break;
		case AV_CHAN_BACK_CENTER: c = Channel::BC; break;
		case AV_CHAN_FRONT_LEFT_OF_CENTER: c = Channel::FLC; break;
		case AV_CHAN_FRONT_RIGHT_OF_CENTER: c = Channel::FRC; break;
		case AV_CHAN_TOP_CENTER: c = Channel::TC; break;
		case AV_CHAN_TOP_FRONT_LEFT: c = Channel::TFL; break;
		case AV_CHAN_TOP_FRONT_CENTER: c = Channel::TFC; break;
		case AV_CHAN_TOP_FRONT_RIGHT: c = Channel::TFR; break;
		case AV_CHAN_TOP_BACK_LEFT: c = Channel::TBL; break;
		case AV_CHAN_TOP_BACK_CENTER: c = Channel::TBC; break;
		case AV_CHAN_TOP_BACK_RIGHT: c = Channel::TBR; break;
		default: break;
		}
		if (c == Channel::Unknown) return ChannelLayout{};
		out[(size_t)i] = c;
	}
	if (l.nb_channels == 1 && out[0] == Channel::FC) out[0] = Channel::Mono;
	return out;
}

bool is_tracker_module(std::string_view name) {
	// The endings libopenmpt reads that are in use (it reads some forty).
	static const char* const kEndings[] = {".mod", ".xm",  ".it",  ".s3m", ".mptm", ".mo3", ".669", ".med", ".mtm", ".okt", ".stm", ".ult",
	                                       ".far", ".amf", ".dbm", ".dmf", ".dsm",  ".gdm", ".imf", ".mdl", ".mt2", ".psm", ".ptm", ".umx"};
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos || name.size() - dot > 6) return false;
	std::string e(name.substr(dot));
	for (char& c : e) c = (char)std::tolower((unsigned char)c);
	return std::any_of(std::begin(kEndings), std::end(kEndings), [&](const char* x) { return e == x; });
}

bool tracker_modules_play() {
	static const bool yes = av_find_input_format("libopenmpt") != nullptr;
	return yes;
}

std::string file_tag(const std::string& path, const char* name) {
	static const bool chatty = std::getenv("ARIETTA_FFMPEG_LOG") != nullptr;
	av_log_set_level(chatty ? AV_LOG_WARNING : AV_LOG_QUIET);
	const std::string url = "file:" + path;
	AVDictionary* options = nullptr;
	av_dict_set(&options, "protocol_whitelist", "file", 0);
	AVFormatContext* fmt = nullptr;
	const int r = avformat_open_input(&fmt, url.c_str(), nullptr, &options);
	av_dict_free(&options);
	if (r < 0) return {};
	std::string value;
	// The file's own tags, and failing that those of its streams (Ogg keeps them there).
	const AVDictionaryEntry* found = av_dict_get(fmt->metadata, name, nullptr, 0);
	for (unsigned i = 0; !found && i < fmt->nb_streams; ++i) found = av_dict_get(fmt->streams[i]->metadata, name, nullptr, 0);
	if (found && found->value) value = found->value;
	avformat_close_input(&fmt);
	return value;
}

std::vector<FileChapter> file_chapters(const std::string& path, double* seconds) {
	static const bool chatty = std::getenv("ARIETTA_FFMPEG_LOG") != nullptr;
	av_log_set_level(chatty ? AV_LOG_WARNING : AV_LOG_QUIET);
	if (seconds) *seconds = 0;
	std::vector<FileChapter> out;
	const std::string url = "file:" + path;
	AVDictionary* options = nullptr;
	av_dict_set(&options, "protocol_whitelist", "file", 0);
	AVFormatContext* fmt = nullptr;
	const int r = avformat_open_input(&fmt, url.c_str(), nullptr, &options);
	av_dict_free(&options);
	if (r < 0) return out;
	const auto text = [](const AVDictionary* d, const char* key) {
		const AVDictionaryEntry* e = av_dict_get(d, key, nullptr, 0);
		return e && e->value ? std::string(e->value) : std::string();
	};
	for (unsigned i = 0; i < fmt->nb_chapters && out.size() < 10000; ++i) {
		const AVChapter* c = fmt->chapters[i];
		if (!c || c->time_base.num <= 0 || c->time_base.den <= 0 || c->start == AV_NOPTS_VALUE) continue;
		FileChapter chapter;
		chapter.from = (double)c->start * av_q2d(c->time_base);
		chapter.to = c->end != AV_NOPTS_VALUE && c->end > c->start ? (double)c->end * av_q2d(c->time_base) : 0;
		if (!std::isfinite(chapter.from) || !std::isfinite(chapter.to)) continue;
		chapter.title = text(c->metadata, "title");
		chapter.artist = text(c->metadata, "artist");
		if (chapter.artist.empty()) chapter.artist = text(c->metadata, "performer");
		out.push_back(std::move(chapter));
	}
	if (seconds && !out.empty()) {
		// The length the container says, else its longest stream's; only where neither says,
		// what reading its beginning tells (an MP3 without a frame count: by its bit rate).
		double length = fmt->duration > 0 ? (double)fmt->duration / AV_TIME_BASE : 0;
		for (unsigned i = 0; length <= 0 && i < fmt->nb_streams; ++i) {
			const AVStream* st = fmt->streams[i];
			if (st->duration > 0 && st->time_base.den > 0) length = std::max(length, (double)st->duration * av_q2d(st->time_base));
		}
		if (length <= 0 && avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->duration > 0) length = (double)fmt->duration / AV_TIME_BASE;
		*seconds = std::isfinite(length) ? length : 0;
	}
	avformat_close_input(&fmt);
	return out;
}

namespace {

constexpr int64_t kHighestRate = 3072000; // of PCM: twice what the fastest converters take
constexpr int64_t kHighestDsd = 1024 * 48000;
constexpr int kMostLost = 10;            // seconds: so much of a damaged file is given as silence in one piece

int interrupted(void* stop) { return static_cast<const std::atomic<bool>*>(stop)->load() ? 1 : 0; }
}  // namespace

int audio_stream(AVFormatContext* format, const AVCodec** codec) {
	const int best = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, codec, 0);
	if (best < 0 || !format->iformat || std::string_view(format->iformat->name) != "mpegts") return best;
	const AVStream* selected = format->streams[best];
	if (selected->codecpar->codec_id != AV_CODEC_ID_AC3) return best;
	for (unsigned i = 0; i < format->nb_streams; ++i) {
		const AVStream* stream = format->streams[i];
		if (stream->id != selected->id || stream->codecpar->codec_id != AV_CODEC_ID_TRUEHD) continue;
		if (const auto* decoder = avcodec_find_decoder(AV_CODEC_ID_TRUEHD)) {
			if (codec) *codec = decoder;
			return (int)i;
		}
	}
	return best;
}

FfmpegSource::FfmpegSource(const std::string& path, const NetworkOptions* network, const DvdPart* dvd) : network_(network != nullptr) {
	// FFmpeg writes its own remarks about a file straight to the terminal, in the middle of whatever
	// the program shows there (a damaged index in a RealMedia file was reported at every seek). What
	// matters comes back as an error from the call and is reported by us. For looking into a file,
	// ARIETTA_FFMPEG_LOG=1 lets the remarks through.
	static const bool chatty = std::getenv("ARIETTA_FFMPEG_LOG") != nullptr;
	av_log_set_level(chatty ? AV_LOG_WARNING : AV_LOG_QUIET);
	// FFmpeg takes a URL. Without the "file:" prefix a name such as "01: Intro.flac" is read as a
	// protocol called "01", and a name starting with "http:" or "concat:" would be opened as that.
	// We play local files, so nothing but the file protocol is allowed, also for whatever the file
	// may refer to.
	//
	// A station is an address on the network: http and https, and what those are made of, and
	// nothing else (not the file protocol: a station's answer could otherwise lead to a file of
	// this computer). Certificates are checked (FFmpeg before 8 did not by default).
	std::string url = network ? path : "file:" + path;
	const AVInputFormat* input = nullptr;
	if (dvd && !network) {
		// Generated numeric limits only. FFmpeg sees a seekable program stream bounded
		// to this chapter, even when it crosses a VOB or AOB file boundary.
		input = av_find_input_format("mpeg");
		if (!input) throw SourceError("this FFmpeg cannot read DVD program streams");
		url = "subfile,,start," + std::to_string(dvd->start) + ",end," + std::to_string(dvd->end) + ",,:" + url;
	}
	AVDictionary* options = nullptr;
	if (network) {
		static const int ready = avformat_network_init();
		(void)ready;
		fmt_ = avformat_alloc_context();
		if (!fmt_) throw SourceError(network ? std::string("out of memory") : "cannot open " + path + ": out of memory");
		if (network->stop) fmt_->interrupt_callback = {interrupted, const_cast<std::atomic<bool>*>(network->stop)};
		// How much of a station is looked at before it plays: half a second of audio and an
		// eighth of a mebibyte at most (FFmpeg's own five seconds and five megabytes are that
		// much waiting before the first sound; a station's first frame says what it is).
		fmt_->probesize = 128 * 1024;
		fmt_->max_analyze_duration = AV_TIME_BASE / 2;
		av_dict_set(&options, "protocol_whitelist", "http,https,tcp,tls,crypto", 0);
		av_dict_set(&options, "tls_verify", "1", 0);
		av_dict_set(&options, "icy", "1", 0);
		if (!network->user_agent.empty()) av_dict_set(&options, "user_agent", network->user_agent.c_str(), 0);
		const std::string micro = std::to_string((long long)network->timeout_ms * 1000);
		av_dict_set(&options, "rw_timeout", micro.c_str(), 0);
		av_dict_set(&options, "timeout", micro.c_str(), 0);
		// A connection that breaks is made again by the station's source (radio.cpp), with a
		// reader of its own: FFmpeg's own way joins the new answer to the old bytes, which in a
		// WAV stream put every sample out of step (its head read as samples), and asks nothing
		// about what comes.
	} else {
		av_dict_set(&options, "protocol_whitelist", dvd ? "subfile,file" : "file", 0);
	}
	int r = avformat_open_input(&fmt_, url.c_str(), input, &options);
	av_dict_free(&options);
	if (r < 0) throw SourceError(network ? av_err(r) : "cannot open " + path + ": " + av_err(r));
	// An address from the network is never part of what is said: a server's holds what signs in to
	// it (its token, or a password), and the station's own source names what it reads otherwise.
	auto fail = [&](const std::string& why) {
		release();   // the destructor does not run when a constructor throws
		throw SourceError(network ? why : why + ": " + path);
	};
	// FFmpeg finds a format by looking at the bytes, and in bytes that are no audio at all (a damaged
	// file) it now and then "finds" one of the formats that have no header, only a short mark that
	// repeats: random data taken for DTS or AC-3 comes out as full-scale noise on six channels. So a
	// format found by such marks counts only in a file whose name agrees; and a guess FFmpeg itself
	// calls unsure counts only if the name agrees too.
	if (const std::string doubt = doubtful_format(fmt_, network ? std::string() : path); !input && !doubt.empty()) fail(doubt);
	if ((r = avformat_find_stream_info(fmt_, nullptr)) < 0) fail("cannot read stream info (" + av_err(r) + ")");
	const AVCodec* codec = nullptr;
	stream_ = audio_stream(fmt_, &codec);
	if (stream_ < 0 || !codec) fail("no playable audio stream");
	AVStream* st = fmt_->streams[stream_];
	// DVD-Audio's LPCM taken for DVD-Video's (FFmpeg before 9 knows no other) is noise at full scale.
	if (dvd && dvd->audio && st->codecpar->codec_id == AV_CODEC_ID_PCM_DVD)
		fail("this FFmpeg cannot read the LPCM of a DVD-Audio disc (FFmpeg 9 or later can)");
	dec_ = avcodec_alloc_context3(codec);
	if (!dec_ || avcodec_parameters_to_context(dec_, st->codecpar) < 0) fail("decoder setup failed");
	dec_->pkt_timebase = st->time_base;
#if ARIETTA_FFMPEG_DSD
	// Decoders of DSD formats hand over the DSD bits when asked to; all other decoders ignore this.
	dec_->request_sample_fmt = AV_SAMPLE_FMT_DSD;
#endif
	// Lossless kinds carry a checksum of every frame. FFmpeg passes a frame that disagrees with its own on as it is, unless
	// asked to look: one wrong bit is then a burst of noise nobody is told of. (Not asked of others: MPEG audio
	// is met whose checksums are wrong and whose music is not.)
	if (const AVCodecID id = st->codecpar->codec_id; id == AV_CODEC_ID_FLAC || id == AV_CODEC_ID_WAVPACK || id == AV_CODEC_ID_TTA) {
		dec_->err_recognition |= AV_EF_CRCCHECK | AV_EF_EXPLODE;
		// In their own files each frame says which sample it begins with, so what is lost between two is known.
		const std::string_view kind = fmt_->iformat && fmt_->iformat->name ? fmt_->iformat->name : "";
		counted_ = !network && (kind == "flac" || kind == "wv" || kind == "tta") && st->time_base.num == 1 && st->time_base.den == st->codecpar->sample_rate;
	}
	if (!network && fmt_->iformat && fmt_->iformat->name && std::string_view(fmt_->iformat->name) == "ogg" && st->time_base.num == 1 && st->time_base.den == st->codecpar->sample_rate) {
		numbered_ = st->codecpar->codec_id == AV_CODEC_ID_FLAC;
		// Speex says in its head how many samples a frame has, and how many frames a packet.
		const uint8_t* head = st->codecpar->extradata;
		if (st->codecpar->codec_id == AV_CODEC_ID_SPEEX && st->codecpar->extradata_size >= 80) {
			const auto number = [&](int at) { return (int64_t)head[at] | (int64_t)head[at + 1] << 8 | (int64_t)head[at + 2] << 16 | (int64_t)head[at + 3] << 24; };
			const int64_t frame = number(56), many = number(64);
			if (frame > 0 && frame <= 2048 && many > 0 && many <= 64) step_ = frame * many;
		}
		stepped_ = step_ > 0;
	}
	if ((r = avcodec_open2(dec_, codec, nullptr)) < 0) fail("cannot open decoder (" + av_err(r) + ")");
	pkt_ = av_packet_alloc();
	frame_ = av_frame_alloc();

	// What the headers say. The first decoded frame has the last word (see append()).
	format_.kind = SampleKind::PCM;
	format_.rate = (uint32_t)dec_->sample_rate;
	format_.channels = (uint32_t)dec_->ch_layout.nb_channels;
	format_.layout = layout_of(dec_->ch_layout);
	format_.pcm = out_format(dec_->sample_fmt);
	int raw = dec_->bits_per_raw_sample ? dec_->bits_per_raw_sample : st->codecpar->bits_per_raw_sample;
	switch (format_.pcm) {
	case PcmFormat::S16: format_.bits = 16; break;
	case PcmFormat::S32: format_.bits = (raw > 0 && raw <= 32) ? (uint32_t)raw : 32; break;
	case PcmFormat::F32: format_.bits = 32; break;
	case PcmFormat::F64: break;   // (FFmpeg's doubles are handed out as F32)
	}
	if (format_.rate == 0 || format_.channels == 0 || format_.channels > 8) fail("unsupported channel count or rate");

	std::string name = avcodec_get_name(dec_->codec_id);
	// A tracker's module comes out of its reader as float samples: it is named by its kind.
	if (fmt_->iformat && fmt_->iformat->name && std::string_view(fmt_->iformat->name) == "libopenmpt" && path.rfind('.') != std::string::npos)
		name = path.substr(path.rfind('.') + 1);
	// DSD comes in kinds of byte order and planes that are the container's, not a codec's: named
	// by the container as Arietta's own readers name them (a DSF file on a server, read here).
	if (dec_->codec_id == AV_CODEC_ID_DSD_LSBF || dec_->codec_id == AV_CODEC_ID_DSD_MSBF || dec_->codec_id == AV_CODEC_ID_DSD_LSBF_PLANAR ||
	    dec_->codec_id == AV_CODEC_ID_DSD_MSBF_PLANAR) {
		const std::string_view container = fmt_->iformat && fmt_->iformat->name ? fmt_->iformat->name : "";
		name = container == "dsf" ? "DSF" : container == "iff" ? "DSDIFF" : "DSD";
	}
	std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::toupper(c); });
	codec_ = name;

	duration_ = fmt_->duration > 0 ? (double)fmt_->duration / AV_TIME_BASE
	          : (st->duration > 0 ? st->duration * av_q2d(st->time_base) : 0.0);
	// A station goes on for as long as one listens, and what FFmpeg makes of its first bytes is
	// no length of the music. A file on a web server says how long it is (the answer has a size).
	if (network && !(fmt_->pb && avio_size(fmt_->pb) > 0)) duration_ = 0;
	length_guessed_ = fmt_->duration_estimation_method == AVFMT_DURATION_FROM_BITRATE;
	length_named_ = !network && duration_ > 0 && !length_guessed_;
	info_.title = tag(st->metadata, fmt_->metadata, "title");
	info_.artist = tag(st->metadata, fmt_->metadata, "artist");
	if (info_.artist.empty()) info_.artist = tag(st->metadata, fmt_->metadata, "album_artist");
	info_.album = tag(st->metadata, fmt_->metadata, "album");
	info_.date = tag(st->metadata, fmt_->metadata, "date");
	info_.genre = tag(st->metadata, fmt_->metadata, "genre");
	info_.track_number = (unsigned)std::atoi(tag(st->metadata, fmt_->metadata, "track").c_str());
	if (info_.title.empty() && !network) info_.title = std::filesystem::path(path).stem().generic_string();
	// How loud it is, where a program wrote that into the tags: "-6.48 dB" and the highest sample
	// (ReplayGain), or in Opus files a count of 1/256 dB against a reference 5 dB lower (R 128).
	{
		LoudnessValues& l = info_.loudness;
		const auto read = [&](const char* gain_key, const char* peak_key, const char* r128_key, bool& has, double& gain, double& peak) {
			const std::string g = tag(st->metadata, fmt_->metadata, gain_key);
			size_t used = 0;
			const double db = parse_number(g, 0, &used);
			if (used > 0) {
				if (!believable_gain(db)) return;
				has = true;
				gain = db;
				peak = believable_peak(parse_number(tag(st->metadata, fmt_->metadata, peak_key)), db);
				return;
			}
			const std::string r = tag(st->metadata, fmt_->metadata, r128_key);
			const double steps = parse_number(r, 0, &used);
			if (used > 0 && believable_gain(steps / 256.0 + 5.0)) {
				has = true;
				gain = steps / 256.0 + 5.0;
			}
		};
		read("REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK", "R128_TRACK_GAIN", l.has_track, l.track_gain_db, l.track_peak);
		read("REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK", "R128_ALBUM_GAIN", l.has_album, l.album_gain_db, l.album_peak);
	}

	// Decode the first frame now, so format() reports what the stream really is.
	if (!network_) forget_read_errors(fmt_);
	try {
		if (!decode_more()) fail(broken_off_.empty() ? "no audio could be decoded" : broken_off_);
	} catch (const SourceError& e) {
		fail(e.what());
	}

	if (format_.kind == SampleKind::DSD) {
		if (codec_ != "DSF" && codec_ != "DSDIFF" && codec_ != "DSD") codec_ += " (DSD)";
	} else if (holds_dsd(dec_->codec_id, network ? std::string() : path)) {
		converted_from_dsd_ = true;
		codec_ += " (DSD converted to PCM)";
	}
	if (dvd) {
		// BitstreamSource opens a whole file. It cannot safely pass a slice of a DVD.
		return;
	}
	// A stream that a receiver decodes itself and can be handed as it is (bitstream.h). Whether
	// it carries objects is said by the container or found by the decoder in the first frame;
	// the decoder itself makes nothing of them.
	if (dec_->codec_id == AV_CODEC_ID_AC3 || dec_->codec_id == AV_CODEC_ID_EAC3) {
		coded_.coding = dec_->codec_id == AV_CODEC_ID_AC3 ? Coding::Ac3 : Coding::Eac3;
		coded_.rate = format_.rate;
		coded_.channels = format_.channels;
#ifdef AV_PROFILE_EAC3_DDP_ATMOS
		coded_.objects = dec_->profile == AV_PROFILE_EAC3_DDP_ATMOS || st->codecpar->profile == AV_PROFILE_EAC3_DDP_ATMOS;
#endif
	} else if (dec_->codec_id == AV_CODEC_ID_DTS) {
		// DTS with a core (DTS-HD is the core and what is added to it); not DTS Express, which
		// has none and so no way onto a digital output.
		const int profile = dec_->profile != AV_PROFILE_UNKNOWN ? dec_->profile : st->codecpar->profile;
		if (profile != AV_PROFILE_DTS_EXPRESS) {
			const bool hd = profile == AV_PROFILE_DTS_HD_HRA || profile == AV_PROFILE_DTS_HD_MA
#ifdef AV_PROFILE_DTS_HD_MA_X
			                || profile == AV_PROFILE_DTS_HD_MA_X || profile == AV_PROFILE_DTS_HD_MA_X_IMAX
#endif
			    ;
			coded_.coding = hd ? Coding::DtsHd : Coding::Dts;
			coded_.rate = format_.rate;
			coded_.channels = format_.channels;
#ifdef AV_PROFILE_DTS_HD_MA_X
			coded_.objects = profile == AV_PROFILE_DTS_HD_MA_X || profile == AV_PROFILE_DTS_HD_MA_X_IMAX;
#endif
		}
	}
	if (coded_.coding == Coding::Ac3 || coded_.coding == Coding::Eac3 || coded_.coding == Coding::Dts) {
		const unsigned tag = st->codecpar->codec_tag;
		coded_in_samples_ = fmt_->iformat && fmt_->iformat->name && std::string(fmt_->iformat->name) == "wav" && (tag == 1 || tag == 0xFFFE);
	}
	if (dec_->codec_id == AV_CODEC_ID_TRUEHD) {
		coded_.coding = Coding::TrueHd;
		coded_.rate = format_.rate;
		coded_.channels = format_.channels;
#ifdef AV_PROFILE_TRUEHD_ATMOS
		coded_.objects = dec_->profile == AV_PROFILE_TRUEHD_ATMOS || st->codecpar->profile == AV_PROFILE_TRUEHD_ATMOS;
#endif
	}
}

FfmpegSource::~FfmpegSource() { release(); }

std::string FfmpegSource::icy_headers() const {
	if (!network_ || !fmt_ || !fmt_->pb) return {};
	uint8_t* value = nullptr;
	if (av_opt_get(fmt_->pb, "icy_metadata_headers", AV_OPT_SEARCH_CHILDREN, &value) < 0 || !value) return {};
	std::string out = reinterpret_cast<const char*>(value);
	av_free(value);
	return out;
}

std::string FfmpegSource::icy_packet() const {
	if (!network_ || !fmt_ || !fmt_->pb) return {};
	uint8_t* value = nullptr;
	if (av_opt_get(fmt_->pb, "icy_metadata_packet", AV_OPT_SEARCH_CHILDREN, &value) < 0 || !value) return {};
	std::string out = reinterpret_cast<const char*>(value);
	av_free(value);
	return out;
}

void FfmpegSource::release() {
	if (changed_) av_frame_free(&changed_);
	if (frame_) av_frame_free(&frame_);
	if (next_) av_frame_free(&next_);
	if (pkt_) av_packet_free(&pkt_);
	if (dec_) avcodec_free_context(&dec_);
	if (fmt_) avformat_close_input(&fmt_);
}

// Convert one decoded frame to interleaved output samples and append to pending_.
void FfmpegSource::append(const AVFrame* f) {
	const auto fmt = (AVSampleFormat)f->format;
	const bool dsd = is_dsd_format(f->format);
	const int ch = f->ch_layout.nb_channels;
	const int n = f->nb_samples;
	// DSD frames count bytes: 8 one-bit samples each, so the DSD rate is 8 times the frame's rate.
	const int64_t rate = dsd ? (int64_t)f->sample_rate * 8 : f->sample_rate;
	if (!primed_) {
		// The container's header can disagree with the actual stream (common with damaged or
		// recovered MP3s); the first decoded frame is the truth, and nothing has been output yet.
		if (ch <= 0 || ch > 8 || rate <= 0) throw SourceError("decoder produced no usable audio");
		// (Every size from here on is worked out from it, a second's audio and more at once.)
		if (rate > (dsd ? kHighestDsd : kHighestRate)) throw SourceError("it says that it has " + std::to_string(rate) + " samples a second, which is no rate of music");
		format_.channels = (uint32_t)ch;
		format_.layout = layout_of(f->ch_layout);
		format_.rate = (uint32_t)rate;
		if (dsd) {
			format_.kind = SampleKind::DSD;
			format_.bits = 1;
		} else {
			format_.kind = SampleKind::PCM;
			const PcmFormat pf = out_format(fmt);
			if (pf != format_.pcm) {
				format_.pcm = pf;
				format_.bits = pf == PcmFormat::S16 ? 16 : 32;
			}
		}
		frame_format_ = f->format;
		primed_ = true;
	} else if (another_kind(f)) {
		// (decode_more() keeps such a frame for go_on(); this is a station's, whose reader ends at
		// a change of format and is connected anew.)
		throw AudioChanges("its audio changes its kind here (another rate or other channels), and from the network it is played up to here");
	}
	if (n <= 0) return;
	if (dsd) {
		// Already our layout: one byte per channel in turn, most significant bit first.
		const uint8_t* p = f->extended_data[0];
		pending_.insert(pending_.end(), p, p + (size_t)n * ch);
		return;
	}
	const bool planar = av_sample_fmt_is_planar(fmt);
	const size_t out_bps = format_.pcm == PcmFormat::S16 ? 2 : 4;
	const size_t base = pending_.size();
	pending_.resize(base + (size_t)n * ch * out_bps);
	uint8_t* out = pending_.data() + base;
	const int in_bps = av_get_bytes_per_sample(fmt);
	auto in_at = [&](int c, int i) -> const uint8_t* {
		return planar ? f->extended_data[c] + (size_t)i * in_bps : f->extended_data[0] + ((size_t)i * ch + c) * in_bps;
	};
	const AVSampleFormat packed = av_get_packed_sample_fmt(fmt);
	for (int i = 0; i < n; ++i) {
		for (int c = 0; c < ch; ++c, out += out_bps) {
			const uint8_t* p = in_at(c, i);
			switch (packed) {
			case AV_SAMPLE_FMT_U8: { int16_t v = (int16_t)((p[0] - 128) << 8); std::memcpy(out, &v, 2); break; }
			case AV_SAMPLE_FMT_S16:
			case AV_SAMPLE_FMT_S32: std::memcpy(out, p, out_bps); break;
			// (What is no number is silence: float_samples.h.)
			case AV_SAMPLE_FMT_FLT: { float v; std::memcpy(&v, p, 4); v = safe_sample(v); std::memcpy(out, &v, 4); break; }
			case AV_SAMPLE_FMT_S64: { int64_t v; std::memcpy(&v, p, 8); int32_t w = (int32_t)(v >> 32); std::memcpy(out, &w, 4); break; }
			case AV_SAMPLE_FMT_DBL: { double v; std::memcpy(&v, p, 8); float w = safe_sample(v); std::memcpy(out, &w, 4); break; }
			default: throw SourceError("unsupported sample format");
			}
		}
	}
}

bool FfmpegSource::another_kind(const AVFrame* f) const {
	const int64_t rate = is_dsd_format(f->format) ? (int64_t)f->sample_rate * 8 : f->sample_rate;
	// The sample format counts too: copying 16-bit samples as if they were 32-bit would be noise.
	return f->ch_layout.nb_channels != (int)format_.channels || rate != (int64_t)format_.rate || f->format != frame_format_;
}

bool FfmpegSource::go_on(double& from) {
	if (!changed_) return false;
	AVFrame* f = changed_;
	changed_ = nullptr;
	from = changed_at_;
	pending_.clear();
	pending_pos_ = 0;
	primed_ = false;                 // the format is this frame's
	try {
		append(f);
	} catch (...) {
		av_frame_free(&f);
		throw;
	}
	if (f->sample_rate > 0) clock_ = changed_at_ + (double)f->nb_samples / f->sample_rate;
	lately_refused_ = 0;
	av_frame_free(&f);
	return true;
}

void FfmpegSource::lose(int64_t frames, size_t before) {
	if (frames <= 0 || format_.kind != SampleKind::PCM) return;
	if (!lately_bad_) ++bad_frames_;         // (a frame FFmpeg's reader passed over by itself)
	if (frames > (int64_t)kMostLost * format_.rate) return;
	pending_.insert(pending_.begin() + (ptrdiff_t)before, (size_t)frames * format_.frame_bytes(), 0);
}

double FfmpegSource::tick() const { return tick_ > 0 ? tick_ : av_q2d(fmt_->streams[stream_]->time_base); }

namespace {
// The number a FLAC frame carries in its head: of the frame, or of its first sample where the blocks are
// of different lengths. False where these bytes are no frame.
bool flac_frame_number(const uint8_t* data, int size, uint64_t& number, bool& of_sample) {
	if (size < 6 || data[0] != 0xFF || (data[1] & 0xFE) != 0xF8) return false;
	of_sample = data[1] & 1;
	const uint8_t a = data[4];
	const int more = a < 0x80 ? 0 : a < 0xC0 ? -1 : a < 0xE0 ? 1 : a < 0xF0 ? 2 : a < 0xF8 ? 3 : a < 0xFC ? 4 : a < 0xFE ? 5 : a == 0xFE ? 6 : -1;
	if (more < 0 || 5 + more > size) return false;
	number = more == 0 ? a : more == 6 ? 0 : a & (0x3F >> more);
	for (int i = 0; i < more; ++i) {
		if ((data[5 + i] & 0xC0) != 0x80) return false;
		number = number << 6 | (data[5 + i] & 0x3F);
	}
	return true;
}
}  // namespace

// FFmpeg's reader of Ogg counts a packet's time back from the page it ends in, which after a jump came out up to
// half a second wrong for FLAC and nearly a second for Speex: here a frame of FLAC says itself where it belongs,
// and packets of Speex, which are all of one length, are counted.
void FfmpegSource::place_packet() {
	const AVStream* st = fmt_->streams[stream_];
	own_place_ = false;
	// (In a FLAC file of its own FFmpeg's reader knows them, but not that of the last one.)
	if (numbered_ || (counted_ && dec_->codec_id == AV_CODEC_ID_FLAC && pkt_->pts == AV_NOPTS_VALUE)) {
		uint64_t number = 0;
		bool of_sample = false;
		const int block = st->codecpar->extradata_size >= 2 ? st->codecpar->extradata[0] << 8 | st->codecpar->extradata[1] : 0;
		if (!flac_frame_number(pkt_->data, pkt_->size, number, of_sample) || (!of_sample && block <= 0)) return;
		pkt_->pts = pkt_->dts = (int64_t)(of_sample ? number : number * (uint64_t)block);
		own_place_ = true;
	} else if (stepped_) {
		pkt_->pts = pkt_->dts = packets_++ * step_;
	}
}

bool FfmpegSource::read_packet() {
	while (!packet_ready_ && !input_eof_) {
		if (av_read_frame(fmt_, pkt_) < 0) input_eof_ = true;
		else if (pkt_->stream_index == stream_) packet_ready_ = true;
		if (packet_ready_ && first_packet_ == INT64_MIN && pkt_->pts != AV_NOPTS_VALUE) first_packet_ = pkt_->pts;
		if (packet_ready_) place_packet();
		if (packet_ready_ && tick_ <= 0) tick_ = seconds_per_tick(fmt_, fmt_->streams[stream_], pkt_->duration);
		// A station that sends Ogg names its next song at the beginning of a stream of its own.
		if (AVStream* st = fmt_->streams[stream_]; network_ && !input_eof_ && (st->event_flags & AVSTREAM_EVENT_FLAG_METADATA_UPDATED)) {
			st->event_flags &= ~AVSTREAM_EVENT_FLAG_METADATA_UPDATED;
			info_.title = tag(st->metadata, nullptr, "title");
			info_.artist = tag(st->metadata, nullptr, "artist");
		}
		if (!packet_ready_ && !input_eof_) av_packet_unref(pkt_);
	}
	return packet_ready_;
}

int FfmpegSource::receive() {
	if (ahead_) {
		const int r = ahead_r_;
		ahead_ = false;
		if (r == 0) av_frame_move_ref(frame_, next_);
		return r;
	}
	const int r = avcodec_receive_frame(dec_, frame_);
	if (r != 0 || !counted_ || own_place_ || dec_->codec_id != AV_CODEC_ID_FLAC || frame_->best_effort_timestamp == AV_NOPTS_VALUE) return r;
	// Beside a damaged frame FFmpeg's reader hands over several frames as one, under the time of the last: then their
	// order places them, and the next that comes by itself says what was lost.
	if (!next_ && !(next_ = av_frame_alloc())) return r;
	ahead_r_ = avcodec_receive_frame(dec_, next_);
	ahead_ = true;
	if (ahead_r_ == 0 && next_->best_effort_timestamp == AV_NOPTS_VALUE) {
		unplaced_ = true;
		frame_->best_effort_timestamp = AV_NOPTS_VALUE;
	}
	return r;
}

bool FfmpegSource::decode_more() {
	// After a change to another kind of audio nothing more comes until go_on().
	if (changed_) return false;
	// Errors in a row without a new packet going in: a decoder that keeps failing on the same input.
	unsigned stuck = 0;
	for (;;) {
		int r = receive();
		if (r == 0) {
			// FFmpeg's decoders of MPEG audio label the first frame after a change of rate with the
			// rate before it (the frame's buffer is taken before they set the new rate); by the time
			// the frame is handed out the context has its own. (Seen with MP2 and MP3, FFmpeg 9.1.)
			const AVCodecID id = dec_->codec_id;
			if ((id == AV_CODEC_ID_MP1 || id == AV_CODEC_ID_MP2 || id == AV_CODEC_ID_MP3 || id == AV_CODEC_ID_MP3ADU || id == AV_CODEC_ID_MP3ON4) && dec_->sample_rate > 0)
				frame_->sample_rate = dec_->sample_rate;
			// Older FFmpeg returns a whole final AAC block even when MP4 says
			// only part of it is music. Trim only when the block and the stream
			// agree on the end to the sample. Never infer padding from silence.
			if (id == AV_CODEC_ID_AAC && !network_ && fmt_->iformat && fmt_->iformat->name &&
			    std::string_view(fmt_->iformat->name).starts_with("mov,")) {
				const AVStream* st = fmt_->streams[stream_];
#if LIBAVUTIL_VERSION_MAJOR >= 58
				const int64_t length = frame_->duration;
#else
				const int64_t length = frame_->pkt_duration;
#endif
				if (length > 0 && length < frame_->nb_samples && st->time_base.num == 1 && st->time_base.den == frame_->sample_rate &&
				    st->start_time == 0 && st->duration >= length && frame_->pts == st->duration - length)
					frame_->nb_samples = (int)length;
			}
			if (origin_ == INT64_MIN) {
				const AVStream* st = fmt_->streams[stream_];
				origin_ = frame_->best_effort_timestamp != AV_NOPTS_VALUE ? frame_->best_effort_timestamp
				        : st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
				// A file of a known length that begins a little into it has lost its first frames.
				if (counted_ && origin_ > 0 && st->duration > origin_ && origin_ <= kMostLost * st->time_base.den) origin_ = 0;
			}
			// After a seek: where does this frame start, and how much of it lies before the place asked for?
			int64_t drop = 0;
			if (skipping_) {
				// A frame without a time of its own (the last, shorter block of a FLAC file is one)
				// starts where the one before it ended.
				const double unit = tick();
				int64_t pts = frame_->best_effort_timestamp;
				if (pts == AV_NOPTS_VALUE && next_time_ != INT64_MIN) pts = next_time_;
				if (pts == AV_NOPTS_VALUE && unplaced_) {
					av_frame_unref(frame_);      // (where it lies is not known: the next one's place is)
					lately_bad_ = true;
					continue;
				}
				if (pts == AV_NOPTS_VALUE || frame_->sample_rate <= 0 || unit <= 0) {
					skipping_ = false;       // the file does not say where we are: play from here
				} else {
					next_time_ = pts + (int64_t)std::llround((double)frame_->nb_samples / frame_->sample_rate / unit);
					const double early = (double)(skip_to_ - pts) * unit;
					drop = std::max<int64_t>(0, std::llround(early * frame_->sample_rate));
					if (drop < frame_->nb_samples) skipping_ = false;
				}
			}
			if (drop >= frame_->nb_samples && frame_->nb_samples > 0) {
				av_frame_unref(frame_);      // all of it lies before the place: on to the next one
				continue;
			}
			// Where it begins, from its own time or else from the end of the one before.
			const double unit = tick();
			const int64_t pts = frame_->best_effort_timestamp;
			double at = pts != AV_NOPTS_VALUE && unit > 0 ? (double)(pts - origin_) * unit + (double)drop / std::max(1, frame_->sample_rate) : clock_;
			if (counted_ && pts == AV_NOPTS_VALUE && !unplaced_ && clock_ >= 0) {
				// One without a time of its own follows the one before, unless something was lost between the two: then it lies
				// nobody knows where, and is lost too, rather than played at a wrong place.
				if (lately_bad_ && primed_) {
					av_frame_unref(frame_);
					continue;
				}
			}
			if (reprime_) {
				// The first frame kept after a seek: the audio from there on is of its kind (a jump
				// into the part of a recording after a change of rate).
				reprime_ = false;
				if (primed_ && !network_ && another_kind(frame_)) primed_ = false;
			} else if (primed_ && !network_ && another_kind(frame_)) {
				// Another kind of audio from here on (a recording that changes its rate): what came
				// before ends here, and go_on() takes this frame up as the first of the rest. Where
				// it is not known where it begins, the track ends here, as it did before.
				if (!(at >= 0)) throw SourceError("stream changed format mid-track, at a place it does not say");
				changed_ = av_frame_alloc();
				if (!changed_) throw SourceError("out of memory");
				av_frame_move_ref(changed_, frame_);
				changed_at_ = at;
				return false;
			}
			const size_t before = pending_.size();
			append(frame_);
			// Frames that were lost before this one: silence as long as they were, so that what follows keeps its place.
			if (counted_ && at >= 0 && clock_ >= 0) lose((int64_t)std::llround((at - clock_) * frame_->sample_rate), before);
			lately_bad_ = false;
			lately_refused_ = 0;
			if (at >= 0 && frame_->sample_rate > 0) clock_ = at + (double)(frame_->nb_samples - drop) / frame_->sample_rate;
			if (drop > 0) {
				const size_t bytes = std::min((size_t)drop * format_.frame_bytes(), pending_.size() - before);
				pending_.erase(pending_.begin() + (ptrdiff_t)before, pending_.begin() + (ptrdiff_t)(before + bytes));
			}
			av_frame_unref(frame_);
			return true;
		}
		if (r == AVERROR_EOF) {
			// Not the file's end but a place where it could not be read: read() says so once what came before is
			// given. (A connection that breaks is the station's source's to mend: radio.cpp.)
			if (!network_) broken_off_ = why_not_read_on(fmt_);
			if (!broken_off_.empty()) return false;
			// The last frames were damaged, or are not there (a file cut off, a copy that was not finished): silence to the
			// end the file names.
			if (!counted_ || !primed_ || format_.rate == 0 || std::llround((duration_ - clock_) * format_.rate) <= 0) return false;
			lately_bad_ = skipping_ = false;
			const size_t before = pending_.size();
			lose((int64_t)std::llround((duration_ - clock_) * format_.rate), before);
			if (pending_.size() == before) return false;
			lately_refused_ = 0;
			clock_ = duration_;
			return true;
		}
		if (r != AVERROR(EAGAIN)) {
			// A damaged frame: skip it and carry on, as other players do. Give up only if nothing decodes.
			++bad_frames_;
			++lately_refused_;
			lately_bad_ = true;
			if (bad_frames_ > 2000 && !primed_) throw SourceError("decoding failed: " + av_err(r));
			if (++stuck > 64) {
				if (!primed_) throw SourceError("decoding failed: " + av_err(r));
				return false;   // end the track here instead of spinning forever
			}
			continue;
		}
		if (input_eof_) {
			if (sent_flush_) return false;
			avcodec_send_packet(dec_, nullptr);   // drain the decoder
			sent_flush_ = true;
			continue;
		}
		if (!read_packet()) continue;
		packet_ready_ = unplaced_ = false;
		// A corrupt packet is skipped (like other players do), not fatal.
		if (avcodec_send_packet(dec_, pkt_) < 0) {
			++bad_frames_;
			++lately_refused_;
			lately_bad_ = true;
		}
		stuck = 0;
		av_packet_unref(pkt_);
	}
}

size_t FfmpegSource::read(uint8_t* dst, size_t max_bytes) {
	const size_t fb = format_.frame_bytes();
	max_bytes -= max_bytes % fb;
	size_t out = 0;
	while (out < max_bytes) {
		if (pending_pos_ >= pending_.size()) {
			pending_.clear();
			pending_pos_ = 0;
			if (!decode_more()) {
				if (out == 0 && !broken_off_.empty()) throw SourceError(broken_off_);
				break;
			}
			continue;
		}
		size_t n = std::min(pending_.size() - pending_pos_, max_bytes - out);
		std::memcpy(dst + out, pending_.data() + pending_pos_, n);
		pending_pos_ += n;
		out += n;
	}
	return out;
}

size_t FfmpegSource::read_some(uint8_t* dst, size_t max_bytes) {
	const size_t fb = format_.frame_bytes();
	max_bytes -= max_bytes % fb;
	if (pending_pos_ >= pending_.size()) {
		pending_.clear();
		pending_pos_ = 0;
		while (pending_.empty())
			if (!decode_more()) return 0;
	}
	const size_t n = std::min(pending_.size() - pending_pos_, max_bytes);
	std::memcpy(dst, pending_.data() + pending_pos_, n);
	pending_pos_ += n;
	return n;
}

// To the sample asked for. The file can only be entered at the start of a packet, and many decoders
// (MP3, AAC, Vorbis, Opus, WMA) build each block on the one before, so their first output after a
// jump is not right yet. So decoding starts a little before the place, and what comes out before it
// is thrown away (see decode_more()).
bool FfmpegSource::lossy() const {
	if (format_.kind != SampleKind::PCM || format_.pcm != PcmFormat::F32 || converted_from_dsd_) return false;
	const AVCodecDescriptor* kind = avcodec_descriptor_get(dec_->codec_id);
	if (!kind || !(kind->props & AV_CODEC_PROP_LOSSY)) return false;
	// (Of those that can be either, WavPack hands out the fractions it was given; DTS decodes its
	// lossy core into fractions and its whole into whole numbers.)
	return !(kind->props & AV_CODEC_PROP_LOSSLESS) || dec_->codec_id == AV_CODEC_ID_DTS;
}

bool FfmpegSource::can_seek() const {
	if (!network_) return true;
	// A station is heard as it comes; a file on a web server can be jumped in where the server
	// takes ranges (FFmpeg asks for the bytes from the place on).
	return duration_ > 0 && fmt_ && fmt_->pb && (fmt_->pb->seekable & AVIO_SEEKABLE_NORMAL);
}

// Some decoders keep something of what they decoded when they are told to forget it (Speex, G.722, AMR), and give the
// file's beginning otherwise than a new one does; anywhere else the run-up makes good for that.
void FfmpegSource::begin_anew() {
	if (const AVCodecDescriptor* kind = avcodec_descriptor_get(dec_->codec_id); !kind || !(kind->props & AV_CODEC_PROP_LOSSY)) return;
	const AVStream* st = fmt_->streams[stream_];
	AVCodecContext* fresh = avcodec_alloc_context3(dec_->codec);
	if (!fresh) return;
	bool good = avcodec_parameters_to_context(fresh, st->codecpar) >= 0;
	fresh->pkt_timebase = st->time_base;
	fresh->request_sample_fmt = dec_->request_sample_fmt;
	fresh->err_recognition = dec_->err_recognition;
	good = good && avcodec_open2(fresh, dec_->codec, nullptr) >= 0;
	if (good) std::swap(dec_, fresh);
	avcodec_free_context(&fresh);
}

bool FfmpegSource::seek(double seconds) {
	if (!can_seek()) return false;
	AVStream* st = fmt_->streams[stream_];
	if (seconds < 0) seconds = 0;
	const double unit = tick();
	const int64_t first = origin_ != INT64_MIN ? origin_ : st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
	// A tenth of a second of run-up, or four of the decoder's blocks, or what the codec asks for.
	double run_up = 0.1;
	const int rate = st->codecpar->sample_rate;
	if (rate > 0) run_up = std::max({run_up, (double)st->codecpar->seek_preroll / rate, 4.0 * dec_->frame_size / rate});
	// (An MP3's frame may hold its sound in the 511 bytes before it, heads not counted: a few frames of music, and most of
	// two seconds of talk at 8 kbit/s.)
	if (dec_->codec_id == AV_CODEC_ID_MP3) run_up = std::max(run_up, st->codecpar->bit_rate >= 48000 ? 0.5 : 2.5);
	const int64_t target = first + (int64_t)std::llround(seconds / unit);
	// Not held at the file's first time: packets that only prime the decoder lie before it.
	int64_t from = target - (int64_t)std::llround(run_up / unit);
	// (Where the reader's times are wrong after a jump, a second earlier: read_packet knows the right ones.
	// Speex, whose packets are counted, from the beginning: that is reading, not decoding.)
	if (numbered_) from -= (int64_t)std::llround(1.0 / unit);
	if (stepped_) from = first;
	if (av_seek_frame(fmt_, stream_, from, AVSEEK_FLAG_BACKWARD) < 0 &&
	    (first_packet_ == INT64_MIN || first_packet_ >= first || av_seek_frame(fmt_, stream_, first_packet_, AVSEEK_FLAG_BACKWARD) < 0) &&
	    av_seek_frame(fmt_, stream_, std::min(first, target), AVSEEK_FLAG_BACKWARD) < 0)
		return false;
	avcodec_flush_buffers(dec_);
	if (from <= first) begin_anew();
	if (next_) av_frame_unref(next_);
	if (packet_ready_) av_packet_unref(pkt_);
	bad_frames_ -= behind_the_end();
	lately_refused_ = 0;
	ahead_ = unplaced_ = lately_bad_ = packet_ready_ = false;
	skipping_ = true;
	skip_to_ = target;
	next_time_ = INT64_MIN;
	pending_.clear();
	pending_pos_ = 0;
	input_eof_ = false;
	sent_flush_ = false;
	broken_off_.clear();
	if (!network_) forget_read_errors(fmt_);
	packets_ = 0;
	if (numbered_) {
		// Behind the place all the same (its pages are long): from the beginning.
		if (read_packet() && pkt_->pts > target - (int64_t)std::llround(run_up / unit) && pkt_->pts > first) {
			av_packet_unref(pkt_);
			packet_ready_ = false;
			if (av_seek_frame(fmt_, stream_, first, AVSEEK_FLAG_BACKWARD) < 0) return false;
		}
	} else if (stepped_) {
		// (A second before the place, for a decoder that goes by what came before.)
		while (read_packet() && pkt_->pts + step_ < target - (int64_t)std::llround(1.0 / unit)) {
			av_packet_unref(pkt_);
			packet_ready_ = false;
		}
	}
	if (changed_) av_frame_free(&changed_);
	clock_ = seconds;
	// The first frame from the place on, now, so that format() says what the audio is there (the
	// part of a recording after a change of rate is of another kind than its beginning).
	reprime_ = true;
	try {
		decode_more();
	} catch (const std::exception&) {
		// What could not be decoded there is passed over: the reading goes on behind it.
	}
	reprime_ = false;
	return true;
}

}  // namespace arietta
