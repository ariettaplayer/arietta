// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta-play: command-line front end for the Arietta engine.
//
//   arietta-play [options] FILE|DIR...
//     --probe            list tracks and formats, play nothing
//     --decode-only      decode everything at full speed without sound (verifies files, measures speed)
//     --check            quick health check: read audio at start, middle and end of every track; prints
//                        OK / PARTIAL / UNPLAYABLE / SKIP per file (tab-separated), plays nothing
//     --files0-from F    read NUL-separated file paths from F (for very long lists)
//     --outputs          list the outputs with what each can do, play nothing
//     --report           a report about one output for whoever looks into a fault on it (the one
//                        --target, --direct or --asio names, else the default): what Arietta, the sound
//                        system and the driver say of the device. Plays nothing; names no music
//     --device-check     a silent check of that output: digital silence in every format and at
//                        every rate it says it takes, then what really happened (did it open,
//                        the path, what the kernel set the card to, the device's pace). With
//                        --dsd native also native DSD, with --dop also DSD over PCM (only for a
//                        DAC that understands it). Turn the volume down first
//     --self-test        the bit-perfect self-test of that output, which is HEARD: a quiet pattern
//                        of noise played through it with the other options as for music (the volume,
//                        the equaliser, the resampling...), recorded back and compared sample by
//                        sample. Through PipeWire it is recorded from the output's monitor; played
//                        --direct, from --capture DEVICE (an ALSA capture device cabled to the
//                        output, or a card's loopback). --self-test-level DB (its peaks, -40 by
//                        default), --self-test-rate HZ and --self-test-bits 16|24 (only those).
//                        Turn the volume down first; exits 3 when something did not come back as sent
//     --target NODE      the device to play to through the system's sound layer, shared (on Linux
//                        a PipeWire node name; --outputs lists them; default: the system's default)
//     --direct DEVICE    play straight to a device instead, exclusive, with no sound layer in
//                        between (on Linux an ALSA device, e.g. hw:CARD=Name,DEV=0, also --alsa)
//     --asio DRIVER      on Windows: play through an ASIO® driver, the device maker's own way to it
//                        alone, by the name --outputs lists it under (ASIO is a registered
//                        trademark of Steinberg Media Technologies GmbH). Two channels on its
//                        first two outputs; native DSD where the driver takes it, DSD over PCM
//                        with --dop
//     --lead-in SECONDS  silence before the music whenever the direct output starts the device, so
//                        that a receiver or a screen has found the signal (default: 1 on an HDMI or
//                        DisplayPort output with something connected, 0 elsewhere; such an output
//                        also runs on with silence through pauses and jumps)
//     --players          look for players on the network (receivers, streamers: UPnP/DLNA; Google Cast; AirPlay), play nothing
//     --player WHERE     play to a player on the network: its address (192.168.1.20) or the address
//                        of its description, as --players prints it. Arietta plays and sends the
//                        sound; the player fetches it from this computer at port 19870, which a
//                        firewall here must let it in at. Turn the player's volume down first.
//     --cast WHERE       play to a Google Cast device (a Chromecast, a loudspeaker or television with
//                        Cast built in): its address, with its port where that is not 8009, as
//                        --players prints it. As for --player: it fetches the sound from this
//                        computer at port 19870, and keeps its own volume (turn it down first);
//                        WAV, at most 96 kHz and 24 bits, DSD as PCM
//     --airplay WHERE    play to an AirPlay receiver (a loudspeaker, a receiver or a television that
//                        takes AirPlay): its address, with its port where that is not 7000, as
//                        --players prints it. It is sent Apple Lossless at 44.1 kHz and 16 bits
//                        (other rates resampled, more bits dithered, DSD as PCM), heard half a
//                        second after it is sent (--airplay-delay); it keeps its own volume (turn it down first)
//     --endpoint WHERE   play to an endpoint of Arietta's own (arietta-endpoint, on a computer beside a
//                        DAC): its address, with its port where that is not 19871. It plays what it is
//                        sent through its own output, bit-perfect where that is, and says what happens
//     --pair FIGURES     the six figures the endpoint shows, the first time this Arietta plays to it
//     --airplay-delay SECONDS  how long after it is sent the receiver plays it, so also how long
//                        a jump or a resume takes to be heard: 0.25 to 4 (default 0.5; more where the
//                        receiver says it needs more). Shorter needs a network that delays and loses less
//     --player-as HOW    wav (the default) or l16 (bare samples of 16 bits, for a player that takes no WAV)
//     --player-tracks HOW  how a player on the network or a Cast device is given the tracks: each (the default: by
//                        itself, with its title and length), joined (those that run on into each other as one piece
//                        until the player has shown that it goes from one to the next without a gap), or one (all in
//                        one stream)
//     --player-rate HZ   send nothing above this rate to a player on the network or a Cast device (the default:
//                        192000, for Cast 96000; DSD made into PCM goes at 88200 or 96000 unless this says more)
//     --player-bits N    send it no more bits than 16 or 24 (the default: 24). For one that shows an error or
//                        stays silent: --player-rate 48000 --player-bits 16
//     --player-dsd HOW   DSD to a player that says it takes DSD files: auto (the default: as DSD, in the
//                        form of a DSF file, else of a DSDIFF file), dsf, dff, or off (always as PCM)
//     --multichannel     prefer the multichannel area of SACD ISOs
//     --album WORDS      play an album of the library (see arietta-library): the one the words find,
//                        or the one with that number in the library's lists
//     --artist WORDS     play everything by an album artist of the library
//     --find WORDS       play the tracks of the library that the words find
//     --playlist NAME    play a playlist of the library (its name or its number; a playlist file,
//                        .m3u or .m3u8, is played by naming the file)
//     --where RULE       play what a rule finds in the library (src/library/query.h says what
//                        a rule is): --where 'rating >= 4 and not played in 30 days'
//     --library FILE     the library file, if it is not the usual one
//     --resample MODE    auto (default): if the sound system does not run at the file's rate, resample
//                        here with our own filter;  off: leave it to the sound system
//     --bits N           auto (default): reduce the bits, with dither, only if the device takes fewer
//                        than the audio has;  off: never;  16 or 24: always reduce to that many
//     --streams MODE     auto (default): audio coded for a receiver to decode (Dolby Digital, Dolby
//                        Digital Plus) is handed to a receiver that says it takes it as the file has
//                        it, undecoded, through a direct output that marks it as data (HDMI);
//                        off: always decoded here
//     --dsd MODE         auto (default): native DSD if the output takes it, otherwise convert to PCM
//                        native: native DSD or nothing     pcm: always convert DSD to PCM
//                        dop: DSD over PCM or nothing
//     --dop              the DAC understands DSD over PCM: use it when native DSD is not possible
//     --eq FILE          an equaliser for everything that plays: a profile as Equalizer APO and
//                        AutoEq write it ("Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4" and so on).
//                        DSD is converted to PCM for it; with --dsd native, DSD goes past it.
//     --convolve FILE    a correction filter for everything that plays: an impulse response as
//                        measuring programs write it (WAV and the like). One channel is for all
//                        channels, several are one per channel. Given more than once: a file per
//                        channel ("... L.wav", "... R.wav"), or the same filter for other sample
//                        rates; a folder stands for the files in it. DSD is treated as with --eq.
//     --crossfeed HOW    for headphones: light, medium or strong, or "HZ,DB" (below which
//                        frequency sound crosses to the other ear, and how much softer). Only for
//                        audio that is left and right. DSD is treated as with --eq.
//     --speed X          another speed with the pitch as it is: 1.5 is half as fast again, 0.75
//                        slower (0.25 to 4). Not for stations. DSD is treated as with --eq.
//     --pitch N          another pitch at the same speed, in semitones (-12 to 12; 0.5 is a
//                        quarter tone). Both together are one stage (Rubber Band's).
//     --crossfade S      the end of each track laid over the beginning of the next, over S
//                        seconds (up to 12), where the next comes by itself in the same stream;
//                        not between tracks of one album unless --crossfade-albums is given, nor
//                        for discs in a drive, stations, talk, DSD as DSD and coded streams.
//     --to-dsd N         everything as DSD: PCM is made into DSD64, DSD128, DSD256 or DSD512 (N is
//                        64, 128, 256 or 512) with Arietta's own modulator. DSD that nothing is done to still goes
//                        out as it is; DSD that an equaliser or the like turned into PCM is made
//                        into DSD again. Where the output takes no such DSD, and while the volume
//                        is turned down, PCM is played. With --dop the DSD travels inside PCM.
//     --modulator M      ahead (default): at DSD64 and DSD128 the modulator that looks 64 samples
//                        ahead (order 8, some 25 dB less noise in the audio band at DSD64), where
//                        this computer keeps up with it, else the plain one of order 7; 7 or 5:
//                        the plain one of that order (5: more noise in the audio band, far below
//                        what is heard, and a gentler rise of the noise above it)
//     --dsd-stays        where DSD would be made into PCM on the way (the volume turned down, an
//                        equaliser, a mix, levelling), it is made into DSD again at its own rate by
//                        the modulator --modulator names, where the output takes DSD at that rate;
//                        the volume then works before the modulator, heard as late as what is queued
//     --dsd-card-volume  with --alsa: the volume of DSD that goes out as DSD by the card's own
//                        volume control, where it has one (lowered from where it stands, put back
//                        at the end); whether the DAC lowers DSD with it is the DAC's matter
//     --upsample         PCM goes out at the highest rate the output has that is 2, 4, 8 or 16 times
//                        the file's own, through Arietta's resampler
//     --upsample-to TO   upsampling, to another rate than that: 2x, 4x, 8x or 16x (at most so many
//                        times the file's rate), a rate (at most that: 192000 or 192k), either with
//                        ",any" for rates of the other family too (44.1 kHz to 192 kHz), or =RATE
//                        for that rate whatever the file's (=192k); highest is --upsample's own
//     --filter NAME      the filter wherever Arietta changes the sample rate (resampling, --upsample,
//                        the first stage of --to-dsd): sharp (default), sharp-minimum (the same
//                        with all of its ringing behind a sound and none before), gentle (lets go
//                        from 16 kHz on for 44.1 kHz audio and rings a sixth as long),
//                        gentle-minimum, sharp-intermediate (sharp, with little ringing before a
//                        sound and less behind it than sharp-minimum), apodizing (lets go from
//                        0.86 of the lower half rate on: takes away a recording's own ringing)
//     --loudness MODE    play everything equally loud: track (every track), album (every album, its
//                        tracks as they are against each other), auto (album among its album, track
//                        otherwise), off (default). Goes by what the library measured, else by the
//                        file's tags; what neither knows is left alone. DSD as DSD is left alone too,
//                        unless --loudness-dsd converts it to PCM for this.
//   Keys while playing: space pause · n next · p previous · ←/→ seek 10 s · ↑/↓ seek 60 s · q quit
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <cerrno>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "cli/terminal.h"
#include "engine/dvd_image.h"
#include "engine/dither.h"
#include "engine/radio.h"
#include "engine/path_text.h"
#include "engine/airplay.h"
#include "engine/endpoint_output.h"
#include "engine/cast.h"
#include "engine/mdns.h"
#include "engine/upnp.h"
#include "engine/upnp_output.h"
#include "engine/version.h"
#include "engine/bitstream.h"
#include "engine/loudness.h"
#include "engine/numbers.h"
#include "engine/device_check.h"
#include "engine/self_test.h"
#include "engine/output_report.h"
#include "engine/player.h"
#include "engine/source.h"
#include "engine/speed.h"
#include "engine/system_audio.h"
#include "engine/helper_process.h"
#include "library/bluray.h"
#include "library/library.h"
#include "library/paths.h"
#include "library/probe.h"
#include "library/profile_backup.h"
#include "library/text.h"

using namespace arietta;
namespace fs = std::filesystem;

namespace {

std::string ext_of(const fs::path& p) {
	std::string e = p.extension().generic_string();
	std::transform(e.begin(), e.end(), e.begin(), ::tolower);
	return e;
}

void collect(const fs::path& p, std::vector<std::string>& out) {
	std::error_code ec;
	if (fs::is_directory(p, ec)) {
		for (const auto& clip : ordered_bluray_tracks(p)) out.push_back(clip);
		std::vector<fs::path> entries;
		for (auto& e : fs::directory_iterator(p, ec)) {
			std::string name;
			if (!listed_name(e.path().filename(), name) || name.starts_with('.')) continue;   // e.g. qBittorrent's .unwanted
			entries.push_back(e.path());
		}
		std::sort(entries.begin(), entries.end());
		for (auto& e : entries) collect(e, out);
	} else if (std::string name; listed_name(p.filename(), name) && is_audio_file(name)) {    // what the library and the window take from a folder
		out.push_back(p.generic_string());
	}
}

std::string clock_str(double s) {
	if (s < 0) s = 0;
	int t = (int)s;
	char buf[32];
	if (t >= 3600) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
	else std::snprintf(buf, sizeof buf, "%d:%02d", t / 60, t % 60);
	return buf;
}

std::atomic<bool> g_interrupted{false};

void print_abilities(const DeviceCaps& o) {
	for (const std::string& line : ability_lines(o)) std::printf("    %s\n", line.c_str());
}

// --outputs: what there is to play to, and what each can do.
int print_outputs() {
	std::string why;
	const std::vector<DeviceCaps> outputs = list_outputs(Route::Shared, &why);
	const std::vector<DeviceCaps> devices = list_outputs(Route::Direct);
	// A Windows device may offer only an ASIO driver, with no WASAPI endpoint.
	std::string asio_why;
	const std::vector<DeviceCaps> drivers = list_outputs(Route::Asio, &asio_why);
	if (outputs.empty() && devices.empty() && drivers.empty()) {
		std::fprintf(stderr, "arietta-play: %s\n", why.empty() ? "there are no outputs" : why.c_str());
		return 1;
	}
	std::printf("%s:\n", route_words(Route::Shared).c_str());
	if (outputs.empty()) std::printf("  none%s%s\n", why.empty() ? "" : ": ", why.c_str());
	for (const DeviceCaps& o : outputs) {
		std::printf("%s %s%s%s\n", o.is_default ? "*" : " ", o.name.c_str(), o.is_default ? "  (default)" : "",
		            o.hardware ? "" : "  (not a sound device: a filter or virtual output)");
		std::printf("    %s %s\n", route_option(Route::Shared).c_str(), shell_word(o.id).c_str());
		print_abilities(o);
	}
	std::printf("  The PCM rates are those the sound system may switch the device to. Other rates are resampled.\n");
	std::printf("\n%s:\n", route_words(Route::Direct).c_str());
	if (devices.empty()) std::printf("  none\n");
	for (const DeviceCaps& o : devices) {
		std::printf("  %s\n", o.name.c_str());
		// A name with a space in it (an output known by what is connected to it) needs its quotes,
		// and so does a Windows id (its braces).
		std::printf("    %s %s\n", route_option(Route::Direct).c_str(), shell_word(o.id).c_str());
		print_abilities(o);
	}
#ifdef _WIN32
	// ASIO's drivers, each loaded to be asked what it takes (asked for, so that is all right).
	std::printf("\n%s:\n", route_words(Route::Asio).c_str());
	if (drivers.empty()) std::printf("  none%s%s\n", asio_why.empty() ? "" : ": ", asio_why.c_str());
	for (const DeviceCaps& listed : drivers) {
		DeviceCaps o = listed;
		if (std::unique_ptr<Output> out = open_output(Route::Asio, listed.id, OutputOptions{})) o = out->capabilities();
		if (o.name.empty()) o.name = listed.name;
		std::printf("  %s%s\n", o.name.c_str(), listed.hardware ? "" : "  (no driver of the device's maker: it hands the sound on)");
		std::printf("    %s %s\n", route_option(Route::Asio).c_str(), shell_word(listed.id).c_str());
		if (o.rates.empty() && o.dsd_rates.empty()) std::printf("    it could not be asked what it takes now (in use by another program?)\n");
		else print_abilities(o);
	}
	if (!drivers.empty()) std::printf("  ASIO is a registered trademark of Steinberg Media Technologies GmbH.\n");
#endif
	return 0;
}

int probe(const std::vector<TrackRef>& tracks) {
	int bad = 0;
	for (auto& t : tracks) {
		try {
			auto src = open_source(t);
			const auto& in = src->info();
			std::printf("%-58.58s  %-16s %-30s %8s  %s%s%s\n", t.label().c_str(), src->codec().c_str(),
			            src->format().describe().c_str(), clock_str(src->duration()).c_str(), in.title.c_str(),
			            in.artist.empty() ? "" : " — ", in.artist.c_str());
			// A stream a receiver decodes itself: what it would be handed.
			if (const CodedStream coded = src->coded_stream(); coded.coding != Coding::None)
				std::printf("%-58.58s  as a stream for a receiver: %s\n", "", coded_format(coded.coding, coded.rate, coded.channels, coded.objects).describe().c_str());
		} catch (const std::exception& e) {
			std::printf("%-58.58s  ERROR: %s\n", t.label().c_str(), e.what());
			++bad;
		}
	}
	return bad ? 1 : 0;
}

int decode_only(const std::vector<TrackRef>& tracks) {
	std::vector<uint8_t> buf(256 * 1024);
	int bad = 0;
	for (auto& t : tracks) {
		if (g_interrupted) break;
		auto t0 = std::chrono::steady_clock::now();
		try {
			auto src = open_source(t);
			// Part by part, where the audio becomes another kind (a recording that changes its rate).
			double secs = 0;
			int kinds = 1;
			for (;;) {
				const auto& f = src->format();
				const double bps = f.kind == SampleKind::DSD ? f.rate / 8.0 * f.channels : (double)f.rate * f.frame_bytes();
				uint64_t total = 0;
				size_t n;
				while (!g_interrupted && (n = src->read(buf.data(), buf.size())) > 0) total += n;
				secs += total / bps;
				double from = 0;
				if (g_interrupted || !src->again() || !src->go_on(from)) break;
				++kinds;
			}
			const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
			const double diff = src->duration() > 0 ? secs - src->duration() : 0;
			const bool ok = src->duration() <= 0 || std::abs(diff) < 1.0;
			if (!ok) ++bad;
			std::string note;
			if (src->damaged_frames() > 0) note = "  " + std::to_string(src->damaged_frames()) + " piece(s) of audio damaged or missing";
			if (kinds > 1) note += "  in " + std::to_string(kinds) + " kinds of audio, one after the other";
			std::printf("%s %-58.58s %-16s decoded %8s of %8s  (%.0fx realtime)%s\n", ok ? "ok " : "BAD", t.label().c_str(),
			            src->codec().c_str(), clock_str(secs).c_str(), clock_str(src->duration()).c_str(), wall > 0 ? secs / wall : 0.0,
			            note.c_str());
		} catch (const std::exception& e) {
			std::printf("ERR %-58.58s %s\n", t.label().c_str(), e.what());
			++bad;
		}
		std::fflush(stdout);
	}
	return bad ? 1 : 0;
}


// True if the file carries an SACD Master TOC (standard position or after 65536 extra sectors).
bool looks_like_sacd_iso(const std::string& path) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	bool found = false;
	for (long long sector : {510LL, 510LL + 65536LL}) {
		char id[8] = {};
		if (fseeko(f, (off_t)(sector * 2048), SEEK_SET) == 0 && std::fread(id, 1, 8, f) == 8 && std::memcmp(id, "SACDMTOC", 8) == 0) {
			found = true;
			break;
		}
	}
	std::fclose(f);
	return found;
}

// Read about `seconds` of audio; true if any audio came out.
bool read_some(Source& src, double seconds, std::vector<uint8_t>& buf) {
	const auto& f = src.format();
	const double bps = f.kind == SampleKind::DSD ? f.rate / 8.0 * f.channels : (double)f.rate * f.frame_bytes();
	const uint64_t want = (uint64_t)(seconds * bps);
	uint64_t got = 0;
	while (got < want) {
		size_t n = src.read(buf.data(), std::min<uint64_t>(buf.size(), want - got));
		if (n == 0 && src.waiting()) continue;       // a station that has nothing yet (it ends by itself if nothing comes)
		if (n == 0) break;
		got += n;
	}
	return got > 0;
}

// Check one file in-process; returns "VERDICT\tpath\treason". Before each track it writes a mark
// "\x01<track>/<tracks>\n" to progress_fd, so that the parent knows how far the check came if a
// decoder takes the process down.
std::string check_one(const std::string& path, int progress_fd) {
	std::vector<uint8_t> buf(256 * 1024);
	if (ext_of(path) == ".iso" && !looks_like_sacd_iso(path) && dvd_parts(path).empty()) return "SKIP\t" + path + "\tnot a supported disc image";
	std::string verdict = "OK", reason;
	auto tracks = expand_path(path);
	if (tracks.empty()) { verdict = "UNPLAYABLE"; reason = "no tracks"; }
	int ok_tracks = 0;
	uint64_t damaged = 0;
	bool damaged_dsd = false;
	size_t number = 0;
	for (const auto& t : tracks) {
		++number;
		if (progress_fd >= 0) {
			const std::string mark = "\x01" + std::to_string(number) + "/" + std::to_string(tracks.size()) + "\n";
			const auto w = write(progress_fd, mark.data(), (unsigned)mark.size());
			(void)w;
		}
		try {
			auto src = open_source(t);
			if (!read_some(*src, 1.0, buf)) throw SourceError("no audio at the start");
			const double d = src->duration();
			bool late_ok = true;
			if (d > 6) {
				for (double at : {d * 0.5, d - 3.0}) {
					// A fault further in leaves a track that plays from its start PARTIAL, also when
					// it is raised (a file whose format changes in the middle, say).
					std::string why;
					bool fine = false;
					try {
						fine = src->seek(at) && read_some(*src, 0.5, buf);
					} catch (const std::exception& e) {
						why = std::string(" (") + e.what() + ")";
					}
					if (!fine) {
						late_ok = false;
						reason = "fails at " + clock_str(at) + " of " + clock_str(d) + why;
						break;
					}
				}
			}
			++ok_tracks;
			damaged += src->damaged_frames();
			if (src->damaged_frames() > 0 && src->format().kind == SampleKind::DSD) damaged_dsd = true;
			if (!late_ok) verdict = "PARTIAL";
		} catch (const std::exception& e) {
			if (reason.empty()) reason = e.what();
			if (verdict == "OK") verdict = "PARTIAL";
		}
	}
	if (ok_tracks == 0) verdict = "UNPLAYABLE";
	if (damaged > 0) {
		// In DSD a damaged piece is a hole (silence) or audio missing from the file. In PCM files a
		// single bad packet is common (junk after the last frame of an MP3) and the file plays on,
		// so it is mentioned without changing the verdict.
		if (damaged_dsd && verdict == "OK") verdict = "PARTIAL";
		if (!reason.empty()) reason += "; ";
		reason += std::to_string(damaged) + " piece(s) of audio damaged or missing in the parts that were read";
	}
	for (char& c : reason) if (c == '\t' || c == '\n') c = ' ';
	return verdict + "\t" + path + "\t" + reason;
}

// What the parent makes of the child's output (the progress marks and the result line), and of
// how the child ended (`how`: empty when it ended by itself).
std::string verdict_of(const std::string& path, const std::string& out, const std::string& how) {
	std::string result, last_mark;
	for (size_t at = 0; at < out.size();) {
		size_t end = out.find('\n', at);
		if (end == std::string::npos) end = out.size();
		if (out[at] == '\x01') last_mark = out.substr(at + 1, end - at - 1);
		else if (end > at) result = out.substr(at, end - at) + "\n";
		at = end + 1;
	}
	if (!how.empty() || result.empty()) {
		const std::string what = how.empty() ? "checker produced no result" : how;
		// "3/12" means the third of twelve tracks was being checked: the ones before it were fine.
		const int at_track = last_mark.empty() ? 0 : std::atoi(last_mark.c_str());
		if (at_track > 1) result = "PARTIAL\t" + path + "\t" + what + " in track " + last_mark + "; the tracks before it are fine\n";
		else result = "UNPLAYABLE\t" + path + "\t" + what + "\n";
	}
	return result;
}

// Each file is checked in a child process: a decoder crash (FFmpeg asserts on some garbage input)
// or a hang then only marks that file, instead of ending the whole scan.
#ifdef _WIN32
// Windows has no fork(): the child is this program again, told to check one file.
int check(const std::vector<std::string>& files) {
	int bad = 0;
	const std::string self = own_program_path();
	for (const auto& path : files) {
		if (g_interrupted) break;
		HelperProcess child;
		if (!child.start(self, {"--check-one", path})) {
			std::fprintf(stderr, "arietta-play: the checker could not be started\n");
			return 2;
		}
		std::string out;
		char tmp[4096];
		std::string how;
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(180);
		for (;;) {
			HelperProcess::wait_any({&child}, 200);
			const long n = child.take(tmp, sizeof tmp);
			if (n == 0) break;
			if (n > 0) out.append(tmp, (size_t)n);
			if (std::chrono::steady_clock::now() > until) {
				how = "decoder hung (killed after 180 s)";
				break;
			}
		}
		child.stop(true);
		const std::string result = verdict_of(path, out, how);
		if (!result.starts_with("OK")) ++bad;
		std::fputs(result.c_str(), stdout);
		std::fflush(stdout);
	}
	return bad ? 1 : 0;
}
#else
int check(const std::vector<std::string>& files) {
	int bad = 0;
	for (const auto& path : files) {
		if (g_interrupted) break;
		int fds[2];
		if (pipe(fds) != 0) { std::perror("pipe"); return 2; }
		pid_t pid = fork();
		if (pid == 0) {
			close(fds[0]);
			std::string line = check_one(path, fds[1]) + "\n";
			ssize_t w = write(fds[1], line.data(), line.size());
			(void)w;
			_exit(0);
		}
		close(fds[1]);
		std::string out;
		char tmp[4096];
		bool timed_out = false;
		for (;;) {
			pollfd pfd{fds[0], POLLIN, 0};
			int pr = poll(&pfd, 1, 180000);
			if (pr == 0) { timed_out = true; kill(pid, SIGKILL); break; }
			if (pr < 0) { if (errno == EINTR) continue; break; }
			ssize_t n = read(fds[0], tmp, sizeof tmp);
			if (n <= 0) break;
			out.append(tmp, (size_t)n);
		}
		close(fds[0]);
		int status = 0;
		waitpid(pid, &status, 0);
		const std::string how = timed_out ? "decoder hung (killed after 180 s)"
		                      : WIFSIGNALED(status) ? "decoder crashed (signal " + std::to_string(WTERMSIG(status)) + ")"
		                      : std::string();
		const std::string result = verdict_of(path, out, how);
		if (!result.starts_with("OK")) ++bad;
		std::fputs(result.c_str(), stdout);
		std::fflush(stdout);
	}
	return bad ? 1 : 0;
}
#endif

// A text that is no rule, with a mark under the place where it stops being one.
void print_rule_error(const char* program, const std::string& rule, const QueryError& error) {
	std::fprintf(stderr, "%s: this is not a rule: %s\n  %s\n  %*s^\n", program, error.what.c_str(), rule.c_str(), (int)std::min(error.at, rule.size()), "");
}

// Puts what was asked of the library into the queue. 0, or the exit code if nothing is to be played.
int queue_from_library(Library& library, const std::string& album, const std::string& artist, const std::string& find, const std::string& playlist, const std::string& where,
                       bool multichannel, std::vector<TrackRef>& tracks) {
	if (!where.empty()) {
		std::vector<TrackRow> found;
		QueryError error;
		if (!library.find_by_rule(where, found, &error)) {
			print_rule_error("arietta-play", where, error);
			return 2;
		}
		if (found.empty()) {
			std::fprintf(stderr, "arietta-play: the rule finds no tracks in the library: %s\n", where.c_str());
			return 1;
		}
		for (const TrackRow& t : found) tracks.push_back(t.ref());
	}
	if (!playlist.empty()) {
		PlaylistRow row;
		const bool number = std::all_of(playlist.begin(), playlist.end(), [](char c) { return c >= '0' && c <= '9'; });
		int64_t id = number && library.playlist(std::atoll(playlist.c_str()), row) ? row.id : library.find_playlist(playlist);
		if (id == 0) {
			std::fprintf(stderr, "arietta-play: there is no playlist called \"%s\"\n", playlist.c_str());
			for (const PlaylistRow& p : library.playlists()) std::fprintf(stderr, "  %6lld  %s  (%d entries)\n", (long long)p.id, p.name.c_str(), p.entries);
			return 1;
		}
		for (const PlaylistEntry& e : library.playlist_entries(id))
			if (!e.taken) tracks.push_back(e.track.ref());         // (another song lies at that one's path)
	}
	// An album's tracks in the form asked for: the stereo one, or with --multichannel the other where there is one.
	const auto add_album = [&](int64_t id) {
		const std::vector<TrackRow> all = library.album_tracks(id, true);
		const bool has_other = std::any_of(all.begin(), all.end(), [](const TrackRow& t) { return t.alternate; });
		for (const TrackRow& t : all)
			if (t.alternate == (multichannel && has_other)) tracks.push_back(t.ref());
	};
	const auto describe = [](const AlbumRow& a) {
		std::fprintf(stderr, "  %6lld  %s - %s%s  (%d tracks, %s%s)\n", (long long)a.id, a.artist.c_str(), a.title.c_str(),
		             a.year ? (" [" + std::to_string(a.year) + "]").c_str() : "", a.tracks, a.format.c_str(), a.channels > 2 ? ", with a multichannel form" : "");
	};
	if (!album.empty()) {
		AlbumRow one;
		const bool number = std::all_of(album.begin(), album.end(), [](char c) { return c >= '0' && c <= '9'; });
		if (number && library.album(std::atoll(album.c_str()), one)) {
			add_album(one.id);
		} else {
			const std::vector<AlbumRow> found = library.search(album, 40).albums;
			if (found.empty()) {
				std::fprintf(stderr, "arietta-play: no album in the library for: %s\n", album.c_str());
				return 1;
			}
			if (found.size() > 1) {
				std::fprintf(stderr, "arietta-play: several albums for \"%s\". Say more, or give the number:\n", album.c_str());
				for (const AlbumRow& a : found) describe(a);
				return 2;
			}
			add_album(found[0].id);
		}
	}
	if (!artist.empty()) {
		std::vector<PersonRow> found;
		for (const PersonRow& p : library.search(artist, 40).people)
			if (p.albums > 0) found.push_back(p);
		if (found.empty()) {
			std::fprintf(stderr, "arietta-play: no artist in the library for: %s\n", artist.c_str());
			return 1;
		}
		if (found.size() > 1) {
			// Of several, the one whose name is exactly that; otherwise the listener has to say.
			std::vector<PersonRow> exact;
			for (const PersonRow& p : found)
				if (fold(p.name) == fold(artist)) exact.push_back(p);
			if (exact.size() != 1) {
				std::fprintf(stderr, "arietta-play: several artists for \"%s\". Say more:\n", artist.c_str());
				for (const PersonRow& p : found) std::fprintf(stderr, "  %s  (%d albums)\n", p.name.c_str(), p.albums);
				return 2;
			}
			found = exact;
		}
		AlbumQuery by;
		by.person = found[0].id;
		by.order = AlbumQuery::Order::Year;
		const std::vector<AlbumRow> albums = library.albums(by);
		if (albums.empty()) {
			std::fprintf(stderr, "arietta-play: no albums by %s in the library\n", found[0].name.c_str());
			return 1;
		}
		for (const AlbumRow& a : albums) add_album(a.id);
	}
	if (!find.empty()) {
		const std::vector<TrackRow> found = library.search(find, 500).tracks;
		if (found.empty()) {
			std::fprintf(stderr, "arietta-play: no tracks in the library for: %s\n", find.c_str());
			return 1;
		}
		for (const TrackRow& t : found) tracks.push_back(t.ref());
	}
	return 0;
}

}  // namespace

int main(int argc, char** argv) {
	cli::prepare_console();
	// The child of --check on a system without fork() (check() above): one file, its verdict on the output.
	if (argc == 3 && std::strcmp(argv[1], "--check-one") == 0) {
#ifdef _WIN32
		_setmode(_fileno(stdout), _O_BINARY);
#endif
		std::fflush(stdout);
		const std::string line = check_one(argv[2], 1) + "\n";
		std::fwrite(line.data(), 1, line.size(), stdout);
		return 0;
	}
	std::string target;
	bool want_probe = false, want_decode = false, want_check = false, multichannel = false;
	std::vector<std::string> paths;
	const char* usage = "usage: arietta-play [--version] [--outputs] [--report] [--device-check] [--self-test [--capture DEVICE] [--self-test-level DB] [--self-test-rate HZ] [--self-test-bits 16|24]] [--players] [--probe|--decode-only|--check] [--files0-from F] [--target NODE | --direct DEVICE [--lead-in S] | --asio DRIVER | --player WHERE | --cast WHERE | --airplay WHERE [--airplay-delay S] | --endpoint WHERE [--pair FIGURES]]\n"
	                    "                    [--multichannel] [--album WORDS|NUMBER] [--artist WORDS] [--find WORDS] [--playlist NAME] [--where RULE] [--library FILE]\n"
	                    "                    [--dsd auto|native|pcm|dop] [--dop] [--resample auto|off]\n"
	                    "                    [--bits auto|off|16|24] [--volume DB] [--downmix auto|off] [--mix-levels CENTRE,SURROUNDS[,lfe]]\n"
	                    "                    [--deemphasis auto|off] [--noise-shaping on|off] [--crossfade S] [--crossfade-albums]\n"
	                    "                    [--dsd-filter standard|steep|wide] [--dsd-gain 0|6]\n"
	                    "                    [--loudness off|track|album|auto] [--loudness-target LUFS] [--loudness-dsd] [--eq FILE]\n"
	                    "                    [--convolve FILE]... [--crossfeed light|medium|strong|HZ,DB] [--speed X] [--pitch SEMITONES]\n"
	                    "                    [--to-dsd 64|128|256|512] [--modulator ahead|7|5] [--dsd-stays] [--dsd-card-volume]\n"
	                    "                    [--upsample] [--upsample-to highest|Nx|RATE[,any]|=RATE] [--filter sharp|sharp-minimum|gentle|gentle-minimum|sharp-intermediate|apodizing]\n"
	                    "                    [--] FILE|DIR...";
	Player::DsdMode dsd_mode = Player::DsdMode::Auto;
	Player::StreamMode stream_mode = Player::StreamMode::Auto;
	bool allow_dop = false, dop_only = false, want_outputs = false, want_report = false, want_device_check = false, want_players = false;
	bool want_self_test = false;
	std::string capture_device;
	double self_test_level = -40;
	uint32_t self_test_rate = 0;
	unsigned self_test_bits = 0;
	std::string player_at, cast_at_where, airplay_at_where, endpoint_at, pair_figures, player_as = "wav", player_dsd = "auto", player_tracks = "each";
	uint32_t player_rate = 0;
	unsigned player_bits = 0;
	std::string alsa_device, asio_driver;
	double lead_in = -1;   // as the output needs
	double airplay_delay = 0.5;
	Player::ResampleMode resample_mode = Player::ResampleMode::Auto;
	int output_bits = 0;
	double volume_db = 0.0;
	Player::DownmixMode downmix_mode = Player::DownmixMode::Auto;
	bool deemphasis = true;
	CrossfadeSetting crossfade;
	MixLevels mix_levels;
	DsdConversion dsd_to_pcm;
	LevelMode level_mode = LevelMode::Off;
	bool level_dsd = false;
	double level_target = kReferenceLufs;
	std::shared_ptr<EqProfile> equaliser;
	std::vector<std::string> correction_files;
	std::shared_ptr<Correction> correction;
	CrossfeedSetting crossfeed;
	SpeedSetting speed;
	uint32_t to_dsd = 0;
	unsigned to_dsd_order = 0;
	bool upsampling = false;
	bool dsd_stays = false;
	bool card_volume = false;
	UpsampleTo upsample_to;
	ResampleFilter filter = ResampleFilter::Sharp;
	std::string library_file, want_album, want_artist, want_find, want_playlist, want_where;
	bool options_done = false;
	for (int a = 1; a < argc; ++a) {
		std::string s = argv[a];
		if (options_done || s.empty() || s[0] != '-' || s == "-") {
			// A folder is searched for audio files by extension. A file named on the command line is
			// always tried, whatever it is called.
			std::error_code ec;
			if (is_stream_url(s)) paths.push_back(s);     // a station (radio.h)
			else if (fs::is_directory(s, ec)) collect(s, paths);
			else if (fs::exists(s, ec)) paths.push_back(s);
			else std::fprintf(stderr, "arietta-play: no such file or folder: %s\n", s.c_str());
			continue;
		}
		if (s == "--") options_done = true;
		else if (s == "--probe") want_probe = true;
		else if (s == "--decode-only") want_decode = true;
		else if (s == "--check") want_check = true;
		else if ((s == "--files0-from" || s == "--target" || s == "--alsa" || s == "--direct" || s == "--asio" || s == "--lead-in" || s == "--player" || s == "--cast" || s == "--airplay" || s == "--airplay-delay" || s == "--endpoint" || s == "--pair" || s == "--player-as" || s == "--player-tracks" || s == "--player-rate" || s == "--player-bits" || s == "--player-dsd" || s == "--dsd" || s == "--streams" || s == "--resample" || s == "--bits" || s == "--volume" || s == "--downmix" || s == "--deemphasis" || s == "--noise-shaping" || s == "--crossfade" || s == "--mix-levels" || s == "--dsd-filter" || s == "--dsd-gain" || s == "--loudness-target" || s == "--loudness" || s == "--eq" || s == "--convolve" || s == "--crossfeed" || s == "--speed" || s == "--pitch" || s == "--to-dsd" || s == "--modulator" || s == "--filter" || s == "--upsample-to" ||
		          s == "--album" || s == "--artist" || s == "--find" || s == "--playlist" || s == "--where" || s == "--library" || s == "--capture" ||
		          s == "--self-test-level" || s == "--self-test-rate" || s == "--self-test-bits") && a + 1 >= argc) {
			std::fprintf(stderr, "arietta-play: %s needs a value\n%s\n", s.c_str(), usage);
			return 2;
		}
		// An output named after its option is never another option: a Windows id typed in
		// PowerShell without quotes is left out by it, and the option after it was taken for the id.
		else if ((s == "--target" || s == "--alsa" || s == "--direct" || s == "--asio" || s == "--player" || s == "--cast" || s == "--airplay" || s == "--endpoint" || s == "--capture") &&
		         std::string(argv[a + 1]).rfind("--", 0) == 0) {
			std::fprintf(stderr, "arietta-play: %s needs the output after it, as --outputs lists it (an id in braces in quotes: PowerShell leaves it out without them)\n", s.c_str());
			return 2;
		}
		else if (s == "--files0-from") {
			std::FILE* lf = std::fopen(argv[++a], "rb");
			if (!lf) { std::perror(argv[a]); return 2; }
			std::string cur;
			for (int c; (c = std::fgetc(lf)) != EOF;) {
				if (c == 0) { if (!cur.empty()) paths.push_back(cur); cur.clear(); }
				else cur.push_back((char)c);
			}
			if (!cur.empty()) paths.push_back(cur);
			std::fclose(lf);
		}
		else if (s == "--outputs") want_outputs = true;
		else if (s == "--report") want_report = true;
		else if (s == "--device-check") want_device_check = true;
		else if (s == "--self-test") want_self_test = true;
		else if (s == "--capture") capture_device = argv[++a];
		else if (s == "--self-test-level") {
			size_t used = 0;
			const double db = parse_number(argv[++a], 1, &used);
			if (used == 0 || db > 0 || db < -80) {
				std::fprintf(stderr, "arietta-play: --self-test-level takes the pattern's peaks in dB below full scale, -80 to 0\n");
				return 2;
			}
			self_test_level = db;
		} else if (s == "--self-test-rate") {
			self_test_rate = (uint32_t)std::atol(argv[++a]);
			if (self_test_rate < 8000 || self_test_rate > 768000) {
				std::fprintf(stderr, "arietta-play: --self-test-rate takes a sample rate in Hz (8000 to 768000)\n");
				return 2;
			}
		} else if (s == "--self-test-bits") {
			self_test_bits = (unsigned)std::atoi(argv[++a]);
			if (self_test_bits != 16 && self_test_bits != 24) {
				std::fprintf(stderr, "arietta-play: --self-test-bits takes 16 or 24\n");
				return 2;
			}
		}
		else if (s == "--multichannel") multichannel = true;
		else if (s == "--album") want_album = argv[++a];
		else if (s == "--artist") want_artist = argv[++a];
		else if (s == "--find") want_find = argv[++a];
		else if (s == "--playlist") want_playlist = argv[++a];
		else if (s == "--where") want_where = argv[++a];
		else if (s == "--library") library_file = argv[++a];
		else if (s == "--dop") allow_dop = true;
		else if (s == "--target") target = argv[++a];
		else if (s == "--alsa" || s == "--direct") alsa_device = argv[++a];
		else if (s == "--asio") asio_driver = argv[++a];
		else if (s == "--players") want_players = true;
		else if (s == "--player") player_at = argv[++a];
		else if (s == "--cast") cast_at_where = argv[++a];
		else if (s == "--airplay") airplay_at_where = argv[++a];
		else if (s == "--endpoint") endpoint_at = argv[++a];
		else if (s == "--pair") pair_figures = argv[++a];
		else if (s == "--player-as") player_as = argv[++a];
		else if (s == "--player-tracks") player_tracks = argv[++a];
		else if (s == "--player-rate") player_rate = (uint32_t)std::atol(argv[++a]);
		else if (s == "--player-bits") player_bits = (unsigned)std::atoi(argv[++a]);
		else if (s == "--player-dsd") player_dsd = argv[++a];
		else if (s == "--eq") {
			equaliser = std::make_shared<EqProfile>();
			std::string why;
			if (!read_eq(argv[++a], *equaliser, &why)) {
				std::fprintf(stderr, "arietta-play: %s\n", why.c_str());
				return 2;
			}
			if (equaliser->passed_over > 0)
				std::fprintf(stderr, "arietta-play: %d line%s of the equaliser's file could not be read as filters and are left out\n", equaliser->passed_over,
				             equaliser->passed_over == 1 ? "" : "s");
		}
		else if (s == "--convolve") {
			const std::string named = argv[++a];
			std::error_code ec;
			if (std::filesystem::is_directory(named, ec)) {
				const std::vector<std::string> inside = correction_files_in(named);
				correction_files.insert(correction_files.end(), inside.begin(), inside.end());
			} else {
				correction_files.push_back(named);
			}
		}
		else if (s == "--crossfeed") {
			if (!parse_crossfeed(argv[++a], crossfeed)) {
				std::fprintf(stderr, "arietta-play: --crossfeed takes light, medium, strong, off, or two numbers as in 700,6 (Hz from 300 to 2000, dB from 1 to 20)\n");
				return 2;
			}
		}
		else if (s == "--to-dsd") {
			const std::string n = argv[++a];
			to_dsd = n == "64" ? 2822400 : n == "128" ? 5644800 : n == "256" ? 11289600 : n == "512" ? 22579200 : 0;
			if (to_dsd == 0 && n != "off") {
				std::fprintf(stderr, "arietta-play: --to-dsd takes 64, 128, 256 or 512\n");
				return 2;
			}
		}
		else if (s == "--modulator") {
			const std::string n = argv[++a];
			if (n != "ahead" && n != "5" && n != "7") {
				std::fprintf(stderr, "arietta-play: --modulator takes ahead, 7 or 5\n");
				return 2;
			}
			to_dsd_order = n == "5" ? 5 : n == "7" ? 7 : 0;
		}
		else if (s == "--dsd-stays") dsd_stays = true;
		else if (s == "--dsd-card-volume") card_volume = true;
		else if (s == "--upsample") upsampling = true;
		else if (s == "--upsample-to") {
			if (!parse_upsample_to(argv[++a], upsample_to)) {
				std::fprintf(stderr, "arietta-play: --upsample-to takes highest, 2x, 4x, 8x, 16x, a rate (192000 or 192k) with or without \",any\", or =RATE\n");
				return 2;
			}
			upsampling = true;
		}
		else if (s == "--filter") {
			if (!parse_resample_filter(argv[++a], filter)) {
				std::fprintf(stderr, "arietta-play: --filter takes sharp, sharp-minimum, gentle, gentle-minimum, sharp-intermediate or apodizing\n");
				return 2;
			}
		}
		else if (s == "--speed" || s == "--pitch") {
			const std::string text = argv[++a];
			size_t used = 0;
			const double x = parse_number(text, 0, &used);
			const bool is_speed = s == "--speed";
			if (text.empty() || used != text.size() || (is_speed ? x < SpeedSetting::kLowest || x > SpeedSetting::kHighest : std::fabs(x) > SpeedSetting::kMostSemitones)) {
				std::fprintf(stderr, is_speed ? "arietta-play: --speed takes a number from 0.25 to 4, for example 1.5 (half as fast again) or 0.8\n%s\n"
				                              : "arietta-play: --pitch takes semitones from -12 to 12, for example -1 or 0.5\n%s\n", usage);
				return 2;
			}
			(is_speed ? speed.speed : speed.semitones) = x;
			if (!speed_available()) {
				std::fprintf(stderr, "arietta-play: %s needs Rubber Band, and this build has none\n", s.c_str());
				return 2;
			}
		}
		else if (s == "--loudness-dsd") level_dsd = true;
		else if (s == "--loudness-target") {
			const std::string text = argv[++a];
			size_t used = 0;
			level_target = parse_number(text, 0, &used);
			if (text.empty() || used != text.size() || level_target < -31 || level_target > -10) {
				std::fprintf(stderr, "arietta-play: --loudness-target takes a loudness in LUFS from -31 to -10, for example -23 (EBU R 128), -18 (ReplayGain) or -14\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--loudness") {
			const std::string mode = argv[++a];
			if (mode == "off") level_mode = LevelMode::Off;
			else if (mode == "track") level_mode = LevelMode::Track;
			else if (mode == "album") level_mode = LevelMode::Album;
			else if (mode == "auto") level_mode = LevelMode::Auto;
			else {
				std::fprintf(stderr, "arietta-play: --loudness takes off, track, album or auto\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--downmix") {
			const std::string mode = argv[++a];
			if (mode == "auto") downmix_mode = Player::DownmixMode::Auto;
			else if (mode == "off") downmix_mode = Player::DownmixMode::Off;
			else {
				std::fprintf(stderr, "arietta-play: --downmix takes auto or off\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--crossfade") {
			const std::string text = argv[++a];
			size_t used = 0;
			crossfade.seconds = parse_number(text, -1, &used);
			if (text.empty() || used != text.size() || crossfade.seconds < 0 || crossfade.seconds > kLongestCrossfade) {
				std::fprintf(stderr, "arietta-play: --crossfade takes seconds from 0 (off) to 12, for example 4\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--crossfade-albums") crossfade.within_albums = true;
		else if (s == "--deemphasis") {
			const std::string mode = argv[++a];
			if (mode == "auto") deemphasis = true;
			else if (mode == "off") deemphasis = false;
			else {
				std::fprintf(stderr, "arietta-play: --deemphasis takes auto (undone where a disc or its cue sheet says it was mastered with pre-emphasis) or off\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--noise-shaping") {
			const std::string mode = argv[++a];
			if (mode == "on" || mode == "off") set_noise_shaping(mode == "on");
			else {
				std::fprintf(stderr, "arietta-play: --noise-shaping takes on (the dither's hiss moved to where the ear hears least, at 16 bits and fewer, 44.1 and 48 kHz) or off\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--dsd-filter") {
			if (!dsd_filter_from(argv[++a], dsd_to_pcm.filter)) {
				std::fprintf(stderr, "arietta-play: --dsd-filter takes standard (flat to 22 kHz, nothing above 60), steep (20 and 24) or wide (40 and 80)\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--dsd-gain") {
			const std::string g = argv[++a];
			if (g == "0") dsd_to_pcm.gain_db = 0;
			else if (g == "6" || g == "+6") dsd_to_pcm.gain_db = kDsdReferenceGainDb;
			else {
				std::fprintf(stderr, "arietta-play: --dsd-gain takes 0 or 6 (dB; at 6 the SACD reference level is PCM full scale, and louder discs clip)\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--mix-levels") {
			// "-4.5,-6", "-3,off,lfe": the centre's and the surrounds' levels in dB, and the bass channel mixed in.
			const std::string text = argv[++a];
			std::vector<std::string> parts;
			for (size_t from = 0;;) {
				const size_t comma = text.find(',', from);
				parts.push_back(text.substr(from, comma == std::string::npos ? std::string::npos : comma - from));
				if (comma == std::string::npos) break;
				from = comma + 1;
			}
			bool ok = parts.size() == 2 || (parts.size() == 3 && parts[2] == "lfe");
			const auto level = [&](const std::string& t, bool may_be_off, double& out) {
				if (may_be_off && t == "off") {
					out = -100;
					return;
				}
				size_t used = 0;
				out = parse_number(t, 1, &used);
				if (t.empty() || used != t.size() || out > 0 || out < -20) ok = false;
			};
			if (ok) {
				level(parts[0], false, mix_levels.centre_db);
				level(parts[1], true, mix_levels.surround_db);
				mix_levels.lfe = parts.size() == 3;
			}
			if (!ok) {
				std::fprintf(stderr, "arietta-play: --mix-levels takes the centre's and the surrounds' levels in dB (0 to -20; the surrounds also off), and lfe to mix the bass channel in, for example -4.5,-6 or -3,off,lfe\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--airplay-delay") {
			const std::string text = argv[++a];
			size_t used = 0;
			airplay_delay = parse_number(text, -1, &used);
			if (used != text.size() || text.empty() || airplay_delay < 0.25 || airplay_delay > 4) {
				std::fprintf(stderr, "arietta-play: --airplay-delay takes seconds from 0.25 to 4, for example 0.5\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--lead-in") {
			const std::string text = argv[++a];
			size_t used = 0;
			lead_in = parse_number(text, -1, &used);
			if (used != text.size() || text.empty() || lead_in < 0 || lead_in > 10) {
				std::fprintf(stderr, "arietta-play: --lead-in takes seconds from 0 to 10, for example 1.5\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--volume") {
			// In dB, 0 or below: "--volume -12". 0 is full volume and touches nothing.
			const std::string text = argv[++a];
			size_t used = 0;
			volume_db = parse_number(text, 1, &used);
			if (text.empty() || used != text.size() || volume_db > 0.0) {
				std::fprintf(stderr, "arietta-play: --volume takes decibels at or below 0, for example -12\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--bits") {
			const std::string value = argv[++a];
			if (value == "auto") output_bits = 0;
			else if (value == "off") output_bits = -1;
			else if (value == "16") output_bits = 16;
			else if (value == "24") output_bits = 24;
			else {
				std::fprintf(stderr, "arietta-play: --bits takes auto, off, 16 or 24\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--resample") {
			const std::string mode = argv[++a];
			if (mode == "auto") resample_mode = Player::ResampleMode::Auto;
			else if (mode == "off") resample_mode = Player::ResampleMode::Off;
			else {
				std::fprintf(stderr, "arietta-play: --resample takes auto or off\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "--streams") {
			const std::string mode = argv[++a];
			if (mode == "auto") stream_mode = Player::StreamMode::Auto;
			else if (mode == "off") stream_mode = Player::StreamMode::Off;
			else {
				std::fprintf(stderr, "arietta-play: --streams takes auto or off\n");
				return 2;
			}
		} else if (s == "--dsd") {
			const std::string mode = argv[++a];
			if (mode == "auto") dsd_mode = Player::DsdMode::Auto;
			else if (mode == "native") dsd_mode = Player::DsdMode::Native;
			else if (mode == "pcm") dsd_mode = Player::DsdMode::Pcm;
			else if (mode == "dop") {
				dsd_mode = Player::DsdMode::Native;   // no conversion to PCM
				dop_only = true;
			} else {
				std::fprintf(stderr, "arietta-play: --dsd takes auto, native, pcm or dop\n%s\n", usage);
				return 2;
			}
		}
		else if (s == "-h" || s == "--help") {
			std::puts(usage);
			return 0;
		} else if (s == "--version") {
			std::printf("arietta-play %s\n", arietta_version().c_str());
			return 0;
		} else {
			std::fprintf(stderr, "arietta-play: unknown option %s\n%s\n", s.c_str(), usage);
			return 2;
		}
	}
	if (want_outputs) return print_outputs();
	// The device chosen: by its way and its id (none named: the system's default).
	const Route route_chosen = !asio_driver.empty() ? Route::Asio : !alsa_device.empty() ? Route::Direct : Route::Shared;
	const std::string device_chosen = !asio_driver.empty() ? asio_driver : !alsa_device.empty() ? alsa_device : target;
	if (want_report) {
		std::fputs(output_report(route_chosen, device_chosen).c_str(), stdout);
		return 0;
	}
	if (want_device_check) {
		const Route route = route_chosen;
		CheckOptions how;
		how.dsd = dsd_mode == Player::DsdMode::Native;
		how.dop = allow_dop;
		how.output.lead_in = lead_in;
		const char* check_trust = std::getenv("ARIETTA_DOP_TRUST_VIRTUAL");
		how.output.trust_virtual = check_trust && *check_trust == '1';
		const char* check_clock = std::getenv("ARIETTA_ALSA_TRUST_CLOCK");
		how.output.trust_clock = check_clock && *check_clock == '1';
		std::printf("A silent check: digital silence in every format the output says it takes.\n"
		            "Turn the volume down first all the same: a device that misreads a format can make noise of silence%s.\n",
		            how.dsd ? ", and DSD silence read as PCM is a thump" : "");
#ifdef _WIN32
		DWORD console_mode = 0;   // _isatty() says yes to NUL too: only a console is asked
		const bool asking = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &console_mode) != 0;
#else
		const bool asking = isatty(STDIN_FILENO);
#endif
		if (asking) {
			std::printf("Press Enter to begin (Ctrl+C to leave it).\n");
			std::fflush(stdout);
			char line[16];
			if (!std::fgets(line, sizeof line, stdin)) return 1;
		}
		std::signal(SIGINT, [](int) { g_interrupted = true; });
		std::signal(SIGTERM, [](int) { g_interrupted = true; });
		const std::vector<CheckResult> results = check_device(route, device_chosen, how, [](const std::string& line) {
			std::printf("%s\n", line.c_str());
			std::fflush(stdout);
		}, g_interrupted);
		const bool clean = !results.empty() && std::all_of(results.begin(), results.end(), [](const CheckResult& r) { return r.opened && r.findings.empty(); });
		return results.empty() ? 1 : clean ? 0 : 3;
	}
	if (want_players) {
		std::printf("Asking the network who is there ...\n");
		std::vector<MdnsService> named;
		std::thread mdns_look([&named] { named = mdns_find({"_googlecast._tcp", "_raop._tcp"}, 3000); });
		std::vector<UpnpPlayer> players = upnp_find(3000, UpnpOutput::kPort);
		mdns_look.join();
		std::vector<std::string> receivers;
		for (const MdnsService& s : named)
			if (s.kind == "_raop._tcp") receivers.push_back(s.address);
		upnp_ask_also(players, receivers);
		std::vector<CastDevice> casts;
		std::vector<AirPlayDevice> airplays;
		for (const MdnsService& s : named) {
			if (s.kind == "_googlecast._tcp") casts.push_back(cast_device_of(s));
			else airplays.push_back(airplay_device_of(s));
		}
		for (const UpnpPlayer& p : players) {
			std::printf("  %s%s%s\n    --player %s\n    takes:", p.name.c_str(), p.model.empty() ? "" : "  (", p.model.empty() ? "" : (p.model + ")").c_str(), p.description.c_str());
			for (const std::string& kind : p.takes) std::printf(" %s", kind.c_str());
			std::printf("\n");
		}
		for (const CastDevice& c : casts)
			std::printf("  %s%s%s, Google Cast\n    --cast %s\n", c.name.c_str(), c.model.empty() ? "" : "  (", c.model.empty() ? "" : (c.model + ")").c_str(), c.where().c_str());
		for (const AirPlayDevice& d : airplays)
			std::printf("  %s%s%s, AirPlay\n    %s%s\n", d.name.c_str(), d.model.empty() ? "" : "  (", d.model.empty() ? "" : (d.model + ")").c_str(),
			            d.takes_plain() ? "--airplay " : "", d.takes_plain() ? d.where().c_str() : "takes AirPlay 2's encrypted streams only, which Arietta does not send");
		if (players.empty() && casts.empty() && airplays.empty())
			std::printf("  nobody answered. A player may still be there: a firewall on this computer commonly lets the question out and no answer in.\n"
			            "  Let the local network in at port %u (with ufw: sudo ufw allow from 192.168.1.0/24 to any port %u, with your network's numbers),\n"
			            "  or name the player by its address: --player 192.168.1.20\n", UpnpOutput::kPort, UpnpOutput::kPort);
		return 0;
	}
	if (!correction_files.empty()) {
		correction = std::make_shared<Correction>();
		std::string why;
		if (!read_correction(correction_files, *correction, &why)) {
			std::fprintf(stderr, "arietta-play: --convolve: %s\n", why.c_str());
			return 2;
		}
	}
	// What is done to the sound, as the options say: for the music, and for the self-test's pattern.
	const auto configure_player = [&](Player& player) {
		player.set_dsd_mode(dsd_mode);
		player.set_stream_mode(stream_mode);
		player.set_resample_mode(resample_mode);
		player.set_output_bits(output_bits);
		player.set_downmix_mode(downmix_mode);
		if (!mix_levels.usual()) player.set_downmix_levels(mix_levels);
		if (!deemphasis) player.set_deemphasis(false);
		if (crossfade.on()) player.set_crossfade(crossfade);
		if (!dsd_to_pcm.usual()) player.set_dsd_to_pcm(dsd_to_pcm);
		if (level_mode != LevelMode::Off) player.set_level(level_mode, level_target, level_dsd);
		if (equaliser) player.set_equaliser(equaliser);
		if (correction) player.set_correction(correction);
		if (crossfeed.on()) player.set_crossfeed(crossfeed);
		if (speed.on()) {
			player.set_speed(speed);                  // music and talk alike
			player.set_speed(speed, true);
		}
		if (to_dsd != 0 || dsd_stays) player.set_dsd_output(to_dsd, to_dsd_order);
		if (dsd_stays) player.set_dsd_stays(true);
		if (filter != ResampleFilter::Sharp) player.set_resample_filter(filter);
		if (upsampling) player.set_upsampling(true);
		if (!upsample_to.usual()) player.set_upsample_to(upsample_to);
		if (volume_db < 0.0) player.set_volume_db(volume_db);
	};
	if (want_self_test) {
		if (!player_at.empty()) {
			std::fprintf(stderr, "arietta-play: the self-test is for a sound device of this computer, not for a player on the network\n");
			return 2;
		}
		const Route route = route_chosen;
		SelfTestOptions how;
		how.level_db = self_test_level;
		how.rate = self_test_rate;
		how.bits = self_test_bits;
		how.capture = capture_device;
		how.output.lead_in = lead_in;
		const char* test_trust = std::getenv("ARIETTA_DOP_TRUST_VIRTUAL");
		how.output.trust_virtual = test_trust && *test_trust == '1';
		const char* test_clock = std::getenv("ARIETTA_ALSA_TRUST_CLOCK");
		how.output.trust_clock = test_clock && *test_clock == '1';
		std::printf("%s\n", self_test_warning(how.level_db).c_str());
#ifdef _WIN32
		DWORD console_mode = 0;   // _isatty() says yes to NUL too: only a console is asked
		const bool asking = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &console_mode) != 0;
#else
		const bool asking = isatty(STDIN_FILENO);
#endif
		if (asking) {
			std::printf("Press Enter to begin (Ctrl+C to leave it).\n");
			std::fflush(stdout);
			char line[16];
			if (!std::fgets(line, sizeof line, stdin)) return 1;
		}
		std::signal(SIGINT, [](int) { g_interrupted = true; });
		std::signal(SIGTERM, [](int) { g_interrupted = true; });
		const std::vector<SelfTestResult> results = self_test(route, device_chosen, how, configure_player, [](const std::string& line) {
			std::printf("%s\n", line.c_str());
			std::fflush(stdout);
		}, g_interrupted);
		const bool clean = !results.empty() && std::all_of(results.begin(), results.end(), [](const SelfTestResult& r) { return r.clean(); });
		return results.empty() ? 1 : clean ? 0 : 3;
	}
	if (want_check) {
		std::signal(SIGINT, [](int) { g_interrupted = true; });
		return check(paths);
	}
	std::vector<TrackRef> tracks;
	for (auto& p : paths) {
		auto t = expand_path(p, multichannel);
		if (t.empty()) std::fprintf(stderr, "skipping (no tracks found): %s\n", p.c_str());
		tracks.insert(tracks.end(), t.begin(), t.end());
	}
	// The library, if there is one: what is asked of it by name is put in the queue, and whatever
	// is played that it knows gets its plays counted.
	std::unique_ptr<Library> library;
	std::vector<int64_t> library_ids;                              // per track of the queue; 0: not in the library
	{
		const bool asked = !want_album.empty() || !want_artist.empty() || !want_find.empty() || !want_playlist.empty() || !want_where.empty();
		if (library_file.empty()) {
			// (The one the window shows. Where that cannot be told, none: plays would be counted in another.)
			try {
				library_file = library_in_use(false);
			} catch (const std::exception& e) {
				std::fprintf(stderr, "arietta-play: the library is left out: %s\n", e.what());
				if (asked) return 1;
			}
		}
		std::error_code ec;
		if (fs::exists(library_file, ec)) {
			try {
				library = std::make_unique<Library>(library_file);
				const int found = asked ? queue_from_library(*library, want_album, want_artist, want_find, want_playlist, want_where, multichannel, tracks) : 0;
				if (found != 0) return found;
				for (const TrackRef& t : tracks) library_ids.push_back(library->find_track(t));
			} catch (const std::exception& e) {
				std::fprintf(stderr, "arietta-play: %s\n", e.what());
				if (asked) return 1;
				library.reset();
				library_ids.clear();
			}
		} else if (asked) {
			std::fprintf(stderr, "arietta-play: there is no library yet (%s). Make one with: arietta-library add FOLDER\n", library_file.c_str());
			return 1;
		}
	}
	if (tracks.empty()) {
		std::fputs("nothing to play\n", stderr);
		return 2;
	}
	std::signal(SIGINT, [](int) { g_interrupted = true; });
	std::signal(SIGTERM, [](int) { g_interrupted = true; });
	if (want_probe) return probe(tracks);
	if (want_decode) return decode_only(tracks);

	// For tests against a silent virtual sink only: let DoP go to something that is not a sound device.
	const char* trust_text = std::getenv("ARIETTA_DOP_TRUST_VIRTUAL");
	const bool trust = trust_text && *trust_text == '1';
	// For tests in the private sound system only: the direct output through the sound server's
	// own ALSA device counts as a device with a clock (soft cuts, a receiver's signal kept).
	const char* clock_text = std::getenv("ARIETTA_ALSA_TRUST_CLOCK");
	const bool trust_clock = clock_text && *clock_text == '1';
	// What a player on the network is sent at the most and how it is given the tracks, where that was said.
	const auto at_most = [&](UpnpOutput::Options& to) {
		if ((player_rate != 0 && player_rate < 44100) || (player_bits != 0 && player_bits != 16 && player_bits != 24)) {
			std::fprintf(stderr, "arietta-play: --player-rate takes 44100 or more, --player-bits 16 or 24\n");
			return false;
		}
		if (player_rate != 0) {
			to.highest_rate = to.talk ? std::min(player_rate, to.highest_rate) : player_rate;
			to.most_from_dsd = player_rate;
		}
		if (player_bits != 0) to.most_bits = player_bits;
		if (player_tracks != "each" && player_tracks != "joined" && player_tracks != "one") {
			std::fprintf(stderr, "arietta-play: --player-tracks takes each, joined or one\n");
			return false;
		}
		to.tracks = player_tracks;
		return true;
	};
	std::unique_ptr<Output> output;
	if (!endpoint_at.empty()) {
		EndpointOutput::Options to;
		to.host = endpoint_at;
		if (const size_t colon = endpoint_at.rfind(':'); colon != std::string::npos) {
			const int port = std::atoi(endpoint_at.c_str() + colon + 1);
			if (port <= 0 || port > 65535) {
				std::fprintf(stderr, "arietta-play: --endpoint takes an address, with :PORT where the port is not %u\n", (unsigned)endpoint::kPort);
				return 2;
			}
			to.host = endpoint_at.substr(0, colon);
			to.port = (uint16_t)port;
		}
		to.keys_file = endpoint_keys_path();
		to.name = "arietta-play";
		to.figures = pair_figures;
		auto out = std::make_unique<EndpointOutput>(to);
		std::string why;
		if (!out->reach(&why)) {
			std::fprintf(stderr, "arietta-play: %s\n", why.c_str());
			return 1;
		}
		std::printf("playing to Arietta's endpoint \"%s\" at %s\n", out->endpoint_name().c_str(), endpoint_at.c_str());
		output = std::move(out);
	} else if (!airplay_at_where.empty()) {
		AirPlayOutput::Options to;
		std::string why;
		if (!airplay_at(airplay_at_where, to.device, &why)) {
			std::fprintf(stderr, "arietta-play: no AirPlay receiver at %s: %s\n", airplay_at_where.c_str(), why.c_str());
			return 1;
		}
		to.latency = (uint32_t)std::lround(airplay_delay * 44100);
		std::printf("playing to %s by AirPlay; it keeps its own volume, and plays %s s after it is sent\n", to.device.name.c_str(), plain_number(airplay_delay).c_str());
		output = std::make_unique<AirPlayOutput>(to);
	} else if (!cast_at_where.empty()) {
		CastDevice device;
		std::string why;
		if (!cast_at(cast_at_where, device, &why)) {
			std::fprintf(stderr, "arietta-play: no Google Cast device at %s: %s\n", cast_at_where.c_str(), why.c_str());
			return 1;
		}
		UpnpOutput::Options to = cast_output_options(device);
		if (!at_most(to)) return 2;
		if (device.address == "127.0.0.1") {
			to.only_here = true;
			to.port = 0;
		}
		std::printf("playing to %s by Google Cast; it keeps its own volume\n", to.player.name.c_str());
		output = std::make_unique<UpnpOutput>(to);
	} else if (!player_at.empty()) {
		UpnpOutput::Options to;
		std::string why;
		if (!upnp_at(player_at, to.player, &why)) {
			std::fprintf(stderr, "arietta-play: no player at %s: %s\n", player_at.c_str(), why.c_str());
			return 1;
		}
		if (player_as != "wav" && player_as != "l16") {
			std::fprintf(stderr, "arietta-play: --player-as takes wav or l16\n");
			return 2;
		}
		to.send_as = player_as;
		if (player_dsd != "auto" && player_dsd != "dsf" && player_dsd != "dff" && player_dsd != "off") {
			std::fprintf(stderr, "arietta-play: --player-dsd takes auto, dsf, dff or off\n");
			return 2;
		}
		to.dsd_as = player_dsd;
		if (!at_most(to)) return 2;
		std::printf("playing to %s over the network; it keeps its own volume\n", to.player.name.c_str());
		output = std::make_unique<UpnpOutput>(to);
	} else {
		OutputOptions how;
		how.allow_dop = allow_dop;
		how.card_volume_for_dsd = card_volume;
		how.dop_only = dop_only;
		how.trust_virtual = trust;
		how.lead_in = lead_in;
		how.trust_clock = trust_clock;
		std::string why;
		output = open_output(route_chosen, device_chosen, how, &why);
		if (!output) {
			std::fprintf(stderr, "arietta-play: %s\n", why.c_str());
			return 1;
		}
	}
	Player player(std::move(output));
	configure_player(player);
	std::atomic<double> shown_volume{0.0};
	std::atomic<bool> had_error{false};
	// What was last printed, so that a seek within a track does not print its header again.
	size_t shown_index = SIZE_MAX;
	std::string shown_path;
	// A change of the path is printed once it has stood for a moment: a volume key held down changes
	// it ten times a second, and one line at the end says all there is to say.
	std::string waiting_path;
	auto waiting_since = std::chrono::steady_clock::now();
	const auto print_waiting_path = [&](bool at_once) {
		if (waiting_path.empty()) return;
		if (!at_once && std::chrono::steady_clock::now() - waiting_since < std::chrono::milliseconds(700)) return;
		if (waiting_path != shown_path) {
			shown_path = waiting_path;
			std::printf("\r\033[K  output: %s\n", shown_path.c_str());
			std::fflush(stdout);
		}
		waiting_path.clear();
	};
	// A play counts once half of the track was heard, or four minutes of it; a track left before
	// that for another one counts as skipped.
	double heard = 0, heard_of = 0;
	// For the library's record of what was listened to: how long it played (the place moving on
	// as playing moves it, not by a jump), which is not the same as how far it got.
	double listened = 0, listened_until = 0;
	const auto count_heard = [&](bool moved_on) {
		if (!library || shown_index >= library_ids.size() || library_ids[shown_index] == 0) return;
		try {
			const bool counted = heard_of > 0 && heard >= std::min(heard_of / 2, 240.0);
			Library::Listen listen;
			listen.track = library_ids[shown_index];
			listen.seconds = listened;
			listen.counted = counted;
			library->add_listen(listen);
			if (counted) library->count_play(library_ids[shown_index]);
			else if (moved_on && heard_of > 0) library->count_skip(library_ids[shown_index]);
		} catch (const std::exception&) {
			// Counting is not worth stopping the music for.
		}
	};
	player.set_events({
		[&](const NowPlaying& np) {
			if (np.retitled) {
				// A station's next song.
				std::printf("\r\033[K  ♫ %s%s%s\n", np.info.artist.c_str(), np.info.artist.empty() ? "" : " - ", np.info.title.c_str());
				std::fflush(stdout);
				return;
			}
			if (np.index != shown_index) {
				count_heard(true);
				heard = heard_of = listened = listened_until = 0;
			}
			if (np.index == shown_index) {
				if (np.output_path != shown_path) std::printf("\r\033[K  output: %s\n", np.output_path.c_str());
			} else {
				// What the library knows about a track says more than the file alone does (names
				// read from folders, a disc's texts put right), so that is what is shown.
				std::string title = np.info.title, artist = np.info.artist, album = np.info.album;
				TrackRow known;
				if (library && np.index < library_ids.size() && library_ids[np.index] != 0 && library->track(library_ids[np.index], known)) {
					title = known.title;
					if (!known.artist.empty()) artist = known.artist;
					else if (!known.album_artist.empty()) artist = known.album_artist;
					if (!known.album.empty()) album = known.album;
				}
				std::printf("\r\033[K\n▶ %s  [%zu/%zu]\n", title.c_str(), np.index + 1, tracks.size());
				if (!artist.empty() || !album.empty()) std::printf("  %s%s%s\n", artist.c_str(), album.empty() ? "" : " · ", album.c_str());
				std::printf("  source: %s · %s\n  output: %s\n", np.codec.c_str(), np.source_format.describe().c_str(), np.output_path.c_str());
			}
			shown_index = np.index;
			shown_path = np.output_path;
			waiting_path.clear();
			std::fflush(stdout);
		},
		[&](double pos, double dur, bool paused) {
			heard = std::max(heard, pos);
			heard_of = dur;
			if (!paused && pos > listened_until && pos - listened_until < 2.0) listened += pos - listened_until;
			listened_until = pos;
			print_waiting_path(false);
			char volume[40] = "";
			const double db = shown_volume.load();
			if (db <= -100.0) std::snprintf(volume, sizeof volume, "   volume: silent");
			else if (db < 0.0) std::snprintf(volume, sizeof volume, "   volume %.0f dB", db);
			if (dur > 0) std::printf("\r\033[K  %s %s / %s%s", paused ? "⏸" : "♪", clock_str(pos).c_str(), clock_str(dur).c_str(), volume);
			else std::printf("\r\033[K  %s %s%s", paused ? "⏸" : "♪", clock_str(pos).c_str(), volume);   // a station: no length
			std::fflush(stdout);
		},
		[&](const std::string& err) {
			had_error = true;
			std::printf("\r\033[K\n✗ %s\n", err.c_str());
			std::fflush(stdout);
		},
		[&](const std::string& note) {
			std::printf("\r\033[K\nℹ %s\n", note.c_str());
			std::fflush(stdout);
		},
		[&](const std::string& path) {
			waiting_path = path;
			waiting_since = std::chrono::steady_clock::now();
		},
		[&](double db) { shown_volume = db; },
	});

	cli::keys_as_pressed();
	std::thread keys([&] {
		while (!g_interrupted) {
			char c[48] = {};
			const long n = cli::read_keys(c, sizeof c, 100);
			if (n < 0) continue;
			// End of input (started from a script or a launcher, stdin closed): there will be no keys.
			if (n == 0) break;
			// A key held down, or several typed quickly, arrive together: every one counts.
			for (long i = 0; i < n; ++i) {
				if (c[i] == 27 && i + 2 < n && c[i + 1] == '[') {
					if (c[i + 2] == 'C') player.seek_by(10);
					else if (c[i + 2] == 'D') player.seek_by(-10);
					else if (c[i + 2] == 'A') player.seek_by(60);
					else if (c[i + 2] == 'B') player.seek_by(-60);
					i += 2;
					continue;
				}
				switch (c[i]) {
				case ' ': player.toggle_pause(); break;
				case 'n': player.next(); break;
				case 'p': player.previous(); break;
				case '-': player.change_volume_db(-1); break;
				case '+':
				case '=': player.change_volume_db(+1); break;
				case 'q': g_interrupted = true; break;
				}
			}
		}
	});
	std::thread watcher([&] {
		while (!g_interrupted) std::this_thread::sleep_for(std::chrono::milliseconds(50));
		player.stop();
	});
	// The queue, each entry with what the library knows about its loudness (its own measurement
	// before the file's tags); the entries' numbers are their places, as the reports expect.
	std::vector<QueueEntry> entries;
	for (size_t i = 0; i < tracks.size(); ++i) {
		QueueEntry entry{tracks[i], i + 1};
		if (level_mode != LevelMode::Off && library && i < library_ids.size() && library_ids[i] != 0) {
			try {
				TrackRow known;
				if (library->track(library_ids[i], known)) entry.loudness = known.loudness;
			} catch (const std::exception&) {
				// Then by the file's own tags.
			}
		}
		entries.push_back(std::move(entry));
	}
	player.run(std::move(entries));
	count_heard(false);
	print_waiting_path(true);          // what the path was at the end, if that was not said yet
	g_interrupted = true;
	keys.join();
	watcher.join();
	cli::keys_as_typed();
	std::puts("");
	return had_error ? 1 : 0;
}
