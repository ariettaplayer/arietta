// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Everything our own readers do not handle (FLAC, ALAC, WAV, AIFF, MP3, AAC, Opus, Vorbis, APE,
// WavPack, ...) decoded with FFmpeg's libraries. Samples are passed through in their native format
// and rate: no resampling, no dithering (24-bit sources travel MSB-aligned in 32-bit words, bit-exact).
//
// DSD inside such files (WavPack DSD, WSD, ...): FFmpeg 9 and later can hand over the DSD bits
// untouched, and then the track is DSD like any other. Older FFmpeg only gives PCM made from the DSD;
// the track is then PCM and converted_from_dsd() says so.
#include <atomic>
#include <string_view>
#include <vector>

#include "engine/source.h"

struct AVCodec;
struct AVFormatContext;
struct AVCodecContext;
struct AVPacket;
struct AVFrame;
struct AVChannelLayout;

namespace arietta {

// A tag of a file as FFmpeg reads it ("cuesheet", "title"), whatever the case of its name. Empty
// if the file has no such tag or cannot be opened.
std::string file_tag(const std::string& path, const char* name);

// The chapters a file names of itself (MP4 and M4B, Matroska, Ogg's CHAPTERxx comments, ID3's
// CHAP frames), as FFmpeg reads them, in the file's order; and how long the file is (0 if
// nothing says). `to` is 0 where a chapter says nothing of its end.
struct FileChapter {
	double from = 0, to = 0;
	std::string title, artist;
};
std::vector<FileChapter> file_chapters(const std::string& path, double* seconds = nullptr);
// Music of trackers (a score and its instruments in one file: MOD, XM, IT, S3M and their kin),
// which FFmpeg plays where it is built with libopenmpt, rendered as float in two channels.
bool is_tracker_module(std::string_view name);         // by the ending of the name
bool tracker_modules_play();                           // this FFmpeg can render them
// The loudspeaker of each channel as FFmpeg's decoder names it (all unknown where it names none
// or one we have no word for).
ChannelLayout layout_of(const AVChannelLayout& l);

// Shared by the decoding and passthrough readers. Prefer a Blu-ray's lossless
// stream over the Dolby Digital compatibility stream on the same transport PID.
int audio_stream(AVFormatContext* format, const AVCodec** codec);

struct DvdPart;
// A station on the network instead of a file (radio.h): what may be reached, and how long to wait.
struct NetworkOptions {
	const std::atomic<bool>* stop = nullptr;   // when set, every wait for the network ends at once
	std::string user_agent;
	int timeout_ms = 15000;                     // for an answer, and for data once it flows
};

// What reading from the network ends with where the audio changes its kind (another rate, other channels):
// the same is met there however often it is reached again. (A file of this computer goes on: go_on().)
struct AudioChanges : SourceError {
	using SourceError::SourceError;
};

class FfmpegSource final : public Source {
public:
	// `network`: `path` is an http or https address of a station (radio.h checks that first).
	explicit FfmpegSource(const std::string& path, const NetworkOptions* network = nullptr, const DvdPart* dvd = nullptr);
	~FfmpegSource() override;
	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return duration_; }
	bool length_known() const override { return duration_ > 0 && !length_guessed_; }
	size_t read(uint8_t* dst, size_t max_bytes) override;
	// What is decoded already, or the next frame decoded (read() fills all it is asked for, and
	// so waits for a station to send that much). 0 at the end.
	size_t read_some(uint8_t* dst, size_t max_bytes);
	// From the network: only a file of a known length on a server that takes ranges (`can_seek`).
	bool seek(double seconds) override;
	bool can_seek() const;
	bool again() const override { return changed_ != nullptr; }
	bool go_on(double& from) override;
	uint64_t damaged_frames() const override { return bad_frames_ - behind_the_end(); }
	bool converted_from_dsd() const override { return converted_from_dsd_; }
	bool lossy() const override;
	CodedStream coded_stream() const override { return coded_; }
	// FFmpeg took the samples of a PCM WAV for a coded stream (a DTS CD as a WAV): carried.h reads
	// such a file from its samples, which can be jumped in to the sample.
	bool coded_in_samples() const { return coded_in_samples_; }
	// A station's words about itself (its "icy-" lines: "icy-name: Some Radio\n...") and the last
	// it sent within the stream ("StreamTitle='Artist - Song';"). Empty for files.
	std::string icy_headers() const;
	std::string icy_packet() const;

private:
	bool decode_more();
	// The stream's next packet in pkt_ (`packet_ready_`), read if it is not there yet; false at the file's end.
	double tick() const;           // seconds
	void begin_anew();             // a decoder that never decoded anything, for a jump to the beginning
	void place_packet();
	bool read_packet();
	// The decoder's next frame into frame_, as avcodec_receive_frame() (looked one ahead in FLAC files).
	int receive();
	// So many frames before what lies at `before` in pending_ did not come: silence in their place, and counted.
	void lose(int64_t frames, size_t before);
	bool another_kind(const AVFrame* f) const;    // of another format than format_
	void release();
	void append(const AVFrame* frame);

	AVFormatContext* fmt_ = nullptr;
	AVCodecContext* dec_ = nullptr;
	AVPacket* pkt_ = nullptr;
	AVFrame* frame_ = nullptr;
	int stream_ = -1;
	AudioFormat format_;
	TrackInfo info_;
	std::string codec_;
	double duration_ = 0;
	std::vector<uint8_t> pending_;
	size_t pending_pos_ = 0;
	bool input_eof_ = false;
	bool sent_flush_ = false;
	std::string broken_off_;       // why the file could not be read to its end, once what came before is decoded
	bool primed_ = false;          // first frame decoded and format_ taken from it
	bool converted_from_dsd_ = false;
	CodedStream coded_;            // what the audio is coded as, if a receiver decodes that itself
	bool coded_in_samples_ = false;
	int frame_format_ = -1;        // AVSampleFormat of the first decoded frame
	// After a seek: what is decoded before this time (in the stream's time base) is thrown away, so
	// that playback starts at the sample asked for and not at the start of the packet before it.
	bool skipping_ = false;
	int64_t skip_to_ = 0;
	int64_t next_time_ = INT64_MIN;   // while skipping: where the next frame starts if it does not say so itself
	// The time (in the stream's time base) the first decoded frame of the file carries. That frame is
	// second 0 for us, whatever the file calls it: an MP3 starts 25 ms in, a WMA file two packets in.
	int64_t origin_ = INT64_MIN;
	int64_t first_packet_ = INT64_MIN;       // the time of the file's first packet: with the encoder's delay it lies before that
	// The audio became another kind (a recording that changes its rate or its channels): the
	// first frame of that kind, kept for go_on(), and where it begins (seconds from origin_).
	AVFrame* changed_ = nullptr;
	double changed_at_ = 0;
	// Where the end of the last frame handed out lies (seconds from origin_), for a frame that
	// has no time of its own; below 0 where that is not known.
	double clock_ = 0;
	bool reprime_ = false;         // the first frame kept after a seek has the format from there on
	unsigned bad_frames_ = 0;      // frames or packets the decoder rejected, or that were not there
	bool lately_bad_ = false;      // one of them since the last frame handed out
	unsigned lately_refused_ = 0;  // how many the decoder rejected since then
	bool length_named_ = false;    // the file says how long it is (FFmpeg makes no guess by its size)
	bool length_guessed_ = false;  // ... (or it does)
	// What was rejected once all the audio the file names had been given is none of its audio: a tag behind
	// the last frame, zeros a download left there.
	unsigned behind_the_end() const { return length_named_ && clock_ + 0.0005 >= duration_ ? lately_refused_ : 0; }
	AVFrame* next_ = nullptr;      // looked at already, with what the decoder answered; `ahead_`: it is the next
	int ahead_r_ = 0;
	bool ahead_ = false;
	bool packet_ready_ = false;
	bool unplaced_ = false;        // the frames of this packet do not say where they lie
	double tick_ = 0;              // how long a tick of the stream's times lasts, where the reader counts them too short (raw_ticks.h)
	bool numbered_ = false;        // FLAC in Ogg: each frame's own number places it, not the reader's times
	bool stepped_ = false;         // Speex in Ogg: placed by counting its packets from the first
	int64_t packets_ = 0, step_ = 0;
	bool own_place_ = false;       // the packet at hand is placed by its own number, not by the reader
	bool counted_ = false;         // a lossless file whose frames say which sample they begin with
	bool network_ = false;
};

}  // namespace arietta
