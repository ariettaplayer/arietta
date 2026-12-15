// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The bit-perfect self-test: a known pattern is played through the very output and stages
// Arietta plays music with, with the listener's settings (their volume, their equaliser, their
// resampling), and what comes back where the way can be listened to (capture.h) is compared with
// what was sent, sample by sample. Then it is said in words: bit-perfect, or what happened, with
// numbers: a gain, low bits cut, dither, resampling, samples lost or repeated, channels moved or
// mixed, polarity turned over, other sound mixed in.
//
// THIS IS HEARD. The pattern is noise (every value a number of its own, its lowest bits at work,
// so that nothing done to it can pass by chance), quiet by default (-40 dB below full scale at
// its peaks: the top bits of the format are not tried), and it goes to whatever the output
// leads to. It is for the listener to start, after being told so, never for a test to
// run against a real device: the tests use the private sound system of tests/pw_integration.py
// and the stand-in devices of tests/fake_alsa_device.*.
//
// PCM only. DSD is not tried: a sound system's monitor carries no DSD, and DSD over PCM played
// back as PCM is no music either.
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/capture.h"
#include "engine/device_check.h"
#include "engine/system_audio.h"

namespace arietta {

class Player;

// The pattern: digital silence, then noise from a sequence of its own in each channel (so that a
// channel is known wherever it comes back, and every sample of it is a number nothing else
// makes), then silence again.
struct Pattern {
	AudioFormat format;              // PCM, 16 or 24 bits
	std::vector<int32_t> samples;    // interleaved, at the format's own scale (16 bits: -32768..32767)
	size_t lead = 0;                 // frames of silence before the noise
	size_t frames = 0;               // frames of noise
	size_t tail = 0;                 // frames of silence after it
	int32_t peak = 0;                // the largest number in it
	size_t total_frames() const { return lead + frames + tail; }
	// A frame of the noise (0 is its first) in a channel.
	int32_t at(size_t frame, uint32_t channel) const { return samples[(lead + frame) * format.channels + channel]; }
};

// `level_db`: the peaks, in dB below full scale (-40: quiet). `seconds`: how long the noise is.
Pattern make_pattern(const AudioFormat& format, double level_db = -40, double seconds = 2.0, uint64_t seed = 0x417269657474ull);
// The pattern as a WAV file (the way into the player, which plays it as it plays music).
bool write_pattern_wav(const Pattern& pattern, const std::string& path, std::string* error = nullptr);

// What became of the pattern.
struct Verdict {
	bool exact = false;              // every sample came back as it was sent, and nothing else did
	bool found = false;              // the pattern was found in what came back
	bool resampled = false;          // it came back at another rate
	double gain_db = 0;              // the gain on the way (where it is the same for every channel)
	unsigned bits_back = 0;          // the significant bits of what came back
	bool capture_narrower = false;   // the capture records fewer bits than the pattern has: below them nothing can be told
	uint64_t samples = 0;            // samples compared
	uint64_t differing = 0;          // ... of which not as sent
	std::vector<std::string> findings;   // what happened, a sentence each; empty when exact
	std::string summary;             // one line: "bit-perfect: ..." or what is most worth knowing
};

// Compares a recording with the pattern sent. Pure logic: tested on recordings made up for it.
Verdict judge_recording(const Pattern& sent, const Recording& heard);

struct SelfTestOptions {
	double level_db = -40;           // the pattern's peaks
	double seconds = 2.0;            // the noise at each try
	uint32_t rate = 0;               // only this rate, whether the output lists it or not (0: as the device check tries)
	unsigned bits = 0;               // only 16 or only 24 (0: both, as the device check tries)
	std::string capture;             // a capture device the listener chose (list_inputs); empty: the output's monitor
	std::string folder;              // where the pattern's files are written for the player (empty: the system's temporary folder)
	OutputOptions output;            // as for playing
};

struct SelfTestResult {
	AudioFormat tried;
	bool played = false;             // the player played it (it may still not have come back)
	std::string error;               // what the player or the recording said went wrong
	std::vector<std::string> notices;   // what the player said meanwhile
	std::string path;                // what the player says of the way (its path line)
	bool said_exact = false;         // the player said nothing touches the samples on the way
	std::string recorded_from;
	Verdict verdict;
	bool clean() const { return played && error.empty() && verdict.exact; }
};

// The formats tried: as the silent check tries them (check_tries), PCM only; or the one rate and
// the bits asked for.
std::vector<AudioFormat> self_test_tries(const DeviceCaps& caps, const SelfTestOptions& options);

// Runs the test on an output of a way (`id` empty on the shared way: the system's default).
// `configure` gives the player the listener's settings, as their music has them (the volume
// among them); "everything as DSD" is switched off for it, and said so. Every line goes to `say`
// as it comes; `stop` ends it between two tries or in the middle of one.
std::vector<SelfTestResult> self_test(Route route, const std::string& id, const SelfTestOptions& options, const std::function<void(Player&)>& configure,
                                      const std::function<void(const std::string&)>& say, const std::atomic<bool>& stop);

// What the listener is told before it begins.
std::string self_test_warning(double level_db);

}  // namespace arietta
