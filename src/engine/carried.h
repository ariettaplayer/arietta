// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Audio coded for a receiver that a file carries in the samples of 16-bit stereo PCM. DTS music
// CDs are made so: their tracks are DTS frames in 14-bit words, one word a sample, which a CD
// player hands over as PCM and a receiver recognises. Ripped, such a track is a WAV or FLAC of
// "PCM" that is no sound: played as samples it is loud hiss. The same is true of captures of a
// digital output (Dolby Digital or DTS in the bursts of IEC 61937, saved as PCM).
//
// FFmpeg recognises such audio in a WAV file and decodes it; in any other container (FLAC above
// all) it hands out the samples. So every 16-bit stereo PCM source at 44.1 or 48 kHz is looked
// at here first (`uncarry`, from open_source): if its first two seconds of sound (after any
// digital silence, twelve seconds at most) carry DTS or bursts, it is
// decoded, and a receiver that takes the stream can be given it (`carried_bursts`, from
// open_bitstream); otherwise the source is handed on with every byte as it came.
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/audio_format.h"
#include "engine/source.h"

namespace arietta {

enum class Carriage : uint8_t {
	None,
	Dts16,      // DTS frames in 16-bit words, one a sample
	Dts14,      // DTS frames in 14-bit words (as on DTS CDs), each in a sample
	Bursts,     // the bursts of IEC 61937 (Dolby Digital or DTS), as a digital output carries them
};

struct Carried {
	Carriage carriage = Carriage::None;
	bool turned = false;           // the words have their bytes the other way round
	Coding coding = Coding::None;
	uint32_t rate = 0;             // of the coded audio
};

// What 16-bit samples (two channels, interleaved; `count` samples in all) carry: at least three
// frames one after the other, of the rate of the PCM they are in. None for anything else.
Carried find_carried(const int16_t* samples, size_t count, uint32_t pcm_rate);

// Takes the samples of a carrying source, piece by piece, and gives the coded stream in them as a
// file of that coding holds it (DTS in 16-bit words, high byte first; Dolby Digital frames).
class Uncarrier {
public:
	explicit Uncarrier(const Carried& carried) : c_(carried) {}
	void put(const int16_t* samples, size_t count, std::vector<uint8_t>& out);
	void reset() {
		words_.clear();
		base_ = 0;
		first_ = -1;
		lost_ = true;              // what comes before the first frame is a frame cut, not damage
		stopped_ = false;
	}
	// Frames that begin `samples` (both channels counted) after the beginning or `reset`, or later,
	// are not given out: the end of a track of a cue sheet, where each frame belongs to the track
	// it begins in. Negative: no end.
	void stop_at(int64_t samples) { stop_ = samples; }
	bool stopped() const { return stopped_; }
	// Where the first frame given out since the beginning (or `reset`) began: the number of
	// samples (both channels counted) put before it. -1 while none has been given out.
	int64_t first_frame() const { return first_; }
	// Stretches of samples that held no frame (damage, or what lies between bursts that are not ours).
	uint64_t passed_over() const { return passed_over_; }

private:
	Carried c_;
	std::vector<uint16_t> words_;  // the beginning of a frame whose end has not come yet
	uint64_t base_ = 0;            // samples put before words_[0]
	int64_t first_ = -1;
	int64_t stop_ = -1;
	bool stopped_ = false;
	bool lost_ = true;
	uint64_t passed_over_ = 0;
};

// `pcm` decoded, if it carries a coded stream; `pcm` itself (what was looked at handed on as it
// came) if it does not, or is no 16-bit stereo PCM at 44.1 or 48 kHz.
std::unique_ptr<Source> uncarry(std::unique_ptr<Source> pcm);

// The samples of a plain WAV of 16-bit stereo, read as they stand, jumped in to the sample; null
// for any other file. `described`: the same file as FFmpeg read it (names, length).
std::unique_ptr<Source> wav_samples(const std::string& path, const Source& described);

// The coded stream that `pcm` carries, in the bursts a receiver takes (coded_format of `as`).
// `decoded` is the same track as `uncarry` gave it: its names and length are taken over. `from`
// and `to` (seconds; to = 0: the end) make it a track of a cue sheet: the frames that begin in
// it. Throws SourceError if nothing is carried or nothing can be.
std::unique_ptr<Source> carried_bursts(std::unique_ptr<Source> pcm, const Source& decoded, Coding as, double from = 0, double to = 0);

}  // namespace arietta
