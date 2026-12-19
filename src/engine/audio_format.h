// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Audio formats as they travel from a Source to the output.
//
// PCM:  interleaved little-endian samples at the file's own rate (never resampled by us).
// DSD:  "canonical" layout = byte-interleaved per channel, most significant bit first
//       (bit 7 is the earliest 1-bit sample). This is how SACD frames and DSDIFF store it;
//       the output packs it into whatever layout the DAC negotiated (e.g. DSD_U32_BE).
// Coded: audio that is not decoded here but handed to a receiver as the file has it (Dolby
//       Digital and the like), laid into 16-bit words the way a digital output carries such a
//       stream (bitstream.h). To everything between source and output it is bytes to be left alone.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace arietta {

enum class SampleKind { PCM, DSD, Coded };
// What a coded stream is coded as.
enum class Coding : uint8_t { None, Ac3, Eac3, TrueHd, Dts, DtsHd };
const char* coding_name(Coding c);                         // "Dolby Digital Plus"
// What the objects of a stream are known as to listeners: "Atmos" for Dolby's codings, "DTS:X" for DTS-HD.
const char* objects_name(Coding c);
// S32 carries 24-bit sources MSB-aligned (bit-exact). F64 carries DSP results
// between stages and up to the final conversion in direct outputs.
enum class PcmFormat { S16, S32, F32, F64 };

inline bool floating_pcm(PcmFormat f) { return f == PcmFormat::F32 || f == PcmFormat::F64; }

// Which loudspeaker a channel is meant for. B = back (behind the listener), S = side, T = top.
enum class Channel : uint8_t {
	Unknown, Mono, FL, FR, FC, LFE, BL, BR, SL, SR, BC, FLC, FRC, TC, TFL, TFC, TFR, TBL, TBC, TBR
};
constexpr size_t kMaxChannels = 8;
// The loudspeaker of each channel, in the order the channels come. Unused places are Unknown.
using ChannelLayout = std::array<Channel, kMaxChannels>;

const char* channel_name(Channel c);                       // "FL"
// What a bare channel count usually means: 2 = FL FR, 6 = FL FR FC LFE BL BR ...
ChannelLayout default_layout(uint32_t channels);
// True if both name the same loudspeakers, in whatever order.
bool same_speakers(const ChannelLayout& a, const ChannelLayout& b, uint32_t channels);
// "stereo", "5.1", "quad" ... or the names in order ("FL FR TC") for a layout that has no name.
std::string layout_name(const ChannelLayout& layout, uint32_t channels);
// The same layout with its surround pair renamed: back becomes side, or side becomes back. Only a
// layout with exactly one of the two pairs can be renamed; `ok` tells whether it was.
ChannelLayout with_other_surrounds(const ChannelLayout& layout, uint32_t channels, bool* ok);

struct AudioFormat {
	SampleKind kind = SampleKind::PCM;
	uint32_t rate = 0;          // PCM: frames/s. DSD: 1-bit samples/s per channel (2822400 = DSD64)
	uint32_t channels = 0;
	PcmFormat pcm = PcmFormat::S16;
	uint32_t bits = 0;          // significant bits (PCM 16/24/32); 1 for DSD
	// Where the channels belong. All Unknown: the file does not say, and the usual meaning of the
	// channel count is taken (speakers() gives that).
	ChannelLayout layout{};
	// Coded: `rate` and `channels` above are those of the carrier (16-bit words; 192 kHz and two
	// channels for Dolby Digital Plus at 48 kHz). What the stream itself is:
	Coding coding = Coding::None;
	uint32_t coded_rate = 0;        // the music's own sampling rate
	uint32_t coded_channels = 0;    // the channels it was mixed for
	bool objects = false;           // it carries sounds with places of their own beside its channels (Atmos)

	bool layout_known() const { return layout[0] != Channel::Unknown; }
	ChannelLayout speakers() const { return layout_known() ? layout : default_layout(channels); }

	// Bytes per frame in the source layout. For DSD one "frame" = 8 samples per channel (1 byte each).
	size_t frame_bytes() const;
	// Frames (of frame_bytes()) a second: the rate, but for DSD a byte a channel holds eight samples.
	double frame_rate() const { return kind == SampleKind::DSD ? rate / 8.0 : (double)rate; }
	// Silence byte for DSD (canonical, MSB first); 0 for PCM.
	uint8_t silence_byte() const { return kind == SampleKind::DSD ? 0x69 : 0x00; }
	bool same_stream_format(const AudioFormat& o) const {
		if (kind == SampleKind::Coded) return o.kind == kind && rate == o.rate && channels == o.channels && coding == o.coding && coded_rate == o.coded_rate;
		return kind == o.kind && rate == o.rate && channels == o.channels && (kind == SampleKind::DSD || pcm == o.pcm) &&
		       speakers() == o.speakers();
	}
	// "DSD64 · 2.8224 MHz · 2 ch", "24-bit / 96 kHz · 6 ch (5.1)", "Dolby Digital Plus · 48 kHz · 6 ch, with objects"
	std::string describe() const;
};

// DSD64 = 2822400, DSD128 = 5644800 ... returns 64, 128, ... (0 if not a multiple of 44.1k*64/64)
unsigned dsd_multiple(uint32_t dsd_rate);

}  // namespace arietta
