// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// PCM written into a file of another kind by FFmpeg's encoders and muxers: what the converter
// (library/convert.h) puts out at the end of its stages. Audio only: tags and pictures are the
// converter's to write afterwards.
//
// What goes in is our own PCM, interleaved: S16, S32 (the bits at the top) or float. For a
// lossless kind it is taken as it is (16-bit samples as 16 bits, S32 as the bits `AudioFormat::
// bits` says, which must be what the kind can keep: 16 or 24, 32 in WAV), so that what a decoder
// gives back is what went in, sample for sample; the converter brings the audio there first
// (bit_reducer with dither). For a lossy kind whatever comes is handed to the encoder as float.
//
// The output is made deterministic (FFmpeg's "bitexact": no version strings), the encoders'
// own delays are said in the file as each kind has it (Opus's pre-skip, MP4's edit list, the
// LAME header of an MP3), so that a player that heeds them plays the tracks of an album without
// gaps.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"

namespace arietta {

enum class EncodeAs { Flac, Alac, Wav, Opus, Aac, Mp3 };

struct EncodeKind {
	EncodeAs as;
	const char* id;                    // "flac": for settings and the command line
	const char* name;                  // "FLAC": for people
	const char* ending;                // ".flac"
	const char* encoder;               // FFmpeg's names
	const char* muxer;
	bool lossless;
	unsigned most_channels;            // what the converter mixes down to beyond that
	unsigned most_bits;                // lossless: what it keeps of a sample (WAV 32, the others 24)
	unsigned usual_kbps;               // lossy: the bit rate unless another is asked for (MP3: 0, VBR at its best)
};

const std::vector<EncodeKind>& encode_kinds();
const EncodeKind& encode_kind(EncodeAs as);
const EncodeKind* encode_kind(const std::string& id);
// Whether this FFmpeg can make files of the kind (some builds leave an encoder out).
bool can_encode(EncodeAs as);
// The rates the kind's encoder takes, lowest first (empty: any). Opus: 8 to 48 kHz; MP3: to 48.
std::vector<uint32_t> encode_rates(EncodeAs as);

struct EncodeOptions {
	EncodeAs as = EncodeAs::Flac;
	unsigned kbps = 0;                 // lossy: 0 for the kind's usual (EncodeKind::usual_kbps)
};

class Encoder {
public:
	// Opens `path` for writing (a file that is there is replaced). `in`: PCM at a rate and with
	// channels the kind takes. Throws std::runtime_error with the reason, in words.
	Encoder(const std::string& path, const AudioFormat& in, const EncodeOptions& options);
	// The same into an empty file somebody else has opened for writing (WorkingFile in file_swap.h): it stays open,
	// and what becomes of it without finish() is theirs to say.
	Encoder(std::FILE* into, const AudioFormat& in, const EncodeOptions& options);
	// Without finish(), what was written is no whole file: it is removed.
	~Encoder();
	Encoder(const Encoder&) = delete;
	Encoder& operator=(const Encoder&) = delete;

	void write(const uint8_t* data, size_t bytes);
	// Everything to the file, and the file closed. Throws if that fails.
	void finish();

private:
	void begin(const std::string& path, std::FILE* into, const AudioFormat& in, const EncodeOptions& options);
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}  // namespace arietta
