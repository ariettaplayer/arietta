// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/source.h"
#include "engine/path_text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "engine/carried.h"
#include "engine/cd_drive.h"
#include "engine/cue.h"
#include "engine/m3u.h"
#include "engine/dsf_source.h"
#include "engine/dvd_image.h"
#include "engine/ffmpeg_source.h"
#include "engine/game_music.h"
#include "engine/radio.h"
#include "engine/server_track.h"
#include "engine/range_source.h"
#include "engine/sacd_source.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {
std::string lower_ext(const std::string& path) {
	std::string e = fs::path(path).extension().generic_string();
	std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return e;
}
bool starts_with_bytes(const std::string& path, const char* magic, size_t n) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return false;
	char buf[16] = {};
	size_t got = std::fread(buf, 1, n, f);
	std::fclose(f);
	return got == n && std::memcmp(buf, magic, n) == 0;
}
}  // namespace

thread_local std::function<bool()> opening_question;

OpeningWatch::OpeningWatch(std::function<bool()> given_up) { opening_question = std::move(given_up); }
OpeningWatch::~OpeningWatch() { opening_question = nullptr; }
bool opening_given_up() { return opening_question && opening_question(); }

std::string TrackRef::label() const {
	if (is_cd_path(path)) return "CD #" + std::to_string(subtrack + 1);
	if (is_stream_url(path)) return station_name_of(path);
	if (is_server_path(path)) return "a track on a server";
	std::string name = fs::path(path).filename().generic_string();
	if (subtrack >= 0) name += " #" + std::to_string(subtrack + 1);
	return name;
}

namespace {

std::unique_ptr<Source> open_file(const TrackRef& ref) {
	// A station on the network: decoded on a thread of its own, never looked into for a stream
	// carried in its samples (that would mean holding its first seconds back).
	if (is_stream_url(ref.path)) return open_station(ref.path);
	// A track on a server of the listener's own: as a file on a web server.
	if (is_server_path(ref.path)) return open_server_track(ref.path);
	// A track of a disc in a drive; a DTS CD's samples are a stream, like those of its rip.
	if (is_cd_path(ref.path)) {
		std::unique_ptr<Source> track = open_cd_track(ref);
		const bool emphasised = track->emphasised();
		std::unique_ptr<Source> found = uncarry(std::move(track));
		found->set_emphasised(emphasised && !found->coded_stream().carried);
		return found;
	}
	const std::string ext = lower_ext(ref.path);
	if (ext == ".dsf" || starts_with_bytes(ref.path, "DSD ", 4)) return std::make_unique<DsfSource>(ref.path);
	if (ext == ".dff" || starts_with_bytes(ref.path, "FRM8", 4)) return std::make_unique<SacdSource>(ref, SacdSource::Kind::Dsdiff);
	if (ext == ".iso") {
		const auto parts = dvd_parts(ref.path);
		if (parts.empty()) return std::make_unique<SacdSource>(ref, SacdSource::Kind::Iso);
		const size_t index = ref.subtrack < 0 ? 0 : (size_t)ref.subtrack;
		if (index >= parts.size()) throw SourceError("no such DVD track");
		return std::make_unique<FfmpegSource>(ref.path, nullptr, &parts[index]);
	}
	if (is_game_music(ref.path) && game_music_plays()) return open_game_music(ref);
	// Looked at for DTS or bursts in its samples (a DTS CD ripped to FLAC), which are no sound.
	std::unique_ptr<FfmpegSource> file = std::make_unique<FfmpegSource>(ref.path);
	if (file->coded_in_samples()) {
		// A WAV in which FFmpeg found such a stream itself: read from its samples, which can be
		// jumped in to the sample (FFmpeg reads such a file from its beginning to get anywhere).
		if (std::unique_ptr<Source> samples = wav_samples(ref.path, *file))
			if (std::unique_ptr<Source> found = uncarry(std::move(samples)); found->coded_stream().carried) return found;
	}
	std::unique_ptr<Source> found = uncarry(std::move(file));
	// A file that is one track of a ripped disc whose sheet says it was mastered with pre-emphasis
	// (an album in a file per track: the sheet names each file). A part of a file (a track of an
	// album in one file) is looked at by open_source, which reads the sheet anyway.
	const uint32_t rate = found->format().rate;
	if (ref.from <= 0 && ref.to <= 0 && found->format().kind == SampleKind::PCM && !found->coded_stream().carried && (rate == 44100 || rate == 48000 || rate == 32000)) {
		const auto is_it = [&](const CueSheet& sheet) {
			// (The first track in this file is the file's.)
			const auto t = std::find_if(sheet.tracks.begin(), sheet.tracks.end(), [&](const CueTrack& c) { return in_file(c, ref.path); });
			if (t == sheet.tracks.end()) return false;
			found->set_emphasised(t->preemphasis);
			return true;
		};
		CueSheet opened;
		if (ref.sheet.empty() || !read_cue(ref.sheet, opened) || !is_it(opened)) any_cue_about(ref.path, is_it);
	}
	return found;
}

}  // namespace

namespace {

// What a sheet says of a part of a file, and how surely it is about that part.
struct Said {
	enum Fit { Nothing, ItsNumber, ItsBeginning, AllOfIt } fit = Nothing;
	CueSheet album;
	CueTrack track;
};

// The sheet the part was opened by, else of the sheets in the folder of the file, inside it and in the folder above the
// one that cuts the file up as the part is cut. A sheet that only has a track of the part's number may be of another division (or the part's own, changed since).
Said track_said(const TrackRef& ref) {
	Said best;
	const auto same = [](double a, double b) { return std::abs(std::max(a, 0.0) - std::max(b, 0.0)) < 0.05; };
	const auto is_it = [&](const CueSheet& sheet) {
		int count = 0;
		for (const CueTrack& t : sheet.tracks) {
			if (!in_file(t, ref.path) || count++ != ref.subtrack) continue;
			const Said::Fit fit = !same(t.from, ref.from) ? Said::ItsNumber : !same(t.to, ref.to) ? Said::ItsBeginning : Said::AllOfIt;
			if (fit > best.fit) best = {fit, sheet, t};
			break;
		}
		return best.fit == Said::AllOfIt;
	};
	CueSheet opened, inside;
	if (!ref.sheet.empty() && read_cue(ref.sheet, opened) && is_it(opened)) return best;
	if (!any_cue_about(ref.path, is_it) && read_embedded_cue(ref.path, inside)) is_it(inside);
	return best;
}

}  // namespace

std::unique_ptr<Source> open_source(const TrackRef& ref) {
	if (ref.from <= 0 && ref.to <= 0) return open_file(ref);
	// A part of a file: a track of a cue sheet. What the sheet (beside the file, or inside it) says
	// about the track stands in for what the file says about itself, which is about the whole album.
	std::unique_ptr<Source> whole = open_file(ref);
	TrackInfo info = whole->info();
	// What the file says about its loudness is about all of it: for a part of it, that is the
	// album's loudness, and the part's own is not known.
	if (!info.loudness.has_album && info.loudness.has_track) {
		info.loudness.has_album = true;
		info.loudness.album_gain_db = info.loudness.track_gain_db;
		info.loudness.album_peak = info.loudness.track_peak;
	}
	info.loudness.has_track = false;
	bool emphasised = false;
	const Said said = track_said(ref);
	if (said.fit != Said::Nothing) {
		const CueSheet& sheet = said.album;
		const CueTrack* t = &said.track;
		// (The file's own title is about all of it: a part without one of its own is a track.)
		info.title = !t->title.empty() ? t->title : "Track " + std::to_string(t->number > 0 ? t->number : ref.subtrack + 1);
		if (!t->performer.empty()) info.artist = t->performer;
		else if (!sheet.performer.empty()) info.artist = sheet.performer;
		if (!sheet.title.empty()) info.album = sheet.title;
		if (!sheet.date.empty()) info.date = sheet.date;
		info.track_number = t->number > 0 ? (unsigned)t->number : (unsigned)ref.subtrack + 1;
		// (What changes the sound, only by a sheet that means this very part.)
		emphasised = said.fit >= Said::ItsBeginning && t->preemphasis && whole->format().kind == SampleKind::PCM && !whole->coded_stream().carried;
	}
	auto part = std::make_unique<RangeSource>(std::move(whole), ref.from, ref.to, &info);
	part->set_emphasised(emphasised);
	return part;
}

std::vector<TrackRef> expand_path(const std::string& given, bool prefer_multichannel) {
	if (is_stream_url(given) || is_server_path(given)) return {TrackRef{given}};
	const std::string path = kept_path(given);
	std::vector<TrackRef> out;
	if (lower_ext(path) == ".iso") {
		const auto first = prefer_multichannel ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		const auto second = prefer_multichannel ? TrackRef::Area::Stereo : TrackRef::Area::Multichannel;
		auto area = first;
		unsigned n = SacdSource::iso_track_count(path, area);
		if (n == 0) n = SacdSource::iso_track_count(path, area = second);
		if (n == 0) {
			n = (unsigned)dvd_parts(path).size();
			area = TrackRef::Area::Stereo;
		}
		for (unsigned i = 0; i < n; ++i) out.push_back({path, (int)i, area});
		return out;
	}
	if (lower_ext(path) == ".cue") return cue_tracks(path);
	// A game's songs in one file: a track each.
	if (is_game_music(path) && game_music_plays()) {
		size_t songs = 1;
		try {
			songs = game_songs(path).size();
		} catch (const SourceError&) {
		}
		if (songs > 1)
			for (size_t i = 0; i < songs; ++i) out.push_back({path, (int)i, TrackRef::Area::Stereo});
		else
			out.push_back({path, -1, TrackRef::Area::Stereo});
		return out;
	}
	if (is_playlist_file(path)) {
		// A playlist: its files in its order, a disc image or an album in one file as all of its
		// tracks unless the list says which. A playlist named in a playlist is not gone into.
		PlaylistFile list;
		if (read_playlist(path, list))
			for (const PlaylistFileEntry& e : list.entries) {
				if (e.ref.subtrack >= 0 || e.ref.from > 0 || e.ref.to > 0 || is_stream_url(e.ref.path)) {
					out.push_back(e.ref);
				} else if (!is_playlist_file(e.ref.path)) {
					for (TrackRef& t : expand_path(e.ref.path, prefer_multichannel || e.ref.area == TrackRef::Area::Multichannel)) out.push_back(std::move(t));
				}
			}
		return out;
	}
	// An album in one file with its cue sheet beside it: the tracks of the sheet that are in this file.
	if (const std::string cue = cue_beside(path); !cue.empty()) {
		CueSheet sheet;
		if (read_cue(cue, sheet))
			for (const CueTrack& t : sheet.tracks)
				if (in_file(t, path)) out.push_back({path, (int)out.size(), TrackRef::Area::Stereo, t.from, t.to});
		if (out.size() > 1) return out;
		out.clear();
	} else if (may_hold_parts(path)) {
		// ... or with the sheet inside it, or a file that names its parts otherwise (cue.h).
		out = embedded_cue_tracks(path);
		if (!out.empty()) return out;
	}
	out.push_back({path, -1, TrackRef::Area::Stereo});
	return out;
}

}  // namespace arietta
