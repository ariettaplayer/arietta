// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/carried.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "engine/bitstream.h"
#include "engine/float_samples.h"
#include "engine/ffmpeg_source.h"   // layout_of
#include "engine/file_seek.h"

namespace arietta {

namespace {

constexpr double kLookSeconds = 2.0;         // how much of a source is looked at for a stream in it,
constexpr double kLookAtMost = 12.0;         // from the first sound on (digital silence may come first)
constexpr size_t kFramesNeeded = 3;          // frames one after the other that make it certain
constexpr size_t kChunk = 64 * 1024;         // bytes of PCM read at a time
constexpr int64_t kLongestFrame = 16384;     // frames of the PCM the longest frame or burst may span
constexpr double kRunUp = 0.1;               // seconds decoded before the place of a jump

uint16_t turn(uint16_t w) { return (uint16_t)(w << 8 | w >> 8); }

// 14-bit words into bytes: the words' low 14 bits one after the other, `bytes` of them.
void repack14(const uint16_t* words, size_t count, uint8_t* out, size_t bytes) {
	uint32_t acc = 0;
	unsigned bits = 0;
	size_t made = 0;
	for (size_t i = 0; i < count && made < bytes; ++i) {
		acc = acc << 14 | (words[i] & 0x3FFFu);
		bits += 14;
		while (bits >= 8 && made < bytes) {
			out[made++] = (uint8_t)(acc >> (bits - 8));
			bits -= 8;
		}
		acc &= (1u << bits) - 1;
	}
	std::fill(out + made, out + bytes, 0);
}

bool dts14_sync(const uint16_t* w) { return (w[0] & 0x3FFF) == 0x1FFF && (w[1] & 0x3FFF) == 0x2800 && (w[2] & 0x3FF0) == 0x07F0; }

unsigned burst_kind(Coding coding, unsigned type) {
	if (coding == Coding::Ac3) return type == 0x01;
	if (coding == Coding::Dts) return type == 0x0B || type == 0x0C || type == 0x0D;
	return 0;
}

// How many frames one after the other the coded stream `s` begins with (zeros between frames
// allowed, as some streams are padded), all of the rate `pcm_rate`.
size_t frames_in(const std::vector<uint8_t>& s, Coding coding, uint32_t pcm_rate) {
	for (size_t start = 0; start + 10 <= s.size(); ++start) {
		size_t at = start, n = 0;
		while (at + 10 <= s.size()) {
			size_t bytes = 0;
			if (coding == Coding::Dts) {
				const DtsFrame f = dts_frame(s.data() + at, s.size() - at);
				if (!f.valid || f.swapped || f.rate != pcm_rate) break;
				bytes = f.bytes;
			} else {
				const DolbyFrame f = dolby_frame(s.data() + at, s.size() - at);
				if (!f.valid || f.plus || f.rate != pcm_rate) break;
				bytes = f.bytes;
			}
			if (bytes > s.size() - at) break;
			at += bytes;
			++n;
			for (size_t zeros = 0; at < s.size() && s[at] == 0 && zeros < 4096; ++zeros) ++at;
		}
		if (n > 0) return n;       // the first place a frame begins decides
	}
	return 0;
}

// The first bytes of a source, read before it is known what it is. A fault in reading them is
// kept and raised where it was met, so that a damaged file plays as far as it did before.
struct Head {
	std::vector<uint8_t> bytes;
	std::exception_ptr fault;
};

Head read_head(Source& src) {
	const AudioFormat& f = src.format();
	const size_t want = (size_t)(f.rate * kLookSeconds) * f.frame_bytes();
	const size_t most = (size_t)(f.rate * kLookAtMost) * f.frame_bytes();
	Head head;
	size_t got = 0, sound = SIZE_MAX;              // where the first byte that is not zero lies
	try {
		while (got < most && (sound == SIZE_MAX || got < sound + want)) {
			head.bytes.resize(std::min(most, got + kChunk));
			const size_t n = src.read(head.bytes.data() + got, head.bytes.size() - got);
			if (n == 0) break;
			for (size_t i = got; i < got + n && sound == SIZE_MAX; ++i)
				if (head.bytes[i] != 0) sound = i;
			got += n;
		}
	} catch (...) {
		head.fault = std::current_exception();
	}
	head.bytes.resize(got);
	return head;
}

std::vector<int16_t> samples_of(const std::vector<uint8_t>& bytes) {
	std::vector<int16_t> s(bytes.size() / 2);
	std::memcpy(s.data(), bytes.data(), s.size() * 2);     // as the source gives them: in the machine's order
	return s;
}

// Reads a source, the bytes looked at first. (Shared by the three sources below.)
class HeadFirst {
public:
	HeadFirst(Source& src, Head head) : src_(src), head_(std::move(head)) {}
	// The next bytes, empty at the end.
	void next(std::vector<uint8_t>& out) {
		if (!head_.bytes.empty()) {
			out.swap(head_.bytes);
			head_.bytes.clear();
			return;
		}
		if (head_.fault) {
			const std::exception_ptr fault = head_.fault;
			head_.fault = nullptr;
			std::rethrow_exception(fault);
		}
		out.resize(kChunk);
		out.resize(src_.read(out.data(), out.size()));
		// A stream carried in the samples cannot follow them into another kind of audio.
		if (out.empty() && src_.again()) throw SourceError("its samples change their kind in the middle (another rate or other channels), and what they carry ends there");
	}
	size_t read(uint8_t* dst, size_t max) {
		if (head_.bytes.empty()) {
			if (head_.fault) next(spare_);
			return src_.read(dst, max);
		}
		const size_t n = std::min(max, head_.bytes.size() - at_);
		std::memcpy(dst, head_.bytes.data() + at_, n);
		at_ += n;
		if (at_ < head_.bytes.size()) return n;
		head_.bytes.clear();
		at_ = 0;
		// On from the source, so that a read is as full as the source's own would be.
		if (n == max || head_.fault) return n;
		return n + src_.read(dst + n, max - n);
	}
	void forget() {
		head_ = Head{};
		at_ = 0;
	}

private:
	Source& src_;
	Head head_;
	size_t at_ = 0;
	std::vector<uint8_t> spare_;
};

// A source that carries nothing: handed on as it came, the bytes looked at included.
class AsItCame final : public Source {
public:
	AsItCame(std::unique_ptr<Source> pcm, Head head) : pcm_(std::move(pcm)), in_(*pcm_, std::move(head)) {}
	const AudioFormat& format() const override { return pcm_->format(); }
	std::string codec() const override { return pcm_->codec(); }
	bool lossy() const override { return pcm_->lossy(); }
	const TrackInfo& info() const override { return pcm_->info(); }
	double duration() const override { return pcm_->duration(); }
	size_t read(uint8_t* dst, size_t max_bytes) override {
		const size_t frame = pcm_->format().frame_bytes();
		return in_.read(dst, max_bytes - max_bytes % frame);
	}
	bool seek(double seconds) override {
		in_.forget();
		return pcm_->seek(seconds);
	}
	uint64_t damaged_frames() const override { return pcm_->damaged_frames(); }
	bool converted_from_dsd() const override { return pcm_->converted_from_dsd(); }
	CodedStream coded_stream() const override { return pcm_->coded_stream(); }
	bool again() const override { return pcm_->again(); }
	bool go_on(double& from) override { return pcm_->go_on(from); }

private:
	std::unique_ptr<Source> pcm_;
	HeadFirst in_;
};

// The coded stream a source carries, decoded by FFmpeg's decoder of it.
class Decoded final : public Source {
public:
	Decoded(std::unique_ptr<Source> pcm, const Carried& carried, Head head) : pcm_(std::move(pcm)), c_(carried), un_(carried), in_(*pcm_, std::move(head)) {
		info_ = pcm_->info();
		duration_ = pcm_->duration();
		codec_ = std::string(coding_name(c_.coding)) + " in " + pcm_->codec();
		id_ = c_.coding == Coding::Ac3 ? AV_CODEC_ID_AC3 : AV_CODEC_ID_DTS;
		const AVCodec* codec = avcodec_find_decoder((AVCodecID)id_);
		dec_ = codec ? avcodec_alloc_context3(codec) : nullptr;
		parser_ = av_parser_init((AVCodecID)id_);
		pkt_ = av_packet_alloc();
		frame_ = av_frame_alloc();
		if (!dec_ || !parser_ || !pkt_ || !frame_ || avcodec_open2(dec_, codec, nullptr) < 0) {
			release();
			throw SourceError("this file carries " + std::string(coding_name(c_.coding)) + " in its samples, which cannot be decoded here");
		}
		// The format is the first decoded frame's. Where the first frame begins later than the
		// file (the pause before a track, a track cut out of a disc in the middle of a frame), as
		// much silence goes before it, so that every sound is at its own time.
		try {
			while (!primed_ && !ended_) more();
		} catch (...) {
			release();
			throw;
		}
		if (!primed_) {
			release();
			throw SourceError("this file carries " + std::string(coding_name(c_.coding)) + " in its samples, and no frame of it could be decoded");
		}
	}
	~Decoded() override { release(); }

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	bool lossy() const override { return format_.kind == SampleKind::PCM && format_.pcm == PcmFormat::F32; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	uint64_t damaged_frames() const override { return bad_ + un_.passed_over(); }
	CodedStream coded_stream() const override { return {c_.coding, format_.rate, format_.channels, false, true}; }

	size_t read(uint8_t* dst, size_t max_bytes) override {
		max_bytes -= max_bytes % format_.frame_bytes();
		// What was given is let go of: an album in one file, all of it kept, came to a gigabyte.
		if (at_ > 0) {
			pending_.erase(pending_.begin(), pending_.begin() + (ptrdiff_t)at_);
			at_ = 0;
		}
		while (pending_.size() - at_ < max_bytes && !ended_) more();
		const size_t n = std::min(max_bytes, pending_.size() - at_);
		std::memcpy(dst, pending_.data() + at_, n);
		at_ += n;
		if (at_ == pending_.size()) {
			pending_.clear();
			at_ = 0;
		}
		return n;
	}

	// To the sample: decoded from a run-up before the place (frames last 11.6 to 32 ms, and the
	// decoder needs one to be itself again), what comes before the place is left out.
	bool seek(double seconds) override {
		const double rate = pcm_->format().rate;
		target_ = std::llround(std::max(0.0, seconds) * rate);
		start_ = std::max<int64_t>(0, target_ - std::llround(kRunUp * rate));
		if (!pcm_->seek((double)start_ / rate)) return false;
		aligning_ = true;
		drop_ = 0;
		read_ = 0;
		silence_given_ = 0;
		in_.forget();
		un_.reset();
		av_parser_close(parser_);
		parser_ = av_parser_init((AVCodecID)id_);
		avcodec_flush_buffers(dec_);
		pending_.clear();
		at_ = 0;
		ended_ = false;
		return parser_ != nullptr;
	}

private:
	void release() {
		if (parser_) av_parser_close(parser_);
		parser_ = nullptr;
		if (dec_) avcodec_free_context(&dec_);
		if (pkt_) av_packet_free(&pkt_);
		if (frame_) av_frame_free(&frame_);
	}

	void more() {
		in_.next(raw_);
		if (raw_.empty()) {
			decode(nullptr, 0);
			ended_ = true;
			give_silence(start_ + read_);   // no frame after a jump: silence to the end
			return;
		}
		const std::vector<int16_t> s = samples_of(raw_);
		coded_.clear();
		un_.put(s.data(), s.size(), coded_);
		read_ += (int64_t)(s.size() / 2);
		decode(coded_.data(), coded_.size());
		// While no frame has come since a jump, the silence before it is given as the PCM is read,
		// less the length of the longest frame (one that began there is not whole yet): so a long
		// stretch without frames is a piece at a time, not one read and one block of silence.
		if (un_.first_frame() < 0) give_silence(start_ + read_ - kLongestFrame);
	}

	// Silence for the frames of the PCM from what was given so far up to `to`, while the first
	// frame since a jump is still to come (from the start, the format is not known yet).
	void give_silence(int64_t to) {
		if (!aligning_ || !primed_) return;
		const int64_t from = target_ + silence_given_;
		if (to <= from) return;
		pending_.resize(pending_.size() + (size_t)(to - from) * format_.channels * 4, 0);
		silence_given_ += to - from;
	}

	void decode(const uint8_t* data, size_t size) {
		const bool flushing = data == nullptr;
		for (;;) {
			uint8_t* out = nullptr;
			int out_size = 0;
			const int used = av_parser_parse2(parser_, dec_, &out, &out_size, data, (int)size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
			if (used < 0) break;
			if (!flushing) {
				data += used;
				size -= (size_t)used;
			}
			if (out_size > 0) {
				pkt_->data = out;
				pkt_->size = out_size;
				if (avcodec_send_packet(dec_, pkt_) < 0) ++bad_;
				receive();
			}
			if (flushing ? out_size == 0 : size == 0) break;
		}
		if (flushing) {
			avcodec_send_packet(dec_, nullptr);
			receive();
		}
	}

	void receive() {
		while (avcodec_receive_frame(dec_, frame_) == 0) {
			take(frame_);
			av_frame_unref(frame_);
		}
	}

	void take(const AVFrame* f) {
		const int ch = f->ch_layout.nb_channels;
		const int n = f->nb_samples;
		if (ch <= 0 || ch > (int)kMaxChannels || f->sample_rate <= 0) {
			++bad_;
			return;
		}
		if (!primed_) {
			format_.kind = SampleKind::PCM;
			format_.pcm = PcmFormat::F32;
			format_.bits = 32;
			format_.channels = (uint32_t)ch;
			format_.rate = (uint32_t)f->sample_rate;
			format_.layout = layout_of(f->ch_layout);
			primed_ = true;
		} else if ((uint32_t)ch != format_.channels || (uint32_t)f->sample_rate != format_.rate) {
			++bad_;                    // a frame of another kind than the stream's: left out
			return;
		}
		if (aligning_) {
			// The first frame since the start or a jump: put where it belongs against the place.
			aligning_ = false;
			if (const int64_t first = un_.first_frame(); first >= 0) {
				const int64_t begins = start_ + first / 2;
				const int64_t at = target_ + silence_given_;   // what came out so far, as silence
				if (begins > at) pending_.resize(pending_.size() + (size_t)(begins - at) * ch * 4, 0);
				else drop_ = (uint64_t)(at - begins);
			}
		}
		const auto fmt = (AVSampleFormat)f->format;
		const bool planar = av_sample_fmt_is_planar(fmt);
		const AVSampleFormat packed = av_get_packed_sample_fmt(fmt);
		const int bps = av_get_bytes_per_sample(fmt);
		const int skip = (int)std::min<uint64_t>(drop_, (uint64_t)n);
		drop_ -= (uint64_t)skip;
		const size_t base = pending_.size();
		pending_.resize(base + (size_t)(n - skip) * ch * 4);
		uint8_t* out = pending_.data() + base;
		for (int i = skip; i < n; ++i)
			for (int c = 0; c < ch; ++c, out += 4) {
				const uint8_t* p = planar ? f->extended_data[c] + (size_t)i * bps : f->extended_data[0] + ((size_t)i * ch + c) * bps;
				float v = 0;
				switch (packed) {
				case AV_SAMPLE_FMT_S16: { int16_t s; std::memcpy(&s, p, 2); v = s / 32768.0f; break; }
				case AV_SAMPLE_FMT_S32: { int32_t s; std::memcpy(&s, p, 4); v = (float)(s / 2147483648.0); break; }
				case AV_SAMPLE_FMT_FLT: std::memcpy(&v, p, 4); v = safe_sample(v); break;
				case AV_SAMPLE_FMT_DBL: { double d; std::memcpy(&d, p, 8); v = safe_sample(d); break; }
				default: break;
				}
				std::memcpy(out, &v, 4);
			}
	}

	std::unique_ptr<Source> pcm_;
	Carried c_;
	Uncarrier un_;
	HeadFirst in_;
	int id_ = 0;
	AVCodecContext* dec_ = nullptr;
	AVCodecParserContext* parser_ = nullptr;
	AVPacket* pkt_ = nullptr;
	AVFrame* frame_ = nullptr;
	AudioFormat format_;
	TrackInfo info_;
	std::string codec_;
	double duration_ = 0;
	bool primed_ = false, ended_ = false;
	std::vector<uint8_t> raw_, coded_, pending_;
	size_t at_ = 0;
	uint64_t bad_ = 0;
	int64_t start_ = 0, target_ = 0;   // frames of the PCM: where it was read from, and the place wanted
	int64_t read_ = 0;                 // frames of the PCM read since start_
	int64_t silence_given_ = 0;        // frames of silence given from target_ on, before a first frame
	bool aligning_ = true;
	uint64_t drop_ = 0;                // frames of decoded audio before the place, still to be left out
};

// The coded stream a source carries, in the bursts a receiver takes.
class Bursts final : public Source {
public:
	Bursts(std::unique_ptr<Source> pcm, const Carried& carried, Head head, const Source& decoded, Coding as, double from, double to)
	    : pcm_(std::move(pcm)), un_(carried), in_(*pcm_, std::move(head)), packer_(as), from_(std::max(0.0, from)), to_(to > from ? to : 0) {
		format_ = coded_format(as, carried.rate, decoded.coded_stream().channels, false);
		if (as != carried.coding || format_.channels == 0) throw SourceError("this audio cannot be handed over as a stream");
		info_ = decoded.info();
		codec_ = decoded.codec();
		duration_ = decoded.duration();
		// A track of a cue sheet: from its beginning, which the first look did not start at.
		if ((from_ > 0 || to_ > 0) && !seek(0)) throw SourceError("the beginning of the track cannot be reached");
		uint8_t none[1];
		read(none, 0);
		if (pending_.empty()) throw SourceError("no frame of the stream could be carried");
	}

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	uint64_t damaged_frames() const override { return packer_.passed_over() + un_.passed_over(); }

	size_t read(uint8_t* dst, size_t max_bytes) override {
		max_bytes -= max_bytes % format_.frame_bytes();
		if (max_bytes == 0 && pending_.size() > at_) return 0;
		while (pending_.size() == at_ && !ended_) {
			pending_.clear();
			at_ = 0;
			in_.next(raw_);
			if (raw_.empty()) {
				packer_.finish(pending_);
				ended_ = true;
				break;
			}
			const std::vector<int16_t> s = samples_of(raw_);
			coded_.clear();
			un_.put(s.data(), s.size(), coded_);
			packer_.put(coded_.data(), coded_.size(), pending_);
			if (un_.stopped()) {               // the track has ended: the rest is the next track's
				packer_.finish(pending_);
				ended_ = true;
			}
		}
		const size_t n = std::min(max_bytes, pending_.size() - at_);
		std::memcpy(dst, pending_.data() + at_, n);
		at_ += n;
		return n;
	}

	// To the first frame that begins at the place or after it; the end of a track stays where it is.
	bool seek(double seconds) override {
		const double at = from_ + std::max(0.0, seconds);
		if (!pcm_->seek(at)) return false;
		in_.forget();
		un_.reset();
		un_.stop_at(to_ > 0 ? std::max<int64_t>(0, std::llround((to_ - at) * pcm_->format().rate) * 2) : -1);
		packer_.reset();
		pending_.clear();
		at_ = 0;
		ended_ = false;
		return true;
	}

private:
	std::unique_ptr<Source> pcm_;
	Uncarrier un_;
	HeadFirst in_;
	BurstPacker packer_;
	AudioFormat format_;
	TrackInfo info_;
	std::string codec_;
	double duration_ = 0;
	std::vector<uint8_t> raw_, coded_, pending_;
	size_t at_ = 0;
	bool ended_ = false;
	double from_ = 0, to_ = 0;
};

// The samples of a WAV file as they stand: 16-bit stereo PCM, read and jumped in by the byte.
class WavSamples final : public Source {
public:
	WavSamples(std::FILE* f, uint64_t data, uint64_t bytes, uint32_t rate, const Source& described) : f_(f), data_(data), frames_(bytes / 4) {
		format_.kind = SampleKind::PCM;
		format_.pcm = PcmFormat::S16;
		format_.bits = 16;
		format_.channels = 2;
		format_.rate = rate;
		info_ = described.info();
		seek(0);
	}
	~WavSamples() override { std::fclose(f_); }
	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return "WAV"; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return (double)frames_ / format_.rate; }
	size_t read(uint8_t* dst, size_t max_bytes) override {
		const uint64_t frames = std::min<uint64_t>(max_bytes / 4, frames_ - at_);
		const size_t got = std::fread(dst, 4, (size_t)frames, f_);
		// (A file that is shorter than its head says ends there; one that cannot be read on says so.)
		if (got == 0 && frames > 0 && std::ferror(f_)) throw SourceError("the file could not be read on");
		at_ += got;
		// Little-endian in the file, the machine's order out.
		for (size_t i = 0; i < got * 2; ++i) {
			const int16_t v = (int16_t)(uint16_t)(dst[2 * i] | dst[2 * i + 1] << 8);
			std::memcpy(dst + 2 * i, &v, 2);
		}
		return got * 4;
	}
	bool seek(double seconds) override {
		at_ = std::min<uint64_t>(frames_, (uint64_t)std::llround(std::max(0.0, seconds) * format_.rate));
		std::clearerr(f_);
		return seek_to(f_, data_ + at_ * 4);
	}

private:
	std::FILE* f_;
	uint64_t data_, frames_, at_ = 0;
	AudioFormat format_;
	TrackInfo info_;
};

bool may_carry(const AudioFormat& f) {
	return f.kind == SampleKind::PCM && f.pcm == PcmFormat::S16 && f.channels == 2 && (f.rate == 44100 || f.rate == 48000);
}

}  // namespace

void Uncarrier::put(const int16_t* samples, size_t count, std::vector<uint8_t>& out) {
	const auto word = [&](size_t i) { return c_.turned ? turn((uint16_t)samples[i]) : (uint16_t)samples[i]; };
	if (c_.carriage == Carriage::None || stopped_) return;
	words_.reserve(words_.size() + count);
	for (size_t i = 0; i < count; ++i) words_.push_back(word(i));
	const size_t have = words_.size();
	size_t at = 0;
	const auto skip = [&] {
		if (!lost_) ++passed_over_;
		lost_ = true;
		++at;
	};
	const auto given = [&](size_t frame_at) {
		if (first_ < 0) first_ = (int64_t)(base_ + frame_at);
		lost_ = false;
	};
	// A frame that begins where the track has ended is the next track's.
	const auto beyond = [&](size_t frame_at) {
		if (stop_ < 0 || (int64_t)(base_ + frame_at) < stop_) return false;
		stopped_ = true;
		return true;
	};
	if (c_.carriage == Carriage::Dts16) {
		// Frame by frame, each beginning on a word of its own.
		while (at + 8 <= have) {
			if (words_[at] != 0x7FFE || words_[at + 1] != 0x8001) {
				if (words_[at] != 0) skip();
				else ++at;
				continue;
			}
			uint8_t head[16];
			for (size_t i = 0; i < 8; ++i) {
				head[2 * i] = (uint8_t)(words_[at + i] >> 8);
				head[2 * i + 1] = (uint8_t)words_[at + i];
			}
			const DtsFrame f = dts_frame(head, sizeof head);
			if (!f.valid) {
				skip();
				continue;
			}
			if (beyond(at)) break;
			const size_t words = (f.bytes + 1) / 2;
			if (at + words > have) break;
			const size_t from = out.size();
			out.resize(from + f.bytes);
			for (size_t i = 0; i < f.bytes; ++i) {
				const uint16_t w = words_[at + i / 2];
				out[from + i] = (uint8_t)(i % 2 == 0 ? w >> 8 : w);
			}
			given(at);
			at += words;
		}
	} else if (c_.carriage == Carriage::Dts14) {
		// Frame by frame: each begins on a word of its own, and its last word may have bits to spare.
		while (at + 8 <= have) {
			if (!dts14_sync(&words_[at])) {
				if (words_[at] != 0) skip();
				else ++at;
				continue;
			}
			uint8_t head[14];
			repack14(&words_[at], 8, head, sizeof head);
			const DtsFrame f = dts_frame(head, sizeof head);
			if (!f.valid) {
				skip();
				continue;
			}
			if (beyond(at)) break;
			const size_t words = (f.bytes * 8 + 13) / 14;
			if (at + words > have) break;
			const size_t from = out.size();
			out.resize(from + f.bytes);
			repack14(&words_[at], words, out.data() + from, f.bytes);
			given(at);
			at += words;
		}
	} else {
		// Bursts: a head of four words, the frame, zeros to the next.
		while (at + 4 <= have) {
			if (words_[at] != 0xF872 || words_[at + 1] != 0x4E1F) {
				if (words_[at] != 0) skip();
				else ++at;
				continue;
			}
			const unsigned type = words_[at + 2] & 0x7F;
			if (!burst_kind(c_.coding, type)) {
				at += 4;               // a pause, or a burst of another kind: its frame is not ours
				continue;
			}
			if (beyond(at)) break;
			const size_t bytes = words_[at + 3] / 8u;   // the length, in bits for these kinds
			const size_t words = (bytes + 1) / 2;
			if (at + 4 + words > have) break;
			const size_t from = out.size();
			out.resize(from + bytes);
			for (size_t i = 0; i < bytes; ++i) {
				const uint16_t w = words_[at + 4 + i / 2];
				out[from + i] = (uint8_t)(i % 2 == 0 ? w >> 8 : w);
			}
			given(at);
			at += 4 + words;
		}
	}
	words_.erase(words_.begin(), words_.begin() + (std::ptrdiff_t)at);
	base_ += at;
}

Carried find_carried(const int16_t* s, size_t n, uint32_t pcm_rate) {
	if (n < 8) return {};
	// First, cheaply: which ways of carrying have their sync words anywhere at all.
	bool seen[3][2] = {};
	for (size_t i = 0; i + 2 < n; ++i) {
		const uint16_t a = (uint16_t)s[i], b = (uint16_t)s[i + 1];
		if (a == 0x7FFE && b == 0x8001) seen[0][0] = true;
		if (a == 0xFE7F && b == 0x0180) seen[0][1] = true;
		if ((a & 0x3FFF) == 0x1FFF && (b & 0x3FFF) == 0x2800) seen[1][0] = true;
		if ((turn(a) & 0x3FFF) == 0x1FFF && (turn(b) & 0x3FFF) == 0x2800) seen[1][1] = true;
		if (a == 0xF872 && b == 0x4E1F) seen[2][0] = true;
		if (a == 0x72F8 && b == 0x1F4E) seen[2][1] = true;
	}
	// Bursts first: a burst of DTS holds its frame in 16-bit words, which are also DTS in words.
	const Carriage kinds[3] = {Carriage::Dts16, Carriage::Dts14, Carriage::Bursts};
	for (const int k : {2, 0, 1})
		for (int t = 0; t < 2; ++t) {
			if (!seen[k][t]) continue;
			Carried c{kinds[k], t == 1, Coding::Dts, pcm_rate};
			if (c.carriage == Carriage::Bursts) {
				// What the bursts hold: the kind the first of them says.
				c.coding = Coding::None;
				for (size_t i = 0; i + 3 < n && c.coding == Coding::None; ++i) {
					const auto w = [&](size_t j) { return t == 1 ? turn((uint16_t)s[j]) : (uint16_t)s[j]; };
					if (w(i) != 0xF872 || w(i + 1) != 0x4E1F) continue;
					const unsigned type = w(i + 2) & 0x7F;
					if (burst_kind(Coding::Ac3, type)) c.coding = Coding::Ac3;
					else if (burst_kind(Coding::Dts, type)) c.coding = Coding::Dts;
				}
				if (c.coding == Coding::None) continue;
			}
			Uncarrier u(c);
			std::vector<uint8_t> stream;
			u.put(s, n, stream);
			if (frames_in(stream, c.coding, pcm_rate) >= kFramesNeeded) return c;
		}
	return {};
}

std::unique_ptr<Source> uncarry(std::unique_ptr<Source> pcm) {
	if (!pcm || !may_carry(pcm->format())) return pcm;
	const uint32_t rate = pcm->format().rate;
	Head head = read_head(*pcm);
	const std::vector<int16_t> s = samples_of(head.bytes);
	const Carried c = find_carried(s.data(), s.size(), rate);
	if (c.carriage == Carriage::None) return std::make_unique<AsItCame>(std::move(pcm), std::move(head));
	return std::make_unique<Decoded>(std::move(pcm), c, std::move(head));
}

std::unique_ptr<Source> wav_samples(const std::string& path, const Source& described) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return nullptr;
	const auto le = [](const uint8_t* p, int n) {
		uint64_t v = 0;
		for (int i = n - 1; i >= 0; --i) v = v << 8 | p[i];
		return v;
	};
	uint8_t riff[12];
	uint64_t at = 12;
	bool plain = false;
	uint32_t rate = 0;
	if (std::fread(riff, 1, 12, f) == 12 && std::memcmp(riff, "RIFF", 4) == 0 && std::memcmp(riff + 8, "WAVE", 4) == 0) {
		uint8_t head[8];
		while (std::fread(head, 1, 8, f) == 8) {
			const uint64_t size = le(head + 4, 4);
			at += 8;
			if (std::memcmp(head, "fmt ", 4) == 0 && size >= 16 && size <= 64) {
				uint8_t fmt[64];
				if (std::fread(fmt, 1, (size_t)size, f) != size) break;
				const unsigned tag = (unsigned)le(fmt, 2);
				const bool pcm = tag == 1 || (tag == 0xFFFE && size >= 40 && le(fmt + 24, 2) == 1);
				rate = (uint32_t)le(fmt + 4, 4);
				plain = pcm && le(fmt + 2, 2) == 2 && le(fmt + 14, 2) == 16 && (rate == 44100 || rate == 48000);
			} else if (std::memcmp(head, "data", 4) == 0) {
				if (!plain) break;
				std::fseek(f, 0, SEEK_END);
#ifdef _WIN32
				const uint64_t end = (uint64_t)_ftelli64(f);
#else
				const uint64_t end = (uint64_t)ftello(f);
#endif
				const uint64_t bytes = std::min(size, end > at ? end - at : 0);   // a length that says more than is there
				return std::make_unique<WavSamples>(f, at, bytes, rate, described);
			} else {
				if (!seek_on(f, size + (size & 1))) break;
			}
			at += size + (size & 1);
			if (std::memcmp(head, "fmt ", 4) == 0 && (size & 1)) std::fseek(f, 1, SEEK_CUR);
		}
	}
	std::fclose(f);
	return nullptr;
}

std::unique_ptr<Source> carried_bursts(std::unique_ptr<Source> pcm, const Source& decoded, Coding as, double from, double to) {
	if (!pcm || !may_carry(pcm->format())) throw SourceError("this file carries no stream in its samples");
	const uint32_t rate = pcm->format().rate;
	Head head = read_head(*pcm);
	const std::vector<int16_t> s = samples_of(head.bytes);
	const Carried c = find_carried(s.data(), s.size(), rate);
	if (c.carriage == Carriage::None) throw SourceError("this file carries no stream in its samples");
	return std::make_unique<Bursts>(std::move(pcm), c, std::move(head), decoded, as, from, to);
}

}  // namespace arietta
