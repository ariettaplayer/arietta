// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Audio CDs in a drive: which drives there are, whether a disc is in one, what is on it, and
// its tracks as sources (cd_toc.h has what needs no drive). Through libcdio, which reaches
// drives on Linux, Windows, macOS and the BSDs, and reads disc images (a cue sheet with its BIN
// file) as if they were discs: that is how the tests play a disc. The samples are read with
// libcdio's plain reads, ahead of what is played (cd_drive.cpp says why not with its paranoia).
//
// Built without libcdio, there are no drives (cd_drive_none.cpp).
#include <memory>
#include <string>
#include <vector>

#include "engine/cd_toc.h"
#include "engine/source.h"

namespace arietta {

// Whether reading audio CDs was built in.
bool cd_support();

// The drives of this computer, by the names the system opens them by ("/dev/sr0", "D:").
// ARIETTA_CD_DRIVES (names or cue sheets, ':' between; ';' on Windows) stands in for them: for
// tests and pictures only.
std::vector<std::string> cd_drives();

enum class DiscState {
	Gone,          // no such drive (any more)
	NoAccess,      // the system does not let this user open it
	Empty,         // no disc, or the tray is open
	NotReady,      // a disc is coming in or spinning up
	Disc,          // a disc that may hold audio
	NoAudio        // a disc with data only
};

// Asked often (every two seconds or so): it does not spin a disc up where the system can tell
// without, and reads nothing from the disc. `changed`, where given, says whether another disc
// may have come in since the last asking for that drive (the tray opened and closed meanwhile).
// `known`: the caller knows the disc of music in it, so unless it may have changed, its kind is
// not asked again (two commands to the drive instead of one for each track).
DiscState disc_state(const std::string& device, bool* changed = nullptr, bool known = false);

// What is written on a disc besides the music (CD-Text), album and tracks alike.
struct CdText {
	std::string title, performer, songwriter, composer, arranger, genre, message;
};

struct CdDisc {
	std::string device;
	std::string id, toc;                      // the catalogue's name for it and its table (cd_toc.h)
	std::vector<CdAudioTrack> tracks;         // the audio tracks to play, in order
	CdText text;                              // about the whole disc
	std::vector<CdText> track_text;           // one for each of `tracks` (empty fields where the disc says nothing)
	std::string barcode;                      // the disc's catalogue number (MCN), if it has one
	double seconds() const;
};

// Reads the table of contents and the texts (the disc spins up for it). False, with the reason in
// words, if it cannot be read or holds no audio track.
bool read_cd(const std::string& device, CdDisc& disc, std::string* why = nullptr);

// Opens the tray. False, with the reason, where the drive cannot or will not.
bool eject_cd(const std::string& device, std::string* why = nullptr);

// A track of a disc (TrackRef{cd_path(...), index}); throws SourceError if the drive holds another
// disc or none. The samples are 16-bit stereo at 44.1 kHz as on the disc, whatever its pre-emphasis.
// The drive is read up to 36 seconds ahead, across the ends of tracks, by a thread of its own
// shared by the open tracks of the disc. ARIETTA_CD_SLOW_DRIVE (milliseconds a read) and
// ARIETTA_CD_BAD_SECTORS (FROM-TO) make a drive slow or unreadable there: for tests only.
std::unique_ptr<Source> open_cd_track(const TrackRef& ref);

}  // namespace arietta
