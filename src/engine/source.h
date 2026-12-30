// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Source decodes one track into PCM or canonical DSD (see audio_format.h).
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/audio_format.h"
#include "engine/level.h"

namespace arietta {

struct TrackInfo {
	std::string title, artist, album, date, genre;
	unsigned track_number = 0;
	// What the file's tags say about how loud it is (ReplayGain), if they say it.
	LoudnessValues loudness;
};

// What to play: a file, or one track inside a multi-track file (SACD ISO).
struct TrackRef {
	std::string path;
	int subtrack = -1;   // ISO: 0-based track in the chosen area; -1 = whole file
	enum class Area { Stereo, Multichannel } area = Area::Stereo;
	// A part of the file only, in seconds (a track of a cue sheet; `subtrack` then counts the tracks
	// of the file). to = 0: to the end of the file.
	double from = 0, to = 0;
	// The cue sheet the listener opened that names it, where one was opened: what that says of it counts before what
	// another sheet says that lies nearer to the file (a set's sheet may lie anywhere above its music). "": looked for.
	std::string sheet = {};
	std::string label() const;  // "file.iso #3" or the file name
};

// What a file's audio is coded as, where a receiver can be handed it as it is (bitstream.h).
struct CodedStream {
	Coding coding = Coding::None;      // None: nothing of the kind (it is decoded here, or is PCM or DSD)
	uint32_t rate = 0, channels = 0;   // of the audio
	bool objects = false;              // it carries sounds with places of their own (Atmos)
	bool carried = false;              // it is carried in the samples of a PCM file, as on DTS CDs (carried.h)
};

class Source {
public:
	virtual ~Source() = default;
	virtual const AudioFormat& format() const = 0;
	virtual std::string codec() const = 0;        // "FLAC", "DSF", "DSDIFF (DST)", "SACD ISO (DSD)" ...
	virtual const TrackInfo& info() const = 0;
	virtual double duration() const = 0;          // seconds, 0 if unknown
	// Whether that is what the file says, to a moment, and no guess from its size and bit rate.
	virtual bool length_known() const { return duration() > 0; }
	// Fill up to max_bytes (rounded down to whole frames). Returns 0 at end of track. Throws on fatal errors.
	virtual size_t read(uint8_t* dst, size_t max_bytes) = 0;
	virtual bool seek(double seconds) = 0;
	// Pieces of the track read so far that were damaged and were skipped or replaced by silence.
	// What a piece is depends on the format (a frame, a packet, a disc sector).
	virtual uint64_t damaged_frames() const { return 0; }
	// Why some of what was read so far is silence though the file may hold it: the disk or the share did
	// not give it, and the source went on behind that place. In words, empty where everything came. (A
	// source that cannot go on throws instead.) What is made to be kept, a copy or a measurement, is not to
	// be made from such a track: the file may be read rightly another time.
	virtual std::string not_read() const { return {}; }
	// True if the file holds DSD but the decoder only gives us PCM made from it.
	virtual bool converted_from_dsd() const { return false; }
	// Decoded from a kind that keeps no samples of its own (MP3, AAC, Opus ...) into fractions: what
	// was near full scale in the master comes out above it here and there.
	virtual bool lossy() const { return false; }
	// The coded stream this source decodes, if a receiver could be given it undecoded
	// (open_bitstream in bitstream_source.h then gives the track in that form).
	virtual CodedStream coded_stream() const { return {}; }
	// read() gave nothing, and that is not the end: the audio has not come yet (a station on the
	// network that is slow to send). Ask again a little later.
	virtual bool waiting() const { return false; }
	// What it plays has other names from the audio last read on (a station says what song it
	// sends): true once, with the names in `info`.
	virtual bool retitled(TrackInfo&) { return false; }
	// After its end: it ended because what it reads became another kind of audio (a station that
	// came back at another rate, a recording that changes its rate), and the entry goes on in a
	// stream of that kind.
	virtual bool again() const { return false; }
	// Then: the source itself goes on with the other kind (format() is the new one), and `from` is
	// where in the track that begins, in seconds. False where it cannot (a station: the entry is
	// opened anew, as it is now).
	virtual bool go_on(double& /*from*/) { return false; }

	// Mastered with pre-emphasis, a treble boost to be undone (deemphasis.h): the disc says so,
	// or the sheet of its rip ("FLAGS PRE"). Set by whoever opens it (open_source).
	bool emphasised() const { return emphasised_; }
	void set_emphasised(bool on) { emphasised_ = on; }

private:
	bool emphasised_ = false;
};

struct SourceError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

// Open the right decoder for a track (by extension, then content). Throws SourceError.
std::unique_ptr<Source> open_source(const TrackRef& ref);

// A source that can take long to open (a station on the network) asks now and then whether
// whoever opens it on this thread still wants it, and if not gives up with OpeningGivenUp. The
// question is set for as long as an OpeningWatch lives.
struct OpeningGivenUp : SourceError {
	using SourceError::SourceError;
};
class OpeningWatch {
public:
	explicit OpeningWatch(std::function<bool()> given_up);
	~OpeningWatch();
	OpeningWatch(const OpeningWatch&) = delete;
	OpeningWatch& operator=(const OpeningWatch&) = delete;
};
bool opening_given_up();

// Expand a path into playable tracks: an SACD ISO becomes one TrackRef per track of the
// stereo area (multichannel if the disc has no stereo area, or if prefer_multichannel); a cue
// sheet, or an audio file with a cue sheet beside it, one per track of the sheet.
std::vector<TrackRef> expand_path(const std::string& path, bool prefer_multichannel = false);

}  // namespace arietta
