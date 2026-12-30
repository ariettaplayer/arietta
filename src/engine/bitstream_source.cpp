// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/bitstream_source.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "engine/bitstream.h"
#include "engine/carried.h"
#include "engine/cd_drive.h"
#include "engine/ffmpeg_errors.h"
#include "engine/ffmpeg_source.h"
#include "engine/raw_ticks.h"

namespace arietta {

namespace {

class BitstreamSource final : public Source {
public:
	BitstreamSource(const std::string& path, const Source& decoded, Coding as, double from, double to) : packer_(as), from_(std::max(0.0, from)) {
		const CodedStream coded = decoded.coded_stream();
		// The core of DTS-HD is DTS without objects; anything else is handed over as it is.
		const bool whole = as == coded.coding;
		const bool core = coded.coding == Coding::DtsHd && as == Coding::Dts;
		format_ = coded_format(as, coded.rate, coded.channels, whole && coded.objects);
		if (coded.coding == Coding::None || (!whole && !core) || format_.channels == 0) throw SourceError("this audio cannot be handed over as a stream: " + path);
		info_ = decoded.info();
		codec_ = decoded.codec();
		duration_ = decoded.duration();
		// As the decoding reader opens it: local files only (ffmpeg_source.cpp says why).
		static const bool chatty = std::getenv("ARIETTA_FFMPEG_LOG") != nullptr;
		av_log_set_level(chatty ? AV_LOG_WARNING : AV_LOG_QUIET);
		const std::string url = "file:" + path;
		AVDictionary* options = nullptr;
		av_dict_set(&options, "protocol_whitelist", "file", 0);
		int r = avformat_open_input(&fmt_, url.c_str(), nullptr, &options);
		av_dict_free(&options);
		if (r < 0) throw SourceError("cannot open " + path + ": " + av_err(r));
		const auto fail = [&](const std::string& why) {
			release();
			throw SourceError(why + ": " + path);
		};
		if ((r = avformat_find_stream_info(fmt_, nullptr)) < 0) fail("cannot read stream info (" + av_err(r) + ")");
		stream_ = audio_stream(fmt_, nullptr);
		if (stream_ < 0) fail("no audio stream");
		const AVCodecID id = fmt_->streams[stream_]->codecpar->codec_id;
		const AVCodecID wanted = as == Coding::Ac3 ? AV_CODEC_ID_AC3 : as == Coding::Eac3 ? AV_CODEC_ID_EAC3 : as == Coding::TrueHd ? AV_CODEC_ID_TRUEHD : AV_CODEC_ID_DTS;
		if (id != wanted) fail("the audio is not the stream it was taken for");
		pkt_ = av_packet_alloc();
		if (!pkt_) fail("out of memory");
		// A track of a cue sheet: the frames that begin in it (a frame on the line between two
		// tracks is the one's it begins in, so the tracks one after the other are the file).
		const AVStream* st = fmt_->streams[stream_];
		const int64_t first = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
		// What a tick of its times lasts is told by the first frame's length, where the reader rounds it.
		const bool rounds = rounds_its_ticks(fmt_);
		while (rounds && av_read_frame(fmt_, pkt_) >= 0) {
			const bool ours = pkt_->stream_index == stream_;
			const int64_t ticks = pkt_->duration;
			av_packet_unref(pkt_);
			if (!ours) continue;
			tick_ = seconds_per_tick(fmt_, st, ticks);
			break;
		}
		if (tick_ <= 0) tick_ = av_q2d(st->time_base);
		if (rounds && av_seek_frame(fmt_, stream_, first, AVSEEK_FLAG_BACKWARD) < 0 && av_seek_frame(fmt_, stream_, 0, AVSEEK_FLAG_BYTE) < 0) fail("the beginning cannot be reached");
		if (from_ > 0) {
			begins_ = first + (int64_t)std::llround(from_ / tick_);
			if (!seek(0)) fail("the beginning of the track cannot be reached");
		}
		if (to > from_) ends_ = first + (int64_t)std::llround(to / tick_);
		// The first bursts are made now: a stream whose frames say another rate than the decoder
		// did (the core of DTS of 96 kHz, which is at 48), or of which nothing can be carried, is
		// decoded instead of going out wrong.
		forget_read_errors(fmt_);
		uint8_t none[1];
		try {
			read(none, 0);
		} catch (const SourceError& e) {
			fail(e.what());
		}
		if (pending_.empty()) fail("no frame of the stream could be carried");
		if (coded_format(as, packer_.audio_rate(), coded.channels, false).rate != format_.rate) fail("the frames of the stream are of another rate than its description");
	}
	~BitstreamSource() override { release(); }

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	uint64_t damaged_frames() const override { return packer_.passed_over(); }

	size_t read(uint8_t* dst, size_t max_bytes) override {
		const size_t frame = format_.frame_bytes();
		max_bytes -= max_bytes % frame;
		if (max_bytes == 0 && pending_.size() > at_) return 0;
		while (pending_.size() - at_ == 0 && !ended_) {
			pending_.clear();
			at_ = 0;
			const int r = av_read_frame(fmt_, pkt_);
			if (r < 0) {
				// The end of the file (or of what can be read of it): the last unit, if it is whole.
				broken_off_ = why_not_read_on(fmt_);
				packer_.finish(pending_);
				ended_ = true;
				break;
			}
			if (pkt_->stream_index == stream_ && pkt_->size > 0) {
				if (ends_ != AV_NOPTS_VALUE && pkt_->pts != AV_NOPTS_VALUE && pkt_->pts >= ends_) {
					av_packet_unref(pkt_);     // the next track's
					packer_.finish(pending_);
					ended_ = true;
					break;
				}
				// After a jump the reader lands before the place asked for: what ends before it is left out.
				const bool before = (skip_until_ != AV_NOPTS_VALUE && pkt_->pts != AV_NOPTS_VALUE && pkt_->pts + std::max<int64_t>(pkt_->duration, 0) <= skip_until_) ||
				                    (begins_ != AV_NOPTS_VALUE && pkt_->pts != AV_NOPTS_VALUE && pkt_->pts < begins_);
				if (!before) {
					skip_until_ = AV_NOPTS_VALUE;
					put(pkt_->data, (size_t)pkt_->size);
				}
			}
			av_packet_unref(pkt_);
		}
		if (pending_.size() == at_ && !broken_off_.empty()) throw SourceError(broken_off_);
		const size_t n = std::min(max_bytes, pending_.size() - at_);
		std::memcpy(dst, pending_.data() + at_, n);
		at_ += n;
		return n;
	}

	bool seek(double seconds) override {
		const AVStream* st = fmt_->streams[stream_];
		const int64_t first = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
		const int64_t to = first + (int64_t)((from_ + std::max(0.0, seconds)) / tick_ + 0.5);
		if (av_seek_frame(fmt_, stream_, to, AVSEEK_FLAG_BACKWARD) < 0) return false;
		packer_.reset();
		pending_.clear();
		at_ = 0;
		ended_ = false;
		broken_off_.clear();
		forget_read_errors(fmt_);
		skip_until_ = to;
		if (words14_) words14_->reset();
		return true;
	}

private:
	// DTS in 14-bit words (FFmpeg's reader of DTS CDs' WAV files hands them out so) is made into
	// the 16-bit form first, which is what a burst carries.
	void put(const uint8_t* data, size_t size) {
		if (!checked_14bit_ && size >= 6) {
			checked_14bit_ = true;
			const auto le = [&](size_t i) { return (uint16_t)(data[i] | data[i + 1] << 8); };
			const auto turn = [](uint16_t w) { return (uint16_t)(w << 8 | w >> 8); };
			const uint16_t a = le(0), b = le(2);
			const bool plain = (a & 0x3FFF) == 0x1FFF && (b & 0x3FFF) == 0x2800;
			const bool turned = (turn(a) & 0x3FFF) == 0x1FFF && (turn(b) & 0x3FFF) == 0x2800;
			if (plain || turned) words14_ = std::make_unique<Uncarrier>(Carried{Carriage::Dts14, turned, Coding::Dts, 0});
		}
		if (!words14_) return packer_.put(data, size, pending_);
		std::vector<int16_t> s(size / 2);
		for (size_t i = 0; i < s.size(); ++i) s[i] = (int16_t)(uint16_t)(data[2 * i] | data[2 * i + 1] << 8);
		std::vector<uint8_t> stream;
		words14_->put(s.data(), s.size(), stream);
		packer_.put(stream.data(), stream.size(), pending_);
	}

	void release() {
		if (pkt_) av_packet_free(&pkt_);
		if (fmt_) avformat_close_input(&fmt_);
	}

	AVFormatContext* fmt_ = nullptr;
	AVPacket* pkt_ = nullptr;
	int stream_ = -1;
	AudioFormat format_;
	TrackInfo info_;
	std::string codec_;
	double duration_ = 0;
	BurstPacker packer_;
	std::vector<uint8_t> pending_;     // bursts made and not yet handed on
	size_t at_ = 0;
	bool ended_ = false;
	std::string broken_off_;           // why the file could not be read to its end
	int64_t skip_until_ = AV_NOPTS_VALUE;
	bool checked_14bit_ = false;
	std::unique_ptr<Uncarrier> words14_;
	double from_ = 0;
	double tick_ = 0;              // seconds a tick of the stream's times lasts (raw_ticks.h)
	int64_t begins_ = AV_NOPTS_VALUE, ends_ = AV_NOPTS_VALUE;   // a track of a cue sheet, in the stream's time
};

// The samples of a file as they stand, for a stream carried in them.
std::unique_ptr<Source> samples_of(const std::string& path) {
	auto file = std::make_unique<FfmpegSource>(path);
	if (file->coded_in_samples())
		if (std::unique_ptr<Source> samples = wav_samples(path, *file)) return samples;
	return file;
}

}  // namespace

std::unique_ptr<Source> open_bitstream(const TrackRef& ref, const Source& decoded, Coding as) {
	// A DTS CD in a drive: its samples, read again, laid into bursts.
	if (is_cd_path(ref.path)) {
		if (!decoded.coded_stream().carried) throw SourceError("a track of a CD holds no stream to hand over: " + ref.label());
		return carried_bursts(open_cd_track(ref), decoded, as == Coding::None ? decoded.coded_stream().coding : as);
	}
	if (ref.subtrack >= 0 && ref.from <= 0 && ref.to <= 0) throw SourceError("a track of a disc image cannot be handed over as a stream: " + ref.path);
	const Coding coding = as == Coding::None ? decoded.coded_stream().coding : as;
	// A stream in the samples of a PCM file: read from those samples.
	if (decoded.coded_stream().carried) return carried_bursts(samples_of(ref.path), decoded, coding, ref.from, ref.to);
	return std::make_unique<BitstreamSource>(ref.path, decoded, coding, ref.from, ref.to);
}

}  // namespace arietta
