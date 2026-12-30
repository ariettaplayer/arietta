// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Ripping an audio CD: the disc read securely (engine/secure_read.h), checked against what other
// people's drives read from the same pressing (AccurateRip and the CUETools database), and
// written as files with their names, a cue sheet and a log that says how every track was read
// and why it can be trusted.
//
// **Read once where that is proof enough.** Every track is read, then checked against both
// databases; a track they prove (the same samples, to the bit, as rips from other drives) is
// done, but for the few sectors no database covers (the first five of the disc, the last five).
// Where they cannot prove it (a disc nobody submitted, no network, a sector read wrongly), the
// track is read a second time with the drive's cache emptied, and every sector that came two
// ways, or that the drive flagged, is read until one way of it has come three times. Then the
// databases are asked again. So a disc that others have ripped takes one reading, and one
// that nobody has is read twice and compared, as the strictest rippers always do.
//
// **The read offset is found from the disc** where it is in AccurateRip: a sector of several
// tracks is checked at every offset a drive may have, and where they agree with others' rips is the
// drive's offset, or that of another pressing (DriveTraits::offset_known false asks for that). So one
// disc settles it only together with the list of drives' offsets, or two discs that both have it.
//
// What goes on the internet, and only when ripping (`fetch` given): the disc's table of contents,
// to AccurateRip (www.accuraterip.com) and to the CUETools database (db.cuetools.net), plain
// HTTP as both serve it; the same for every copy of the pressing. Nothing is ever submitted.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/accuraterip.h"
#include "engine/ctdb.h"
#include "engine/encoder.h"
#include "engine/rip_drive.h"
#include "engine/secure_read.h"

namespace arietta {

struct RipTrackNames {
	std::string title, artist, composer;
};

// What the files are called and say. Where a field is empty the disc's own text or a plain
// "Track 3" stands.
struct RipNames {
	std::string album, album_artist, date, genre, label, catalogue;
	std::string musicbrainz_release, musicbrainz_disc;
	int disc = 0, discs = 0;
	std::vector<RipTrackNames> tracks;       // one for each audio track of the disc
	std::string picture;                     // an image file: the album's front cover, put into every file
};

// A GET of a plain HTTP address: the body, or false with the reason. Empty: nobody is asked.
using RipFetch = std::function<bool(const std::string& url, std::string& body, std::string& why)>;

struct RipOptions {
	std::string folder;                      // the album's folder is made in it
	EncodeAs as = EncodeAs::Flac;
	unsigned kbps = 0;
	bool one_file = false;                   // the whole disc in one file, its tracks in the cue sheet
	bool hidden_track = true;                // music before track 1 kept, as a track 0 of its own
	bool always_test = false;                // read twice even what the databases prove
	// Asked after each track's first reading: true, a track the databases do not prove is not read
	// a second time; only its sectors the drive flagged, could not give, gave from elsewhere, or in
	// which the music broke off into silence are read again until they agree. For a damaged disc
	// the drive reads slowly (it may be switched on while the rip runs). What goes unseen then: a
	// sector the drive gives wrongly without saying so, as long as no database can tell.
	std::function<bool()> read_once;
	ReadOptions reading;
	RipFetch fetch;
};

// How far a track can be trusted.
enum class RipVerdict {
	Accurate,          // the databases have rips of other drives with these very samples
	Agreed,            // not in them (or they disagree), but read twice alike, every doubt settled
	Doubtful,          // sectors that never came the same way three times, or not at all
	Stopped,           // not finished
	Repaired,          // put right with the CUETools database's parity, then proven (the disc's CRC, or the track's sums)
	Mended,            // put right as far as the parity reaches, which is not all of it: not proven
	ReadOnce           // read once for certain, every doubt settled: as chosen (RipOptions::read_once) and not in the databases, or
	                   // on a disc too short to empty the drive's memory before a second reading (RipTrack::unconfirmed)
};

struct RipTrack {
	int number = 0;                          // 0: music hidden before track 1
	std::string title, artist, composer, isrc;
	int32_t start = 0, end = 0;              // sectors (LSN) of what is in its file
	int32_t pause = 0;                       // sectors of the pause before it (its INDEX 00 to INDEX 01)
	bool preemphasis = false;
	double peak = 0;                         // of full scale
	uint32_t copy_crc = 0, test_crc = 0;     // CRC32 of the audio, first reading and second
	bool tested = false;                     // read twice (all of it, or what no database proved)
	int64_t sectors = 0, sectors_tested = 0; // read, and read again
	AccurateRipCrc ar;                       // what this rip's AccurateRip checksums are
	AccurateRipMatch ar_match;
	bool ar_pressing = false;                // AccurateRip has this pressing: the track's sector 450 as read is among its rips' sums
	int ctdb_confidence = 0;                 // rips in the CUETools database with this track's CRC
	std::vector<Suspect> suspects;
	std::vector<int32_t> unconfirmed;        // the sectors no database covers whose second reading may be the first again (SecureReader::unconfirmed)
	int64_t silent_frames = 0;
	std::vector<std::string> changes;        // the way the drive is read, changed in this track (DriveTraits::changes)
	int64_t stalls = 0;                      // SecureReader::stalls()
	RipVerdict verdict = RipVerdict::Stopped;
	int64_t repaired = 0;                    // samples put right with the database's parity
	std::string mending;                     // where it was tried and not done: why, in words
	std::string file;                        // where it was written (one_file: the disc's file)
	double seconds = 0;                      // how long reading it took, by the drive's clock
};

// What came of mending the rip with the CUETools database's parity.
struct RipRepair {
	bool tried = false;
	bool done = false;
	std::string said;                        // in words: what was put right, or why nothing was
	int64_t samples = 0;                     // put right in tracks then proven
	int64_t unproven = 0;                    // put right in tracks that could not be proven (Mended)
	bool guessed = false;                    // a column beyond the parity's checks was put right, proven by the databases
};

struct RipReport {
	bool ok = false;                         // every file written (whatever the verdicts)
	std::string problem;
	std::string folder;                      // the album's
	std::string folder_meant;                // where the names said, where files of the same names were: `folder` was taken instead
	std::vector<std::string> files;          // music, cue sheet, log
	DriveTraits traits;                      // as used (the offset as found)
	std::string offset_said;                 // where the offset is not settled: why, in words
	AccurateRipId ar_id;
	std::string ar_said;                     // what came of asking AccurateRip, in words
	CtdbResult ctdb;
	RipRepair repair;
	std::vector<int> pauses_unknown;         // tracks whose pause the sub-channel could not tell (damage there)
	int pregap_sectors = 0, pregap_unread = 0; // before track 1, where nothing but silence came: how many, and how many of them never came for certain
	std::vector<RipTrack> tracks;
	std::string log;                         // the text of the log file
	std::string cue;                         // the text of the cue sheet
	std::array<double, 10> seconds{};         // how long each stage took (RipStage's order), by the drive's clock
	double seconds_in_all = 0;
	RipDrive::Speeds speed_was, speed;      // the drive's speed as the rip found it, and as set for it
	int read_once_from = -1;                 // the first track read once (RipOptions::read_once), -1 none
};

// What a rip is doing, for a window to say in its own words.
enum class RipStage { Table, AccurateRip, Ctdb, Offset, Codes, Reading, Checking, ReadingAgain, Settling, Repairing };

struct RipProgress {
	RipStage stage = RipStage::Table;
	std::string doing;                       // "Reading track 3", in words
	int track = 0, tracks = 0;
	double part = 0;                         // of the whole rip, 0 to 1
	double pace = 0;                         // of the first readings so far, in times the music's pace (0: not known yet)
	double seconds_left = -1;                // worked out from what the rip has taken so far (-1: not known yet)
};

// What a rip has taken so far, for working out what is left (rip_time_left). Sectors are of the
// disc's tracks being ripped; seconds by the drive's clock.
struct RipTiming {
	int64_t sectors = 0;                     // of all the tracks
	int64_t finished = 0;                    // of the tracks done with
	int64_t copied = 0;                      // read the first time (the tracks done with, and of the one being read)
	double copying = 0;                      // the seconds that took
	double again = 0, settling = 0;          // the seconds of the tracks done with past their first reading
	double now_after = 0;                    // the seconds the track being read has spent past its first reading
	bool once = false;                       // the tracks to come are read once (RipOptions::read_once)
};
// The seconds a rip has left: its first readings at their pace so far, and as much past them for
// each track as the tracks done with took (before one is done: as long as its first reading, which
// is what reading it again takes; where they took longer, that counts the more the more of the disc is done
// with, since damage lies in places). -1 before anything has been read.
double rip_time_left(const RipTiming& timing);

// Rips the disc in the drive. `traits` is what is known of the drive (offset_known false: found
// from the disc where it can be; examine_drive() should have been run on it once). Stops when
// `progress` returns false (what was written so far stays, and the log says it was stopped).
RipReport rip_disc(RipDrive& drive, const DriveTraits& traits, const RipNames& names, const RipOptions& options,
                   const std::function<bool(const RipProgress&)>& progress = {});

// The cue sheet and the log of a rip (rip_disc writes them; here for the tests).
std::string rip_cue_sheet(const RipNames& names, const RipReport& report, const RipOptions& options, const std::string& mcn);
std::string rip_log(RipDrive& drive, const RipNames& names, const RipReport& report, const RipOptions& options, const std::string& mcn, bool subchannel,
                    bool finished);

// The folder an album goes into, and a track's file name in it (without the ending).
std::string rip_folder_name(const RipNames& names);
std::string rip_file_name(const RipNames& names, const RipTrack& track, bool various);

}  // namespace arietta
