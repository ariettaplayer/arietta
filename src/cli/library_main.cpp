// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta-library: the music library from the command line. Folders are added and scanned, and the
// library can be asked what it holds. The app will use the same library file.
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <chrono>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

#include "cli/terminal.h"
#include "engine/output_report.h"
#include "engine/drive_audition.h"
#include "engine/drive_test.h"
#include "engine/radio.h"
#include "engine/version.h"
#include "library/library.h"
#include "library/lyrics.h"
#include "library/loudness_job.h"
#include "library/convert.h"
#include "library/rip_drives.h"
#include "library/rip_job.h"
#include "engine/cd_drive.h"
#include "engine/rip_drive.h"
#include "library/names_job.h"
#include "library/paths.h"
#include "library/player_import.h"
#include "library/playlist_file.h"
#include "library/profile_backup.h"
#include "library/scanner.h"
#include "library/text.h"

using namespace arietta;

namespace {

const char* const kUsage =
	"usage: arietta-library [--db FILE] COMMAND    (or --version)\n"
	"  add FOLDER...        take folders into the library and scan them\n"
	"  backup create FOLDER [--state FILE]   back the library (--db, or the usual one), the queue,\n"
	"                       the settings that belong to no one computer, pictures, lyrics and\n"
	"                       filters up into a new folder (close Arietta first)\n"
	"  backup inspect FOLDER   check a backup against its manifest and say what it holds\n"
	"  backup restore FOLDER NEW   restore a backup into a new folder (see docs/backup.md)\n"
	"  remove FOLDER [--yes]   take a folder out of the library. The files stay where they are, but the\n"
	"                       ratings, play counts, notes, corrections and places of their tracks go\n"
	"                       with it: where there are any, it says so and does it with --yes only\n"
	"  scan                 bring the library up to date with its folders\n"
	"  status               what the library holds\n"
	"  search WORDS...      artists, albums and tracks; words may be cut short, in any order\n"
	"  albums [WORDS...]    the albums, or those that match\n"
	"  album NUMBER         the tracks of an album (the number is the one 'albums' shows)\n"
	"  artists              the album artists\n"
	"  genres               the genres\n"
	"  folder [PATH]        what is in a folder of the library\n"
	"  unreadable           files that could not be read at the last scans\n"
	"  loudness [--again]   measure how loud the music is, for playing it equally loud (only what\n"
	"                       is new, or with --again everything; it can be stopped with Ctrl+C)\n"
	"  where RULE           the tracks a rule finds: where 'rating >= 4 and not played in 30 days'\n"
	"                       (docs/rules.md in Arietta's sources says what a rule can say)\n"
	"  smart NAME RULE      make a playlist that keeps itself by a rule, or give one another rule\n"
	"  playlists            the playlists, each with a number\n"
	"  playlist NAME        what is in a playlist (its name or its number)\n"
	"  import FILE [NAME]   take a playlist file (M3U) in as a playlist\n"
	"  from-player [WHAT] [--write]   ratings, plays and playlists from another player: without\n"
	"                       WHAT the players whose records are found; WHAT is one of them\n"
	"                       (strawberry, rhythmbox, kodi...) or a record's file. Without --write\n"
	"                       it only says what it would take in. The record is only read.\n"
	"  ratings-from-files   read the files again for the ratings other programs wrote into them\n"
	"                       (only those not read since this version), then scan\n"
	"  export NAME FILE     write a playlist as a file other players read (M3U, UTF-8)\n"
	"  playlist-remove NAME remove a playlist (the music stays)\n"
	"  stations             the stations of internet radio kept, each with a number\n"
	"  station-add NAME URL keep a station (an http or https address)\n"
	"  station-remove N     forget the station of that number\n"
	"  correct N [K] FIELD=VALUE...   put right what album N (or its track K, counted as 'album N'\n"
	"                       lists them) is called: title, artist, album, albumartist, composer,\n"
	"                       genre, date, track, disc. Kept in the library; no file is changed.\n"
	"  uncorrect N [K]      back to what the files say\n"
	"  write-names [N [K]] [--write]   what was put right, written into the files' own tags (of\n"
	"                       album N, its track K, or everything). Without --write it only says\n"
	"                       what it would do. Each file is written as a copy that is checked\n"
	"                       (names, every other tag, the audio sample for sample) before it\n"
	"                       takes the file's place; disc images are never written to.\n"
	"  write-ratings [N [K]] [--write]   the library's ratings written into the files, the same\n"
	"                       way, where other programs look for them (ID3's POPM, FMPS_RATING)\n"
	"  write-loudness [N [K]] [--write]   the loudness Arietta measured written into the files\n"
	"                       the same way, as ReplayGain's tags (R128 gains in Opus files), for\n"
	"                       other players; DSD files are left alone\n"
	"  convert --to FOLDER [--as KIND] [--kbps N] [--rate HZ] [--bits 16|24] [--stereo] [--again]\n"
	"          [--in-step] (--album N | --track N | --playlist NAME)...\n"
	"                       the tracks written as files of another kind into FOLDER/Artist/Album/,\n"
	"                       with their names and their album's picture: KIND is flac (the usual),\n"
	"                       alac, wav, opus, aac or mp3; --rate is the highest rate (88.2 kHz goes\n"
	"                       to 44.1); --stereo mixes more channels down; a playlist also gets an\n"
	"                       M3U file in FOLDER. What was made is noted in FOLDER: run again, only\n"
	"                       what is new or changed is made (all of it with --again), and with\n"
	"                       --in-step what was made for these albums and playlists and is no\n"
	"                       longer part of them is removed (never a file Arietta did not make)\n"
	"  rip --to FOLDER [--drive DEVICE] [--as KIND] [--kbps N] [--one-file] [--test-all | --once]\n"
	"          [--offset N] [--no-hidden-track] [--offline] [--album TITLE] [--artist NAME]\n"
	"          [--disc N --discs M]\n"
	"                       the audio CD in the drive, read securely into FOLDER/Artist/Album/ with\n"
	"                       a cue sheet and a log: each track is read once where AccurateRip or the\n"
	"                       CUETools database prove it, and read again with the drive's cache\n"
	"                       emptied where they do not (every track with --test-all), a sector that\n"
	"                       came two ways until one way comes three times. --once, for a damaged\n"
	"                       disc a drive reads slowly: no track is read a second time, only the\n"
	"                       sectors the drive flagged or could not give, or in which the music broke\n"
	"                       off into silence (a sector it reads wrongly without saying so goes\n"
	"                       unseen, unless a database tells). Both databases are asked\n"
	"                       by the disc's table of contents (not with --offline). --offset N sets\n"
	"                       the drive's read offset; otherwise it is found on the disc, or taken\n"
	"                       from what the drive was found to do before (kept beside the library).\n"
	"                       The names are the disc's own (CD-Text) unless given; --disc N --discs M\n"
	"                       for a disc of a set (its files are then \"N-01 ...\"). A rip never\n"
	"                       replaces a file: where one of its names is there, it goes into\n"
	"                       \"Album (2)\" and so on. Ctrl+C stops it.\n"
	"  drive-test [--drive DEVICE] [--log FILE]   reads one stretch of the audio CD in the drive in\n"
	"                       many ways (speeds, sizes, with and without error pointers) and says\n"
	"                       where the drive stalls or gives nothing: a few minutes, without a sound,\n"
	"                       and nothing is ripped. For a drive that rips slowly or wrongly.\n"
	"  listened [DAYS]      what was listened to, in all or in the last so many days: how long,\n"
	"                       what most, and the latest\n"
	"  lyrics FILE          the words of a song as Arietta finds them, beside the file (.lrc, .txt)\n"
	"                       or in its tags; needs no library\n"
	"The library file is ~/.local/share/arietta/library.db unless --db or ARIETTA_LIBRARY says otherwise.\n";

std::string length_text(double seconds) {
	const long s = (long)(seconds + 0.5);
	char text[32];
	if (s >= 3600) std::snprintf(text, sizeof text, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	else std::snprintf(text, sizeof text, "%ld:%02ld", s / 60, s % 60);
	return text;
}

std::string size_text(int64_t bytes) {
	char text[32];
	if (bytes >= (int64_t)1 << 40) std::snprintf(text, sizeof text, "%.2f TiB", (double)bytes / (double)((int64_t)1 << 40));
	else if (bytes >= 1 << 30) std::snprintf(text, sizeof text, "%.1f GiB", (double)bytes / (1 << 30));
	else std::snprintf(text, sizeof text, "%.0f MiB", (double)bytes / (1 << 20));
	return text;
}

// A playlist by its number or its name; 0 and a word about it if there is none. To look at one the nearest name will do
// ("C?" for "C#"); `exactly`: where something is changed or removed by it, only its own.
int64_t playlist_named(Library& library, const std::string& said, bool exactly = false) {
	PlaylistRow row, other;
	const bool number = !said.empty() && std::all_of(said.begin(), said.end(), [](char c) { return c >= '0' && c <= '9'; });
	int64_t nearest = 0;
	const int64_t id = library.find_playlist(said, false, &nearest);
	if (number && library.playlist(std::atoll(said.c_str()), row)) {
		if (!exactly || id == 0 || id == row.id) return row.id;
		std::fprintf(stderr, "arietta-library: %s is the number of \"%s\" and the name of another, number %lld: nothing is done, since either could be meant\n", said.c_str(), row.name.c_str(), (long long)id);
		return 0;
	}
	if (id != 0) return id;
	if (nearest != 0 && !exactly) return nearest;
	std::fprintf(stderr, "arietta-library: there is no playlist called \"%s\" ('arietta-library playlists' lists them)\n", said.c_str());
	if (nearest != 0 && library.playlist(nearest, other)) std::fprintf(stderr, "Did you mean \"%s\" (number %lld)?\n", other.name.c_str(), (long long)other.id);
	return 0;
}

std::string joined(char** words, int count) {
	std::string out;
	for (int i = 0; i < count; ++i) out += (out.empty() ? "" : " ") + std::string(words[i]);
	return out;
}

void print_album(const AlbumRow& a) {
	std::string what = a.format;
	if (a.channels > 2) what += ", " + std::to_string(a.channels) + " ch";
	std::printf("%6lld  %s - %s%s  (%d tracks%s, %s, %s)\n", (long long)a.id, a.artist.c_str(), a.title.c_str(),
	            a.year ? (" [" + std::to_string(a.year) + "]").c_str() : "", a.tracks, a.discs > 1 ? (", " + std::to_string(a.discs) + " discs").c_str() : "",
	            length_text(a.seconds).c_str(), what.c_str());
}

// A text that is no rule, with a mark under the place where it stops being one.
void print_rule_error(const std::string& rule, const QueryError& error) {
	std::fprintf(stderr, "arietta-library: this is not a rule: %s\n  %s\n  %*s^\n", error.what.c_str(), rule.c_str(), (int)std::min(error.at, rule.size()), "");
}

void print_track(const TrackRow& t, bool with_album) {
	std::string number;
	if (t.track > 0) {
		char text[32];
		if (t.disc > 0) std::snprintf(text, sizeof text, "%d-%02d", t.disc, t.track);
		else std::snprintf(text, sizeof text, "%02d", t.track);
		number = text;
	}
	std::string line = "  " + number + (number.empty() ? "" : "  ") + t.title;
	if (!t.artist.empty() && t.artist != t.album_artist) line += " - " + t.artist;
	if (with_album && !t.album.empty()) line += "  [" + t.album + "]";
	std::printf("%s  (%s, %s)\n", line.c_str(), length_text(t.seconds).c_str(), t.format_label().c_str());
}

int scan_and_report(Library& library, int64_t only_root) {
	const bool terminal = isatty(STDERR_FILENO);
	ScanOptions options;
	options.only_root = only_root;
	size_t shown = 0;
	options.progress = [&](const ScanProgress& p) {
		if (!terminal) return;
		if (p.stage == ScanProgress::Stage::Listing) {
			if (p.found < shown + 200 && p.found != 0) return;
			shown = p.found;
			std::fprintf(stderr, "\r\033[Klooking through the folders: %zu files", p.found);
		} else if (p.stage == ScanProgress::Stage::Reading) {
			std::fprintf(stderr, "\r\033[Kreading %zu of %zu new or changed files", p.read, p.to_read);
		} else {
			std::fprintf(stderr, "\r\033[Kputting the albums together");
		}
		std::fflush(stderr);
	};
	const ScanResult r = scan(library, options);
	if (terminal) std::fprintf(stderr, "\r\033[K");
	std::printf("%zu audio files in the folders: %zu new, %zu changed, %zu moved or renamed, %zu back, %zu gone, %zu as before  (%.1f s)\n", r.found, r.added, r.changed,
	            r.moved, r.back, r.missing, r.unchanged, r.seconds);
	for (const auto& [folder, why] : r.skipped_roots) std::printf("left alone: %s (%s)\n", folder.c_str(), why.c_str());
	for (const std::string& folder : r.unlisted) std::printf("could not be read: %s (the files the library knows there are left as they were)\n", folder.c_str());
	for (const std::string& file : r.unseen) std::printf("could not be looked at: %s (what the library knows of it is left as it was)\n", file.c_str());
	for (const std::string& name : r.nameless) std::printf("left out: %s (part of its name is not a letter; give it another name)\n", name.c_str());
	if (!r.unreadable.empty()) std::printf("%zu of the files read could not be made sense of ('arietta-library unreadable' lists them)\n", r.unreadable.size());
	if (!r.isolated) std::printf("note: the helper program arietta-probe was not found; the files were read without it\n");
	if (r.cancelled) std::printf("the scan was stopped before it was done\n");
	return 0;
}

}  // namespace

int main(int argc, char** argv) {
	arietta::cli::prepare_console();
	std::string db_path;
	int at = 1;
	if (at + 1 < argc && std::strcmp(argv[at], "--db") == 0) {
		db_path = argv[at + 1];
		at += 2;
	}
	if (at < argc && std::strcmp(argv[at], "--version") == 0) {
		std::printf("arietta-library %s\n", arietta::arietta_version().c_str());
		return 0;
	}
	if (at >= argc || std::strcmp(argv[at], "--help") == 0 || std::strcmp(argv[at], "-h") == 0) {
		std::fputs(kUsage, at >= argc ? stderr : stdout);
		return at >= argc ? 2 : 0;
	}
	const std::string command = argv[at++];
	char** rest = argv + at;
	const int count = argc - at;
	// The words of a song are read from the file and what lies beside it: no library is opened for that.
	if (command == "lyrics" && count == 1) {
		TrackRef ref;
		ref.path = std::filesystem::absolute(rest[0]).generic_string();
		const Lyrics lyrics = find_lyrics(ref);
		if (lyrics.empty()) {
			std::printf("no words found for %s\n", rest[0]);
			return 1;
		}
		std::printf("from %s%s\n\n", lyrics.from.c_str(), lyrics.timed ? ", with times" : "");
		for (const LyricLine& line : lyrics.lines) {
			std::string words = line.text;
			for (size_t at = words.find('\n'); at != std::string::npos; at = words.find('\n', at + 10)) words.replace(at, 1, "\n          ");
			if (!lyrics.timed) std::printf("%s\n", words.c_str());
			else if (line.at < 0) std::printf("          %s\n", words.c_str());
			else std::printf("%3d:%05.2f  %s\n", (int)(line.at / 60), line.at - 60.0 * (int)(line.at / 60), words.c_str());
		}
		return 0;
	}
	if (command == "drive-test") {
		std::string device, log;
		for (int i = 0; i < count; ++i) {
			const std::string a = rest[i];
			if (a == "--drive" && i + 1 < count) device = rest[++i];
			else if (a == "--log" && i + 1 < count) log = rest[++i];
			else {
				std::fprintf(stderr, "drive-test: what is %s?\n", a.c_str());
				return 2;
			}
		}
		if (device.empty()) {
			const std::vector<std::string> drives = cd_drives();
			if (drives.empty()) {
				std::fputs("no optical drive was found (name one with --drive)\n", stderr);
				return 1;
			}
			device = drives.front();
		}
		std::FILE* file = nullptr;
		if (!log.empty() && !(file = std::fopen(log.c_str(), "wb"))) {
			std::fprintf(stderr, "%s cannot be written\n", log.c_str());
			return 1;
		}
		const auto say = [&](const std::string& line) {
			std::printf("%s\n", line.c_str());
			std::fflush(stdout);
			if (file) {
				std::fprintf(file, "%s\n", line.c_str());
				std::fflush(file);
			}
		};
		std::string why;
		std::unique_ptr<RipDrive> drive = open_rip_drive(device, &why);
		if (!drive) {
			say(device + ": " + why);
			if (file) std::fclose(file);
			return 1;
		}
		std::string head = report_head();
		if (const size_t at = head.find(": a report about an output"); at != std::string::npos) head.replace(at, 26, ": a test of a CD drive");
		say(head);
		say("Drive: " + drive->identity().name() + " (" + device + "), through " + drive->reached());
		const RipDrive::Speeds speed = drive->speeds();
		say("Speed: now " + std::to_string(speed.now) + " kB/s, at most " + std::to_string(speed.top) + "; error pointers " + (drive->c2() ? "given" : "not given"));
		const std::vector<CdAudioTrack> tracks = cd_audio_tracks(drive->toc());
		// In the longest track, away from its beginning: music, not the silence between two.
		const CdAudioTrack* longest = &tracks.front();
		for (const CdAudioTrack& t : tracks)
			if (t.end - t.start > longest->end - longest->start) longest = &t;
		const int length = longest->end - longest->start, sectors = std::min(528, length);
		const int32_t from = longest->start + std::min(1500, (length - sectors) / 2);
		const std::vector<DriveWay> ways = drive_ways();
		const Audition a = audition(*drive);
		say(a.sure ? "The ripper reads this drive by " + a.way.words() + (a.q ? ", its Q sub-channel with the audio" : "") : "No stretch of this disc read alike twice, so the ripper could not choose a way");
		if (a.sure) say("Tried for it: " + a.words());
		say("Reading " + std::to_string(sectors) + " sectors from " + std::to_string(from) + " in " + std::to_string(ways.size()) + " ways (seven minutes at most):");
		const std::vector<DriveWayResult> all = test_drive(*drive, ways, from, sectors, 35, [&](const DriveWayResult& r) { say(drive_way_text(r)); });
		say(drive_test_words(all));
		if (file) {
			std::fclose(file);
			std::printf("Kept in %s\n", log.c_str());
		}
		return 0;
	}
	// A disc is ripped without the library: only the file of drives beside it is used.
	if (command == "rip") {
		RipOptions options;
		std::string device, album, artist;
		bool offline = false, offset_given = false;
		int offset = 0, disc = 0, discs = 0;
		for (int i = 0; i < count; ++i) {
			const std::string a = rest[i];
			const bool has_value = i + 1 < count;
			if (a == "--one-file") options.one_file = true;
			else if (a == "--test-all") options.always_test = true;
			else if (a == "--once") options.read_once = [] { return true; };
			else if (a == "--no-hidden-track") options.hidden_track = false;
			else if (a == "--offline") offline = true;
			else if (!has_value) {
				std::fprintf(stderr, "%s wants a value after it\n", a.c_str());
				return 2;
			} else if (a == "--to") options.folder = rest[++i];
			else if (a == "--drive") device = rest[++i];
			else if (a == "--album") album = rest[++i];
			else if (a == "--artist") artist = rest[++i];
			else if (a == "--disc") disc = (int)std::clamp(std::atol(rest[++i]), 0L, 99L);
			else if (a == "--discs") discs = (int)std::clamp(std::atol(rest[++i]), 0L, 99L);
			else if (a == "--kbps") options.kbps = (unsigned)std::clamp(std::atol(rest[++i]), 0L, 1000L);
			else if (a == "--offset") {
				offset = (int)std::clamp(std::atol(rest[++i]), -5000L, 5000L);
				offset_given = true;
			} else if (a == "--as") {
				const EncodeKind* kind = encode_kind(rest[++i]);
				if (!kind) {
					std::fprintf(stderr, "no such kind of file: %s (flac, alac, wav, opus, aac or mp3)\n", rest[i]);
					return 2;
				}
				if (!can_encode(kind->as)) {
					std::fprintf(stderr, "this FFmpeg cannot make %s files (it has no encoder %s)\n", kind->name, kind->encoder);
					return 1;
				}
				options.as = kind->as;
			} else {
				std::fprintf(stderr, "rip: what is %s?\n", a.c_str());
				return 2;
			}
		}
		if (options.folder.empty()) {
			std::fputs("rip wants --to FOLDER\n", stderr);
			return 2;
		}
		if (device.empty()) {
			const std::vector<std::string> drives = cd_drives();
			if (drives.empty()) {
				std::fputs("no optical drive was found (name one with --drive)\n", stderr);
				return 1;
			}
			device = drives.front();
		}
		std::string why;
		std::unique_ptr<RipDrive> drive = open_rip_drive(device, &why);
		if (!drive) {
			std::fprintf(stderr, "%s: %s\n", device.c_str(), why.c_str());
			return 1;
		}
		RipNames names;
		CdText disc_text;
		std::vector<CdText> track_text;
		if (drive->cd_text(disc_text, track_text)) {
			names.album = disc_text.title;
			names.album_artist = disc_text.performer;
			names.genre = disc_text.genre;
			for (const CdText& t : track_text) names.tracks.push_back({t.title, t.performer, t.composer});
		}
		if (!album.empty()) names.album = album;
		if (!artist.empty()) names.album_artist = artist;
		if (disc > 0 || discs > 0) {
			if (disc < 1 || discs < 2 || disc > discs) {
				std::fputs("--disc N --discs M: the disc's place in its set, from 1 to M, of 2 or more\n", stderr);
				return 2;
			}
			names.disc = disc;
			names.discs = discs;
		}
		if (!offline) options.fetch = plain_fetch();
		const std::string memory = drive_memory_path(db_path.empty() ? library_in_use() : db_path);
		// Told to end from here on: with the read the drive is in, whatever it is read for.
		static std::atomic<bool> stop{false};
		std::signal(SIGINT, [](int) { stop = true; });
		std::signal(SIGTERM, [](int) { stop = true; });
		std::string how;
		std::printf("Drive: %s (%s)\n", drive->identity().name().c_str(), device.c_str());
		if (const std::string way = drive->reached(); !way.empty()) std::printf("  through %s\n", way.c_str());
		std::printf("Finding out what the drive does...\n");
		std::fflush(stdout);
		DriveTraits traits = prepare_drive(*drive, memory, options.fetch, &how, [] {
			std::printf("  trying how this drive is best read (once)...\n");
			std::fflush(stdout);
		}, [] { return stop.load(); });
		if (stop) {
			std::fputs("stopped\n", stderr);
			return 1;
		}
		if (offset_given) {
			traits.offset = offset;
			traits.offset_known = true;
			traits.offset_from = "given";
		}
		std::printf("  %s: offset %+d (%s), %s, %s\n", how.c_str(), traits.offset, traits.offset_from.empty() ? "to be found" : traits.offset_from.c_str(),
		            traits.caches ? (traits.cache_sectors > 0 ? ("a cache of about " + std::to_string(traits.cache_sectors) + " sectors").c_str() : "a cache") : "no cache",
		            traits.c2 ? "error pointers" : "no error pointers");
		std::printf("  %s\n", traits.way.words().c_str());
		std::string last, last_doing;
		const bool console = isatty(fileno(stdout));
		const RipReport report = rip_disc(*drive, traits, names, options, [&](const RipProgress& p) {
			char line[200], left[64] = "";
			if (p.seconds_left >= 0) {
				// Whole minutes: a console line that changes every second is hard to read.
				const long minutes = std::lround(p.seconds_left / 60);
				if (minutes >= 60) std::snprintf(left, sizeof left, "  about %ld h %02ld min left", minutes / 60, minutes % 60);
				else std::snprintf(left, sizeof left, "  about %ld min left", std::max(1L, minutes));
			}
			std::snprintf(line, sizeof line, "\r%-50s %3d %%%-26s", p.doing.c_str(), (int)(p.part * 100 + 0.5), left);
			if (console && line != last) {
				std::fputs(line, stdout);
				std::fflush(stdout);
				last = line;
			} else if (!console && p.doing != last_doing) {
				std::printf("%s\n", p.doing.c_str());
				std::fflush(stdout);
			}
			last_doing = p.doing;
			return !stop.load();
		});
		if (console) std::printf("\n");
		remember_drive(memory, drive->identity(), report.traits);
		for (const RipTrack& t : report.tracks) {
			const char* verdict = t.verdict == RipVerdict::Accurate   ? "accurate"
			                      : t.verdict == RipVerdict::Repaired ? "repaired with the CUETools database"
			                      : t.verdict == RipVerdict::Mended   ? "MENDED as far as the parity reaches, not proven"
			                      : t.verdict == RipVerdict::Agreed   ? "read twice alike"
			                      : t.verdict == RipVerdict::ReadOnce ? "read once (not proven)"
			                      : t.verdict == RipVerdict::Doubtful ? "DOUBTFUL"
			                                                          : "not finished";
			std::string proof;
			if (t.ar_match.accurate()) proof += " AccurateRip " + std::to_string(t.ar_match.confidence);
			if (t.ctdb_confidence > 0) proof += " CTDB " + std::to_string(t.ctdb_confidence);
			std::printf("  %2d  %-40.40s %s%s\n", t.number, t.title.empty() ? (t.number ? "" : "(hidden track)") : t.title.c_str(), verdict, proof.c_str());
		}
		if (report.pregap_unread > 0)
			std::printf("%d of the %d sectors before track 1 could not be read: if music is hidden there, it is missing from this rip\n", report.pregap_unread, report.pregap_sectors);
		if (report.repair.tried) std::printf("Mending with the CUETools database: %s%s\n", report.repair.done ? "" : "not done, ", report.repair.said.c_str());
		std::printf("%s\n", report.folder.c_str());
		if (!report.ok) {
			std::fprintf(stderr, "the rip %s\n", report.problem == "stopped" ? "was stopped" : ("failed: " + report.problem).c_str());
			return 1;
		}
		bool doubtful = false;
		for (const RipTrack& t : report.tracks) doubtful = doubtful || t.verdict == RipVerdict::Doubtful || t.verdict == RipVerdict::Mended;
		return doubtful ? 3 : 0;
	}
	// A profile is backed up and restored without opening the library as a library: a copy of
	// its file is made, and what is restored is only read.
	if (command == "backup") {
		std::string action = count > 0 ? rest[0] : "";
		std::vector<std::string> words;
		std::string library = db_path, state;
		for (int i = 1; i < count; ++i) {
			const std::string a = rest[i];
			if ((a == "--library" || a == "--state") && i + 1 < count) (a == "--library" ? library : state) = rest[++i];
			else if (!a.empty() && a[0] == '-') words.push_back("?");
			else words.push_back(a);
		}
		try {
			BackupSummary summary;
			if (action == "create" && words.size() == 1) {
				std::filesystem::path db = library.empty() ? std::filesystem::path(default_library_path(false)) : std::filesystem::path(library);
				std::filesystem::path session = state.empty() ? default_state_path() : std::filesystem::path(state);
				if (library.empty() && state.empty()) std::tie(db, session) = selected_profile(db, session);
				summary = back_up_profile(db, session, words[0]);
			} else if (action == "inspect" && words.size() == 1) summary = inspect_backup(words[0]);
			else if (action == "restore" && words.size() == 2) summary = restore_backup(words[0], words[1]);
			else {
				std::fputs(kUsage, stderr);
				return 2;
			}
			std::printf("%s\n", summary.json().c_str());
			return 0;
		} catch (const BackupError& e) {
			std::fprintf(stderr, "arietta-library: %s\n", e.what());
			return 1;
		}
	}
	try {
		Library library(db_path.empty() ? library_in_use() : db_path);
		if (command == "add") {
			if (count == 0) {
				std::fputs(kUsage, stderr);
				return 2;
			}
			for (int i = 0; i < count; ++i) {
				std::error_code ec;
				const std::filesystem::path folder = std::filesystem::canonical(rest[i], ec);
				if (ec || !std::filesystem::is_directory(folder, ec)) {
					std::fprintf(stderr, "arietta-library: not a folder: %s\n", rest[i]);
					return 1;
				}
				library.add_root(folder.generic_string());
			}
			return scan_and_report(library, 0);
		}
		if (command == "remove" && (count == 1 || (count == 2 && (std::string(rest[0]) == "--yes" || std::string(rest[1]) == "--yes")))) {
			const bool really = count == 2;
			const char* const named = really && std::string(rest[0]) == "--yes" ? rest[1] : rest[0];
			std::error_code ec;
			std::filesystem::path folder = std::filesystem::canonical(named, ec);
			if (ec) folder = named;                                // a folder that is gone can still be taken out
			for (const Library::Root& r : library.roots())
				if (r.path == folder.generic_string()) {
					if (const int64_t own = really ? 0 : library.tracks_of_ones_own(r.id); own > 0) {
						std::fprintf(stderr,
						             "arietta-library: nothing has been taken out. %lld %s in this folder %s something of yours: ratings, play\n"
						             "counts, notes, corrections, where a long track was left or editions you grouped. It goes with the\n"
						             "folder, and does not come back when the folder is added again.\n"
						             "To do it: the same command with --yes\n"
						             "If the music has only moved, leave the folder in the library: Arietta offers \"Find it elsewhere\"\n"
						             "beside a folder that is gone from its place (Settings, Library), and keeps all of that.\n"
						             "If you have added the new place already, take that one out first: a folder moves only to\n"
						             "a place that is no folder of the library.\n",
						             (long long)own, own == 1 ? "track" : "tracks", own == 1 ? "has" : "have");
						return 1;
					}
					library.remove_root(r.id);
					std::printf("taken out of the library: %s\n", r.path.c_str());
					return 0;
				}
			std::fprintf(stderr, "arietta-library: not a folder of the library: %s\n", named);
			return 1;
		}
		if (command == "scan") return scan_and_report(library, 0);
		if (command == "status") {
			const LibrarySummary s = library.summary();
			for (const Library::Root& r : library.roots()) std::printf("folder  %s\n", r.path.c_str());
			std::printf("%lld tracks on %lld albums by %lld album artists; %s of music in %lld files (%s)\n", (long long)s.tracks, (long long)s.albums,
			            (long long)s.artists, length_text(s.seconds).c_str(), (long long)s.files, size_text(s.bytes).c_str());
			std::string kinds;
			for (const auto& [format, tracks] : s.formats) kinds += (kinds.empty() ? "" : ", ") + format + " " + std::to_string(tracks);
			if (!kinds.empty()) std::printf("tracks by kind of file: %s\n", kinds.c_str());
			if (s.unreadable_files) std::printf("%lld files could not be read\n", (long long)s.unreadable_files);
			if (s.missing_files) std::printf("%lld files are missing (kept for 30 days in case they come back, and for as long as their folder is there and empty)\n", (long long)s.missing_files);
			const Library::LoudnessCount l = library.loudness_count();
			if (l.tracks > 0)
				std::printf("loudness: measured for %lld of %lld tracks%s\n", (long long)l.measured, (long long)l.tracks,
				            l.from_tags > 0 ? (", stated by the tags of " + std::to_string(l.from_tags) + " more").c_str() : "");
			return 0;
		}
		if (command == "loudness" && (count == 0 || (count == 1 && std::string(rest[0]) == "--again"))) {
			MeasureOptions options;
			options.again = count == 1;
			static std::atomic<bool> stop{false};
			std::signal(SIGINT, [](int) { stop = true; });
			std::signal(SIGTERM, [](int) { stop = true; });
			options.cancelled = [] { return stop.load(); };
			const bool terminal = isatty(STDERR_FILENO);
			auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
			options.progress = [&](const MeasureProgress& p) {
				const auto now = std::chrono::steady_clock::now();
				if (!terminal || p.tracks == 0 || (now - last < std::chrono::milliseconds(200) && p.tracks_done < p.tracks)) return;
				last = now;
				std::fprintf(stderr, "\r\033[K%zu of %zu tracks, %zu of %zu albums  %s", p.tracks_done, p.tracks, p.albums_done, p.albums, p.current.substr(0, 50).c_str());
			};
			const MeasureResult r = measure_library(library, options);
			if (terminal) std::fprintf(stderr, "\r\033[K");
			if (r.tracks == 0 && r.problems.empty() && !r.cancelled) {
				std::printf("nothing to measure: every track has its loudness\n");
				return 0;
			}
			std::printf("%zu tracks on %zu albums measured: %s of music in %.0f s", r.tracks, r.albums, length_text(r.music_seconds).c_str(), r.seconds);
			if (r.seconds > 0.5) std::printf(" (%.0f times as fast as it plays)", r.music_seconds / r.seconds);
			std::printf("\n");
			for (const auto& [track, why] : r.problems) std::printf("not measured: %s\n    %s\n", track.c_str(), why.c_str());
			if (!r.isolated) std::printf("note: the helper program arietta-probe was not found; the tracks were measured without it\n");
			if (r.cancelled) std::printf("stopped before it was done; what was measured is kept\n");
			return 0;
		}
		if (command == "search" && count > 0) {
			const SearchResult found = library.search(joined(rest, count), 30);
			if (!found.people.empty()) std::printf("Artists\n");
			for (const PersonRow& p : found.people) std::printf("  %s  (%d albums, %d tracks)\n", p.name.c_str(), p.albums, p.tracks);
			if (!found.albums.empty()) std::printf("Albums\n");
			for (const AlbumRow& a : found.albums) print_album(a);
			if (!found.tracks.empty()) std::printf("Tracks\n");
			for (const TrackRow& t : found.tracks) print_track(t, true);
			if (found.people.empty() && found.albums.empty() && found.tracks.empty()) std::printf("nothing found\n");
			return 0;
		}
		if (command == "albums") {
			if (count > 0) {
				for (const AlbumRow& a : library.search(joined(rest, count), 100000).albums) print_album(a);
			} else {
				for (const AlbumRow& a : library.albums()) print_album(a);
			}
			return 0;
		}
		if (command == "album" && count == 1) {
			AlbumRow a;
			if (!library.album(std::atoll(rest[0]), a)) {
				std::fprintf(stderr, "arietta-library: no album with that number\n");
				return 1;
			}
			print_album(a);
			const std::vector<TrackRow> tracks = library.album_tracks(a.id, true);
			bool other_forms = false;
			for (const TrackRow& t : tracks) {
				if (t.alternate && !other_forms) {
					std::printf("the same in %d channels:\n", t.channels);
					other_forms = true;
				}
				print_track(t, false);
			}
			if (!tracks.empty()) std::printf("in %s\n", std::filesystem::path(tracks[0].path).parent_path().generic_string().c_str());
			if (!a.cover.empty()) std::printf("picture: %s%s\n", a.cover.c_str(), a.cover_embedded ? " (inside the file)" : "");
			return 0;
		}
		if ((command == "correct" || command == "uncorrect") && count >= 1) {
			// The album by its number, and one of its tracks by its place in the list of them.
			const int64_t album = std::atoll(rest[0]);
			const std::vector<TrackRow> tracks = library.album_tracks(album, false);
			if (tracks.empty()) {
				std::fprintf(stderr, "arietta-library: there is no album %s ('arietta-library albums' lists them)\n", rest[0]);
				return 1;
			}
			int next = 1;
			int64_t track = 0;
			if (count > next && std::strchr(rest[next], '=') == nullptr) {
				const int place = std::atoi(rest[next++]);
				if (place < 1 || place > (int)tracks.size()) {
					std::fprintf(stderr, "arietta-library: album %s has %zu tracks\n", rest[0], tracks.size());
					return 1;
				}
				track = tracks[(size_t)place - 1].id;
			}
			if (command == "uncorrect") {
				if (track) library.uncorrect(track);
				else library.uncorrect_album(album);
			} else {
				if (count == next) {
					std::fprintf(stderr, "arietta-library: correct what? (for example: title=\"The Right Title\")\n");
					return 2;
				}
				// Every one is looked at before any is kept: one it does not know after others kept those
				// and said that it had failed.
				std::vector<std::pair<std::string, std::string>> fields;
				for (int i = next; i < count; ++i) {
					const std::string said = rest[i];
					const size_t equals = said.find('=');
					if (equals == std::string::npos || !Library::can_correct(said.substr(0, equals))) {
						std::fprintf(stderr, "arietta-library: \"%s\" is not something that can be put right here (title, artist, album, albumartist, composer, genre, date, track, disc); nothing was kept\n", rest[i]);
						return 2;
					}
					fields.emplace_back(said.substr(0, equals), said.substr(equals + 1));
				}
				for (const auto& [field, value] : fields)
					if (!(track ? library.correct(track, field, value) : library.correct_album(album, field, value))) {
						std::fprintf(stderr, "arietta-library: %s could not be put right\n", field.c_str());
						return 1;
					}
			}
			// The files are read again, which is when corrections take effect.
			const int scanned = scan_and_report(library, 0);
			TrackRow now;
			if (library.track(tracks[0].id, now) && now.album_id != 0 && now.album_id != album) std::printf("the album has the number %lld now\n", (long long)now.album_id);
			return scanned;
		}
		if (command == "listened" && count <= 1) {
			const int days = count == 1 ? std::atoi(rest[0]) : 0;
			if (count == 1 && days <= 0) {
				std::fprintf(stderr, "arietta-library: in the last how many days? (a number, or nothing for all there is)\n");
				return 2;
			}
			const int64_t from = days > 0 ? (int64_t)std::time(nullptr) - (int64_t)days * 86400 : 0;
			const Library::ListeningTotals t = library.listening_totals(from, 0);
			const auto hours = [](double seconds) {
				char text[48];
				const long minutes = (long)(seconds / 60 + 0.5);
				if (minutes >= 60) std::snprintf(text, sizeof text, "%ld h %02ld min", minutes / 60, minutes % 60);
				else std::snprintf(text, sizeof text, "%ld min", minutes);
				return std::string(text);
			};
			if (t.listens == 0) {
				std::printf(days > 0 ? "nothing was listened to in the last %d days\n" : "nothing has been listened to yet (a record is kept from when the first track is played)\n", days);
				return 0;
			}
			std::printf("%s of music: %d tracks played, of %d albums by %d artists, on %d days\n", hours(t.seconds).c_str(), t.plays, t.albums, t.artists, t.days);
			const double all = std::max(1.0, t.dsd_seconds + t.lossless_seconds + t.lossy_seconds);
			std::printf("DSD %.0f %%, PCM without loss %.0f %%, with loss %.0f %%\n", 100 * t.dsd_seconds / all, 100 * t.lossless_seconds / all, 100 * t.lossy_seconds / all);
			const auto list = [&](const char* title, Library::Most what, int limit) {
				const std::vector<Library::Listened> rows = library.most_listened(what, from, 0, limit);
				if (rows.empty()) return;
				std::printf("\n%s\n", title);
				for (const Library::Listened& l : rows) {
					if (what == Library::Most::Tracks) std::printf("  %3d x  %s%s%s\n", l.plays, l.name.c_str(), l.by.empty() ? "" : " - ", l.by.c_str());
					else std::printf("  %10s  %s%s%s\n", hours(l.seconds).c_str(), l.name.c_str(), l.by.empty() ? "" : " - ", l.by.c_str());
				}
			};
			list("Artists", Library::Most::Artists, 10);
			list("Albums", Library::Most::Albums, 10);
			list("Tracks", Library::Most::Tracks, 10);
			list("Genres", Library::Most::Genres, 8);
			std::printf("\nLately\n");
			for (const Library::ListenRow& r : library.listens(10)) {
				char when[32];
				const std::time_t at = (std::time_t)r.at;
				std::tm local {};
#ifdef _WIN32
				localtime_s(&local, &at);
#else
				localtime_r(&at, &local);
#endif
				std::strftime(when, sizeof when, "%Y-%m-%d %H:%M", &local);
				std::printf("  %s  %s%s%s%s\n", when, r.title.c_str(), r.artist.empty() ? "" : " - ", r.artist.c_str(), r.counted ? "" : "  (left early)");
			}
			return 0;
		}
		if (command == "write-names" || command == "write-ratings" || command == "write-loudness") {
			const Written kind = command == "write-ratings" ? Written::Ratings : command == "write-loudness" ? Written::Loudness : Written::Names;
			const bool ratings = kind == Written::Ratings, loudness = kind == Written::Loudness;
			const char* what = ratings ? "ratings" : loudness ? "loudness" : "names";
			bool really = false;
			std::vector<const char*> words;
			for (int i = 0; i < count; ++i) {
				if (std::string(rest[i]) == "--write") really = true;
				else words.push_back(rest[i]);
			}
			int64_t album = 0, track = 0;
			if (!words.empty()) {
				album = std::atoll(words[0]);
				const std::vector<TrackRow> tracks = library.album_tracks(album, false);
				if (tracks.empty() || words.size() > 2) {
					std::fprintf(stderr, "arietta-library: there is no album %s ('arietta-library albums' lists them)\n", words[0]);
					return 1;
				}
				if (words.size() == 2) {
					const int place = std::atoi(words[1]);
					if (place < 1 || place > (int)tracks.size()) {
						std::fprintf(stderr, "arietta-library: album %s has %zu tracks\n", words[0], tracks.size());
						return 1;
					}
					track = tracks[(size_t)place - 1].id;
				}
			}
			const auto say_kept = [](const NamesResult& r) {
				for (const auto& [path, why] : r.kept) std::printf("  %s\n      %s\n", path.c_str(), why.c_str());
			};
			if (!really) {
				const NamesResult plan = names_plan(library, album, track, kind);
				if (plan.written == 0 && plan.already == 0 && plan.kept.empty()) {
					if (ratings) std::printf("nothing to write: every file says the rating the library has\n");
					else if (loudness) std::printf("nothing to write: every file that was measured says so already (DSD files are left alone)\n");
					else std::printf("nothing to write: no name is put right here ('arietta-library correct' does that)\n");
					return 0;
				}
				std::printf("%zu %s would get %s", plan.written, plan.written == 1 ? "file" : "files",
				            ratings ? "the library's rating" : loudness ? "the loudness that was measured" : "the names that were put right");
				if (plan.already > 0) std::printf("; %zu more say %s already", plan.already, ratings || loudness ? "it" : "them");
				std::printf("\n");
				if (!plan.kept.empty()) {
					std::printf("these would not be written to, and keep their %s in the library only:\n", what);
					say_kept(plan);
				}
				if (plan.written > 0) std::printf("nothing has been written. To do it: the same command with --write\n");
				return 0;
			}
			NamesOptions options;
			options.what = kind;
			static std::atomic<bool> stop{false};
			std::signal(SIGINT, [](int) { stop = true; });
			std::signal(SIGTERM, [](int) { stop = true; });
			options.cancelled = [] { return stop.load(); };
			const bool terminal = isatty(STDERR_FILENO);
			options.progress = [&](const NamesProgress& p) {
				if (terminal && p.files > 0) std::fprintf(stderr, "\r\033[K%zu of %zu files  %s", p.done, p.files, std::filesystem::path(p.current).filename().generic_string().substr(0, 50).c_str());
			};
			const NamesResult r = write_library_names(library, album, track, options);
			if (terminal) std::fprintf(stderr, "\r\033[K");
			std::printf("%zu %s written", r.written, r.written == 1 ? "file" : "files");
			if (r.already > 0) std::printf("; %zu more said the %s already", r.already, what);
			std::printf("\n");
			if (!r.kept.empty()) {
				std::printf("not written to; their %s stay in the library only:\n", what);
				say_kept(r);
			}
			if (!r.isolated) std::printf("note: the helper program arietta-probe was not found; the files were written without it\n");
			if (r.cancelled) std::printf("stopped before it was done; the files that were not reached are as they were\n");
			// The files are read again: what they say now is what the library shows.
			return scan_and_report(library, 0);
		}
		if (command == "artists") {
			for (const PersonRow& p : library.people(Role::AlbumArtist)) std::printf("%s  (%d albums, %d tracks)\n", p.name.c_str(), p.albums, p.tracks);
			return 0;
		}
		if (command == "genres") {
			for (const GenreRow& g : library.genres()) std::printf("%s  (%d albums, %d tracks)\n", g.name.c_str(), g.albums, g.tracks);
			return 0;
		}
		if (command == "folder") {
			const std::string wanted = count > 0 ? rest[0] : "";
			for (const Library::Root& r : library.roots()) {
				std::string inside;
				if (!wanted.empty()) {
					if (wanted.rfind(r.path, 0) != 0) continue;
					inside = wanted.substr(r.path.size());
					while (!inside.empty() && inside.front() == '/') inside.erase(0, 1);
					while (!inside.empty() && inside.back() == '/') inside.pop_back();
				}
				std::printf("%s%s%s\n", r.path.c_str(), inside.empty() ? "" : "/", inside.c_str());
				const FolderListing listing = library.folder(r.id, inside);
				for (const std::string& f : listing.folders) std::printf("  %s/\n", f.c_str());
				for (const TrackRow& t : listing.tracks) print_track(t, false);
			}
			return 0;
		}
		if (command == "where" && count > 0) {
			const std::string rule = joined(rest, count);
			std::vector<TrackRow> found;
			QueryError error;
			if (!library.find_by_rule(rule, found, &error)) {
				print_rule_error(rule, error);
				return 2;
			}
			double seconds = 0;
			for (const TrackRow& t : found) {
				print_track(t, true);
				seconds += t.seconds;
			}
			std::printf("%zu %s, %s\n", found.size(), found.size() == 1 ? "track" : "tracks", length_text(seconds).c_str());
			return 0;
		}
		if (command == "smart" && count >= 2) {
			const std::string rule = joined(rest + 1, count - 1);
			QueryError error;
			int64_t nearest = 0, id = library.find_playlist(rest[0], false, &nearest);      // (only its own name: another gets another playlist)
			PlaylistRow row;
			if (id != 0 && library.playlist(id, row) && !row.smart) {
				std::fprintf(stderr, "arietta-library: \"%s\" is a playlist made by hand; one that keeps itself needs a name of its own\n", row.name.c_str());
				return 1;
			}
			const bool done = id != 0 ? library.set_playlist_rule(id, rule, &error) : (id = library.add_smart_playlist(rest[0], rule, &error)) != 0;
			if (!done) {
				print_rule_error(rule, error);
				return 2;
			}
			library.playlist(id, row);
			std::printf("playlist %lld \"%s\" keeps itself by: %s\n  now %d %s, %s\n", (long long)id, row.name.c_str(), rule.c_str(), row.entries, row.entries == 1 ? "track" : "tracks",
			            length_text(row.seconds).c_str());
			return 0;
		}
		if (command == "playlists") {
			for (const PlaylistRow& p : library.playlists()) {
				std::printf("%6lld  %s  (%d %s, %s)\n", (long long)p.id, p.name.c_str(), p.entries, p.entries == 1 ? "entry" : "entries", length_text(p.seconds).c_str());
				if (p.smart) std::printf("        keeps itself by: %s%s%s\n", p.rule.c_str(), p.rule_problem.empty() ? "" : "\n        which is not a rule: ", p.rule_problem.c_str());
				if (p.found) std::printf("        found in a music folder, as the file says: %s\n", p.file.c_str());
			}
			return 0;
		}
		if (command == "convert" && count >= 1) {
			ConvertJob job;
			std::string list_name;
			int lists = 0;
			for (int i = 0; i < count; ++i) {
				const std::string a = rest[i];
				const bool has_value = i + 1 < count;
				if (a == "--stereo") job.options.stereo = true;
				else if (a == "--again") job.replace = true;
				else if (a == "--in-step") job.in_step = true;
				else if (!has_value) {
					std::fprintf(stderr, "%s wants a value after it\n", a.c_str());
					return 2;
				} else if (a == "--to") job.folder = rest[++i];
				else if (a == "--as") {
					const EncodeKind* kind = encode_kind(rest[++i]);
					if (!kind) {
						std::fprintf(stderr, "no such kind of file: %s (flac, alac, wav, opus, aac or mp3)\n", rest[i]);
						return 2;
					}
					if (!can_encode(kind->as)) {
						std::fprintf(stderr, "this FFmpeg cannot make %s files (it has no encoder %s)\n", kind->name, kind->encoder);
						return 1;
					}
					job.options.as = kind->as;
				} else if (a == "--kbps") job.options.kbps = (unsigned)std::clamp(std::atol(rest[++i]), 0L, 1000L);
				else if (a == "--rate") job.options.highest_rate = (uint32_t)std::clamp(std::atol(rest[++i]), 0L, 768000L);
				else if (a == "--bits") {
					job.options.bits = (unsigned)std::atoi(rest[++i]);
					if (job.options.bits != 16 && job.options.bits != 24) {
						std::fprintf(stderr, "--bits is 16 or 24\n");
						return 2;
					}
				} else if (a == "--album") {
					const int64_t album = std::atoll(rest[++i]);
					for (const TrackRow& t : library.album_tracks(album)) {
						job.tracks.push_back(t.id);
						job.owners.push_back("album:" + std::to_string(album));
					}
				} else if (a == "--track") {
					job.tracks.push_back(std::atoll(rest[++i]));
					job.owners.emplace_back();
				} else if (a == "--playlist") {
					const int64_t id = playlist_named(library, rest[++i], true);      // (files of others can be removed for it)
					if (id == 0) return 1;
					PlaylistRow row;
					if (library.playlist(id, row)) list_name = row.name;
					++lists;
					for (const PlaylistEntry& e : library.playlist_entries(id))
						if (e.in_library && e.track.id != 0) {
							job.tracks.push_back(e.track.id);
							job.owners.push_back("playlist:" + std::to_string(id));
						}
				} else {
					std::fprintf(stderr, "what is %s?\n", a.c_str());
					return 2;
				}
			}
			if (job.folder.empty() || job.tracks.empty()) {
				std::fprintf(stderr, job.folder.empty() ? "where to? (--to FOLDER)\n" : "nothing to convert: no album, track or playlist with tracks of the library\n");
				return 2;
			}
			if (lists == 1) job.playlist = list_name;
			static std::atomic<bool> stop{false};
			std::signal(SIGINT, [](int) { stop = true; });
			std::signal(SIGTERM, [](int) { stop = true; });
			job.cancelled = [] { return stop.load(); };
			const bool terminal = isatty(STDERR_FILENO);
			const ConvertReport r = convert_tracks(library, job, [&](const ConvertProgress& p) {
				if (terminal) std::fprintf(stderr, "\r\033[K%zu of %zu  %s", p.done, p.total, p.current.substr(0, 60).c_str());
			});
			if (terminal) std::fprintf(stderr, "\r\033[K");
			std::printf("%zu file(s) made as %s in %s (%s of music)", r.made, encode_kind(job.options.as).name, job.folder.c_str(), length_text(r.music_seconds).c_str());
			if (r.kept > r.library) std::printf("; %zu there already and left (--again makes them anew)", r.kept - r.library);
			if (r.library > 0) std::printf("; %zu there that are music of the library itself, never written over", r.library);
			if (r.removed > 0) std::printf("; %zu made before and no longer part of it removed", r.removed);
			std::printf("\n");
			for (const std::string& n : r.notes) std::printf("note: %s\n", n.c_str());
			for (const auto& [track, why] : r.problems) std::printf("not converted: %s\n    %s\n", track.c_str(), why.c_str());
			if (!r.playlist_file.empty()) std::printf("the playlist: %s\n", r.playlist_file.c_str());
			if (r.cancelled) std::printf("stopped before it was done; the files made are whole and stay\n");
			return r.problems.empty() ? 0 : 1;
		}
		if (command == "playlist" && count == 1) {
			const int64_t id = playlist_named(library, rest[0]);
			if (id == 0) return 1;
			int place = 0;
			for (const PlaylistEntry& e : library.playlist_entries(id)) {
				const std::string& artist = !e.track.artist.empty() ? e.track.artist : e.track.album_artist;
				std::string line = e.track.title;
				if (!artist.empty()) line += " - " + artist;
				if (!e.track.album.empty()) line += "  [" + e.track.album + "]";
				std::printf("%4d  %s  (%s%s%s)\n", ++place, line.c_str(), length_text(e.track.seconds).c_str(), e.in_library ? "" : ", not in the library", e.there ? "" : ", the file is not there");
				if (!e.in_library || !e.there) std::printf("      %s\n", e.track.path.c_str());
			}
			return 0;
		}
		if (command == "import" && (count == 1 || count == 2)) {
			PlaylistImport in;
			std::string error;
			if (!import_playlist(library, rest[0], count == 2 ? rest[1] : "", in, &error)) {
				std::fprintf(stderr, "arietta-library: %s\n", error.c_str());
				return 1;
			}
			std::printf("playlist %lld \"%s\": %d entries, %d of them tracks of the library", (long long)in.playlist, in.name.c_str(), in.entries, in.in_library);
			if (in.not_there > 0) std::printf(in.not_there == 1 ? "; %d file is not there" : "; %d files are not there", in.not_there);
			if (in.passed_over > 0) std::printf(in.passed_over == 1 ? "; %d line names something that is not a file" : "; %d lines name something that is not a file", in.passed_over);
			std::printf("\n");
			return 0;
		}
		if (command == "from-player" && count <= 2) {
			bool really = false;
			std::string what;
			for (int i = 0; i < count; ++i) {
				if (std::string(rest[i]) == "--write") really = true;
				else what = rest[i];
			}
			const std::vector<PlayerSource> found = find_players(home_folder());
			if (what.empty()) {
				if (found.empty()) std::printf("no other player's record was found in the places they keep them; name its file\n");
				for (const PlayerSource& p : found) std::printf("%-12s %s\n", p.kind.c_str(), p.file.c_str());
				return 0;
			}
			std::string file = what;
			for (const PlayerSource& p : found)
				if (p.kind == what) {
					file = p.file;
					break;
				}
			PlayerRecord record;
			try {
				record = read_player(file);
			} catch (const ImportError& e) {
				std::fprintf(stderr, "arietta-library: %s\n", e.what());
				return 1;
			}
			const ImportReport r = library.import_player(record, really);
			std::printf("%s (%s)\n", r.player.c_str(), record.file.c_str());
			std::printf("  %d files named, %d of them found in the library", r.tracks, r.matched);
			if (r.unmatched > 0) std::printf(", %d not found", r.unmatched);
			if (r.unclear > 0) std::printf(", %d not clear (which file or which of its tracks)", r.unclear);
			if (r.left_out > 0) std::printf("; %d entries that are no file left out", r.left_out);
			std::printf("\n  ratings: %d %s", r.ratings, really ? "given" : "to give");
			if (r.ratings_kept > 0) std::printf(" (%d tracks rated here otherwise keep their own)", r.ratings_kept);
			std::printf("\n  plays: %lld, skips: %lld %s; the last play later for %d %s\n", (long long)r.plays, (long long)r.skips, really ? "added" : "to add", r.last_played,
			            r.last_played == 1 ? "track" : "tracks");
			for (const auto& [name, entries] : r.playlists) std::printf("  playlist \"%s\": %d %s\n", name.c_str(), entries, entries == 1 ? "track" : "tracks");
			for (const std::string& name : r.playlists_there) std::printf("  playlist \"%s\": there is one of that name here, left as it is\n", name.c_str());
			if (r.entries_left_out > 0) std::printf("  %d playlist entries not found in the library\n", r.entries_left_out);
			for (const std::string& path : r.unmatched_examples) std::printf("  not found: %s\n", path.c_str());
			if (!really) std::printf("nothing has been changed. To do it: the same command with --write\n");
			return 0;
		}
		if (command == "ratings-from-files" && count == 0) {
			const int marked = library.read_ratings_again();
			if (marked == 0) {
				std::printf("every file has been read for its rating already\n");
				return 0;
			}
			std::printf("%d file%s to be read again\n", marked, marked == 1 ? "" : "s");
			return scan_and_report(library, 0);
		}
		if (command == "export" && count == 2) {
			const int64_t id = playlist_named(library, rest[0]);
			if (id == 0) return 1;
			std::string error;
			const bool written = export_playlist(library, id, rest[1], &error);
			if (!error.empty()) std::fprintf(stderr, "arietta-library: %s\n", error.c_str());
			return written ? 0 : 1;
		}
		if (command == "playlist-remove" && count == 1) {
			const int64_t id = playlist_named(library, rest[0], true);
			if (id == 0) return 1;
			for (const PlaylistRow& row : library.playlists())
				if (row.id == id && row.found) {
					std::fprintf(stderr, "arietta-library: \"%s\" is what the file %s says; it goes when the file goes\n", row.name.c_str(), row.file.c_str());
					return 1;
				}
			library.remove_playlist(id);
			return 0;
		}
		if (command == "stations") {
			for (const StationRow& s : library.stations())
				std::printf("%6lld  %s\n        %s%s\n", (long long)s.id, s.name.c_str(), s.url.c_str(), s.plays == 0 ? "" : ("  (heard " + std::to_string(s.plays) + (s.plays == 1 ? " time)" : " times)")).c_str());
			return 0;
		}
		if (command == "station-add" && count == 2) {
			if (!is_stream_url(rest[1])) {
				std::fprintf(stderr, "arietta-library: a station's address begins with http:// or https://\n");
				return 2;
			}
			StationRow s;
			s.name = rest[0];
			s.url = rest[1];
			std::printf("station %lld\n", (long long)library.add_station(s));
			return 0;
		}
		if (command == "station-remove" && count == 1) {
			library.remove_station(std::atoll(rest[0]));
			return 0;
		}
		if (command == "unreadable") {
			for (const auto& [path, why] : library.unreadable_files()) std::printf("%s\n    %s\n", path.c_str(), why.c_str());
			return 0;
		}
		std::fputs(kUsage, stderr);
		return 2;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "arietta-library: %s\n", e.what());
		return 1;
	}
}
