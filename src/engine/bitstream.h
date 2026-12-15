// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Audio that a receiver decodes itself (Dolby Digital, Dolby Digital Plus, Dolby TrueHD, DTS,
// DTS-HD), handed over as the file has it. Nothing is decoded here and nothing can be done to the sound: the receiver gets
// the very bits of the file, and with them what no decoder an open-source player may ship can
// make of them (the objects of an Atmos or DTS:X mix, the lossless whole of TrueHD and DTS-HD
// Master Audio, for which a receiver's decoder is the one that is licensed and tuned).
//
// A digital output (HDMI, S/PDIF) carries such a stream in the place of samples, by IEC 61937:
// each frame of the codec, or each group of frames that belongs together, is a *burst*: four
// 16-bit words that say "this is data" and what kind and how long, then the frame's bytes, then
// zeros up to the burst's fixed length. That length is what the frame's audio lasts, counted in
// frames of the carrier: so the stream runs at the speed of time, like samples, and everything
// that counts bytes to know the time (the outputs, the player) goes on counting.
//
//   Dolby Digital (AC-3):      a frame is 1536 samples; a burst is 1536 frames of two 16-bit
//                              channels at the stream's own rate.
//   Dolby Digital Plus (E-AC-3): six blocks of 256 samples make a unit, which may be one frame or
//                              several, with further frames for more channels or for objects
//                              (dependent substreams) attached; a burst is 6144 frames of two
//                              channels at four times the stream's rate (192 kHz for 48 kHz).
//   DTS (its core):            a burst per frame (512, 1024 or 2048 samples), two channels at
//                              the stream's own rate; a frame that fills its time exactly goes
//                              without a head, as on discs with DTS.
//   DTS-HD:                    the core with the substream that follows it, behind a head of
//                              twelve bytes of its own, in the eight channels at four times the
//                              core's rate that HDMI has for this ("high bit rate").
//   Dolby TrueHD:              its access units (1/1200 s each at the 48 kHz rates) laid into a
//                              frame of 61424 bytes ("MAT") with three fixed codes in it, each
//                              unit where its time says, 24 units to a frame; a burst per frame,
//                              in the same eight channels at 192 kHz (176.4 for 44.1).
//
// The words are written low byte first (as 16-bit samples for a device are); a frame's bytes go
// into them high byte first, as the standard has it.
//
// **A stream of bursts played as samples is noise at full scale.** An output may be given one
// only where it marks what it sends as data and not sound (alsa_output.cpp), so that a receiver
// which cannot decode it stays silent.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/audio_format.h"

namespace arietta {

// One frame of Dolby Digital or Dolby Digital Plus, as its first bytes describe it.
struct DolbyFrame {
	bool valid = false;
	bool plus = false;             // Dolby Digital Plus (bsid 11 to 16); else Dolby Digital
	size_t bytes = 0;              // the whole frame
	uint32_t rate = 0;             // of the audio
	unsigned blocks = 6;           // blocks of 256 samples in it
	bool independent = true;       // a stream of its own; false: more channels for the one before it
	unsigned substream = 0;        // which of the independent or dependent streams
	unsigned mode = 0;             // bsmod, which a Dolby Digital burst repeats in its head
};
// Reads the head of a frame that begins at `data`. `valid` is false for anything else.
DolbyFrame dolby_frame(const uint8_t* data, size_t size);

// One frame of DTS (its core, "Coherent Acoustics"), as its first bytes describe it. Frames in
// 16-bit words of either byte order are read; those in 14-bit words (of CDs with DTS) are not.
struct DtsFrame {
	bool valid = false;
	bool swapped = false;          // its words are written low byte first
	size_t bytes = 0;              // of the core
	uint32_t rate = 0;             // of the core's audio
	unsigned samples = 0;          // in the frame, per channel
};
DtsFrame dts_frame(const uint8_t* data, size_t size);
// The bytes of a DTS-HD substream (what a DTS-HD frame adds to its core) that begins at `data`;
// 0 if none begins there.
size_t dts_substream_bytes(const uint8_t* data, size_t size);
// The rate of the core of DTS audio of `rate` (a stream of 96 kHz has its core at 48): 0 for none.
uint32_t dts_core_rate(uint32_t rate);

// An access unit of Dolby TrueHD, as its first bytes describe it.
struct TrueHdUnit {
	bool valid = false;
	size_t bytes = 0;
	uint16_t timing = 0;           // when its samples begin, counted at the stream's rate (it wraps)
	bool major_sync = false;       // it carries the description of the stream, and so:
	uint32_t rate = 0;             //   the rate of the audio
	unsigned samples = 0;          //   samples in each unit (40 at 48 kHz, 80 at 96, ...)
};
TrueHdUnit truehd_unit(const uint8_t* data, size_t size);

// The format in which a stream travels: the carrier's rate and channels for the coding, with
// what the stream itself is. Channels 0 (no format) for a coding or rate that cannot be carried.
AudioFormat coded_format(Coding coding, uint32_t coded_rate, uint32_t coded_channels, bool objects);

// Pause bursts (IEC 61937-1, data type 3): what a receiver is sent where a stream has no audio
// (a pause, the moment after a jump, the silence before the first burst), so that it keeps the
// stream and its decoder instead of muting and looking for the signal again (half a second on
// an AV receiver at every pause and jump, heard on 2026-12-04). Each is four words of head and
// a payload of 32 bits whose first word is the length of the gap; then zeros to the next.
// Carrier frames from one pause burst to the next: 3 for Dolby Digital and DTS, 4 for the
// codings carried at four times the rate (Dolby Digital Plus, TrueHD), as IEC 61937-3 asks and
// as receivers are sent them by other players. 1 for anything that is no coding.
size_t pause_period(Coding coding);
// `frames` carrier frames of pause bursts (a multiple of pause_period) in 16-bit words, low byte
// first, for a carrier of `channels`. The first names the gap's length, `gap` (in sample periods
// of the coded audio, at most 65535); those after it say 0, as the standard has it for a run.
void pause_bursts(Coding coding, unsigned channels, size_t frames, unsigned gap, uint8_t* out);
// Whether a burst (of any kind) begins with this frame: its two sync words in the first two
// samples, each `sample_bytes` wide with the word in its top two bytes, low byte first.
bool burst_begins(const uint8_t* frame, size_t sample_bytes);

// Lays frames into bursts.
class BurstPacker {
public:
	explicit BurstPacker(Coding coding);
	// Takes bytes of the stream as a file's reader hands them over (whole frames, one or
	// several) and appends every burst that is complete to `out`. What is no frame is passed
	// over and counted.
	void put(const uint8_t* data, size_t size, std::vector<uint8_t>& out);
	// The stream has ended: a unit that is complete but was waiting for the next to begin.
	void finish(std::vector<uint8_t>& out);
	// After a jump: what was gathered is forgotten.
	void reset();
	uint64_t passed_over() const { return passed_over_; }
	size_t held() const { return unit_.size(); }   // bytes of a unit (a frame) gathered and not yet laid out
	// The rate of the audio in the frames seen so far (for DTS its core's); 0 before the first.
	uint32_t audio_rate() const { return audio_rate_; }
	// Bytes of one burst where the coding has one length for all (0 for DTS: by its frames).
	static size_t burst_bytes(Coding coding);

private:
	void burst(std::vector<uint8_t>& out, unsigned type, unsigned info, size_t length_field, const uint8_t* data, size_t size, size_t whole);
	void words(std::vector<uint8_t>& out, const uint8_t* data, size_t size);
	void close_unit(std::vector<uint8_t>& out);
	void put_dts(const uint8_t* data, size_t size, std::vector<uint8_t>& out);
	void close_dts(std::vector<uint8_t>& out);
	void put_truehd(const uint8_t* data, size_t size, std::vector<uint8_t>& out);
	void mat_unit(const uint8_t* data, size_t size, uint16_t timing, std::vector<uint8_t>& out);
	void close_mat(std::vector<uint8_t>& out);

	Coding coding_;
	std::vector<uint8_t> unit_;    // Dolby Digital Plus: the frames of the unit being gathered; DTS: the frame
	unsigned unit_blocks_ = 0;     // blocks of its first stream gathered so far
	size_t core_bytes_ = 0;        // DTS: of the frame's core
	unsigned dts_samples_ = 0;     // DTS: samples in the frame
	std::vector<uint8_t> carry_;   // DTS, TrueHD: the beginning of a frame whose end is in the next piece (as it came)
	bool dts_turned_ = false;      // DTS: the stream's words are low byte first
	std::vector<uint8_t> mat_;     // TrueHD: the frame being filled
	size_t mat_filled_ = 0;
	unsigned unit_samples_ = 0;    // TrueHD: samples in a unit, from the last description of the stream
	uint16_t last_timing_ = 0;     // TrueHD: of the unit before
	bool truehd_lost_ = false;     // TrueHD: out of step, looking for a unit that describes the stream
	size_t last_room_ = 0;         // TrueHD: what the unit before took of the frame, codes in it counted; 0 for none
	uint32_t audio_rate_ = 0;
	uint64_t passed_over_ = 0;
};

// What a receiver says it decodes, as a graphics card passes it on (the "ELD" of an HDMI or
// DisplayPort output: the audio part of the receiver's own description).
struct StreamTaken {
	Coding coding = Coding::None;
	uint32_t channels = 0;                 // the most
	std::vector<uint32_t> rates;           // of the audio
};
std::vector<StreamTaken> streams_in_eld(const uint8_t* eld, size_t size);
// The name by which what is connected calls itself there ("" if it gives none).
std::string monitor_in_eld(const uint8_t* eld, size_t size);

}  // namespace arietta
