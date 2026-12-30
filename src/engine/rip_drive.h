// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A drive as a ripper needs it (secure_read.h reads with it): the sectors of a disc as the
// drive gives them, with the drive's own word on which bytes it could not correct (C2 error
// pointers), the sub-channel that says where each index of a track begins, the codes of
// the tracks (ISRC) and the disc (MCN), and who made the drive (its read offset is known by
// that).
//
// Through libcdio's MMC commands (READ CD), which reach drives on Linux, Windows, macOS and the
// BSDs. Where the system lets a program read the drive but send it no commands (Windows, to a
// program that may only read the device), plain reads of the audio are all there is: no error
// pointers, no sub-channel, and the log says so. A cue sheet with its BIN file is read as a
// drive that gives exactly the image: no
// offset, no error pointers, no sub-channel (the app's tests and pictures rip such images). The
// engine's tests have a drive of their own with every fault a real one has
// (tests/fake_rip_drive.h).
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/cd_drive.h"
#include "engine/cd_toc.h"

namespace arietta {

constexpr int kCdC2Bytes = 294;       // a bit for each byte of a sector

struct DriveIdentity {
	std::string vendor, model, revision;
	std::string name() const;         // "PLEXTOR DVDR PX-716A 1.11"
};

// One sector's Q sub-channel, as the drive formats it (12 bytes: control and kind, track, index,
// the time in the track, a zero, the time on the disc, a check of the twelve).
struct SubQ {
	bool ok = false;                  // its check agreed and it says where it is (kind 1)
	int control = 0;                  // 4 bits: audio, copy permitted, pre-emphasis ...
	int track = 0, index = 0;
	int32_t relative = 0;             // sectors from INDEX 01 of its track (counting down in the pause before)
	int32_t absolute = 0;             // its place as an LSN
};
SubQ parse_subq(const uint8_t q[12]);

// How a drive is asked for audio (drive_audition.h finds out which way suits it).
struct ReadWay {
	enum class By : uint8_t {
		ReadCd,                       // MMC's READ CD (0xBE)
		ReadCdda,                     // READ CD-DA (0xD8), which old drives know; audio alone
		System                        // the way the system plays a disc; audio alone
	};
	By by = By::ReadCd;
	int c2 = 294;                     // bytes of error pointers asked for with a sector: 0, 294, or 296 (a byte that
	                                  // says whether any is set, and one to fill up, beside them)
	int sectors = 16;                 // a command
	bool q_first = false;             // gives the Q before the pointers, not after them
	bool operator==(const ReadWay&) const = default;
	std::string words() const;        // "READ CD, 16 sectors a read, error pointers in 294 bytes"
};
// Every way there is, the one to be preferred first: with pointers, then without, then the last resorts.
std::vector<ReadWay> read_ways();
// The bytes a sector takes in an answer of such a way, and the answer taken apart: the audio, the
// pointers (294 bytes a sector whichever way they came) and the Q (12), where they were asked for.
int answer_bytes(const ReadWay& way, bool c2, bool q);
void take_apart(const uint8_t* answer, int count, const ReadWay& way, uint8_t* audio, uint8_t* c2, uint8_t* q);

// Sectors a drive gave after seconds, and whether as more than silence: what it gives of them at once afterwards comes
// from its memory, and is no better.
void note_slow(std::map<int32_t, bool>& slow, int32_t lsn, int count, const uint8_t* audio);

class RipDrive {
public:
	virtual ~RipDrive() = default;

	// How read_audio() asks from here on.
	void set_way(const ReadWay& way) { way_ = way; }
	const ReadWay& way() const { return way_; }

	virtual DriveIdentity identity() const = 0;
	virtual const CdToc& toc() const = 0;
	// The device it was opened from ("/dev/sr0", a cue sheet).
	virtual std::string device() const = 0;
	// How it is reached, in words for the log ("libcdio 2.4.0, its GNU/Linux driver"), and what
	// that leaves out where the drive takes no commands; empty where there is nothing to say.
	virtual std::string reached() const { return {}; }
	// A file is read, and no disc: it has no memory of its own that gives what it read wrongly again.
	virtual bool image() const { return false; }

	// `count` sectors of audio from `lsn` (which may lie in the pause before track 1, below 0, or
	// past the last track) into `audio`, count * 2352 bytes, low byte first. With `c2` (only where
	// c2() is true): the drive's error pointers into it, count * 294 bytes. With `q` (only where
	// q_with_audio() is true): the Q sub-channel that came with each sector, count * 12 bytes,
	// which says where on the disc that sector really is. False with the reason where the drive
	// failed or refused: a sector it cannot give at all, or a place it does not read.
	virtual bool read_audio(int32_t lsn, int count, uint8_t* audio, uint8_t* c2, uint8_t* q, std::string* why) = 0;
	// Whether the drive gives error pointers with the audio (asked of it once).
	virtual bool c2() = 0;
	// Whether the drive gives each sector's Q with its audio (in the same command, with the
	// pointers where it gives them), and how far the place the Q names lies from the sector asked
	// for where the disc reads well (`skew`, 0 on most drives). Asked of the drive once.
	virtual bool q_with_audio(int& skew) = 0;
	// The Q sub-channel the drive gives with the sector at `lsn`; false where it gives none.
	virtual bool read_q(int32_t lsn, uint8_t q[12]) = 0;
	// The track's recording code (12 letters) and the disc's catalogue number; empty where none.
	virtual std::string isrc(int track) = 0;
	virtual std::string mcn() = 0;
	// What the disc's CD-Text says of the disc and of each audio track (cd_audio_tracks' order);
	// false where it says nothing.
	virtual bool cd_text(CdText& disc, std::vector<CdText>& tracks) {
		(void)disc;
		(void)tracks;
		return false;
	}
	// The same audio the way playing a disc asks for it, through the system and without anything
	// beside it; false where there is no such way. (For drive_test.h.)
	virtual bool read_as_music(int32_t lsn, int count, uint8_t* audio) {
		(void)lsn;
		(void)count;
		(void)audio;
		return false;
	}
	// What came back with the last command: how the system took it and the drive's sense bytes, in
	// words for somebody who looks into a drive's faults; empty where there is nothing to say.
	virtual std::string last_answer() { return {}; }
	// The most sectors one command may ask for.
	virtual int largest_read() const = 0;
	// How fast it reads, in kilobytes a second (176 is the music's own pace); 0 as fast as it can.
	// What the drive makes of it is the drive's business.
	virtual void set_speed(int kbs) = 0;
	// The speed it reads at now and the highest it says it has, in kilobytes a second, from its
	// capabilities page (fields MMC has made obsolete, which drives still fill); 0 where it does
	// not say.
	struct Speeds {
		int now = 0, top = 0;
	};
	virtual Speeds speeds() { return {}; }
	// Seconds on a steady clock: how long reads took tells whether the drive answers from its cache.
	// A drive in the tests keeps a clock of its own.
	virtual double clock() = 0;

protected:
	ReadWay way_;
};

// Reads a read's worth of sectors with their Q at three places of the program and finds where the
// Q of most of them lies from the sector asked for (`skew`); false where the drive gives no Q with
// the audio or its Qs agree on nothing (nine in ten of those that can be read must). What a drive's
// q_with_audio() asks of it.
bool q_skew_of(RipDrive& drive, int& skew);

// How many bytes of CD-Text packs a drive's answer to READ TOC of format 5 holds: four bytes of
// head, then packs of 18 bytes; as many as the head says and the `held` bytes of the answer hold,
// whole packs only (a drive's word on its length is not believed beyond what it was given room for).
size_t cdtext_bytes(const uint8_t* reply, size_t held);

// Opens a drive (or a cue sheet of an image) for ripping. Null with the reason in words where it
// cannot be, or where audio CDs were not built in.
std::unique_ptr<RipDrive> open_rip_drive(const std::string& device, std::string* why = nullptr);

}  // namespace arietta
