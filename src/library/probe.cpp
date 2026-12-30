// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/probe.h"
#include "library/bluray.h"

#include "library/file_signature.h"

#include <cctype>

#include <algorithm>
#include <cstring>
#include <exception>
#include <filesystem>

#include "engine/m3u.h"
#include "engine/cue.h"
#include "library/cover.h"
#include "library/guess.h"
#include "engine/ffmpeg_source.h"
#include "engine/dither.h"
#include "engine/dvd_image.h"
#include "engine/game_music.h"
#include "engine/sacd_text.h"
#include "engine/source.h"

namespace arietta {

namespace {

std::string lower_ending(std::string_view name) {
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos) return {};
	std::string e(name.substr(dot));
	for (char& c : e)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return e;
}

// A disc image: every track of every area, with the disc's own texts.
FileRecord probe_disc(const std::string& path) {
	FileRecord record;
	SacdDiscText disc;
	std::string error;
	if (!read_sacd_text(path, disc, &error)) {
		const auto parts = dvd_parts(path);
		if (parts.empty()) record.problem = "not an SACD image or a supported DVD title set";
		// A DVD rip often has a short file name inside an Artist - Album folder.
		// Use a clearly named parent in preference to the abbreviation.
		const auto file = std::filesystem::path(path);
		std::string folder = file.parent_path().filename().generic_string();
		const auto split = folder.find('_');
		if (split != std::string::npos && split == folder.rfind('_') && folder.find(" - ") == std::string::npos)
			folder.replace(split, 1, " - ");
		const auto names = guess_from_path(folder + "/01 - Track", false);
		const bool use_folder = file.stem().generic_string().size() <= 4 && !names.album_artist.empty() && !names.album.empty();
		for (size_t i = 0; i < parts.size(); ++i) {
			FfmpegSource track(path, nullptr, &parts[i]);
			TrackRecord t;
			t.subtrack = (int)i;
			t.tags.track = (int)i + 1;
			t.tags.track_total = (int)parts.size();
			if (use_folder) {
				t.tags.album = names.album;
				t.tags.artists = t.tags.album_artists = {names.album_artist};
				t.tags.date = names.date;
			}
			t.audio.format = track.codec();
			t.audio.lossless = t.audio.format == "MLP" || t.audio.format.starts_with("PCM_");
			t.audio.seconds = track.duration();
			t.audio.channels = (int)track.format().channels;
			t.audio.rate = (int)track.format().rate;
			t.audio.bits = (int)track.format().bits;
			record.tracks.push_back(std::move(t));
		}
		return record;
	}
	const bool has_stereo = disc.find(TrackRef::Area::Stereo) != nullptr;
	for (const SacdAreaText& area : disc.areas) {
		const bool multichannel = area.area == TrackRef::Area::Multichannel;
		for (size_t i = 0; i < area.tracks.size(); ++i) {
			const SacdTrackText& text = area.tracks[i];
			TrackRecord t;
			t.subtrack = (int)i;
			t.area = multichannel ? 1 : 0;
			t.alternate = multichannel && has_stereo;
			t.tags.title = text.title;
			const std::string artist = !text.performer.empty() ? text.performer : disc.artist();
			if (!artist.empty()) t.tags.artists.push_back(artist);
			t.tags.album = disc.title();
			if (!disc.artist().empty()) t.tags.album_artists.push_back(disc.artist());
			if (!text.composer.empty()) t.tags.composers = writers_apart({text.composer});
			if (!text.songwriter.empty()) t.tags.lyricists.push_back(text.songwriter);
			const std::string& genre = !text.genre.empty() ? text.genre : disc.genre;
			if (!genre.empty()) t.tags.genres.push_back(genre);
			t.tags.date = disc.date;
			t.tags.track = (int)i + 1;
			t.tags.track_total = (int)area.tracks.size();
			t.tags.disc = (int)disc.disc_number;
			t.tags.disc_total = (int)disc.disc_total;
			if (!disc.album.empty() && !disc.disc_title.empty() && disc.disc_title != disc.album) t.tags.disc_subtitle = disc.disc_title;
			t.tags.label = !disc.album_publisher.empty() ? disc.album_publisher : disc.disc_publisher;
			t.tags.catalog_number = !disc.disc_catalog_number.empty() ? disc.disc_catalog_number : disc.album_catalog_number;
			t.tags.comment = text.message;
			t.isrc = text.isrc;
			t.audio.format = "SACD";
			t.audio.seconds = text.seconds;
			t.audio.rate = 2822400;
			t.audio.bits = 1;
			t.audio.channels = (int)area.channels;
			t.audio.lossless = true;
			record.tracks.push_back(std::move(t));
		}
	}
	if (record.tracks.empty()) record.problem = "an SACD image without tracks";
	return record;
}

// Game music: a track per song, named as the file names them (a song without a name is called
// by its number in the library, as a track of a disc is).
FileRecord probe_game_music(const std::string& path) {
	FileRecord record;
	try {
		const std::vector<GameSong> songs = game_songs_here(path);   // (this runs in a helper already)
		for (size_t i = 0; i < songs.size(); ++i) {
			const GameSong& s = songs[i];
			TrackRecord t;
			t.subtrack = songs.size() > 1 ? (int)i : -1;
			t.tags.title = s.title;
			if (!s.author.empty()) t.tags.artists.push_back(s.author);
			t.tags.album = s.game;
			t.tags.comment = s.comment;
			t.tags.date = s.date;
			if (songs.size() > 1) {
				t.tags.track = (int)i + 1;
				t.tags.track_total = (int)songs.size();
			}
			t.audio.format = s.kind;
			t.audio.seconds = s.seconds;
			t.audio.rate = (int)s.rate;
			t.audio.channels = 2;
			t.audio.bits = 16;
			t.audio.lossless = false;   // made by the emulator, not kept
			record.tracks.push_back(std::move(t));
		}
	} catch (const std::exception& e) {
		record.tracks.clear();
		record.problem = e.what();
	}
	return record;
}

// A kind of file the tag reader does not know: what the decoder says about it.
// The parts of a file that a sheet names (beside it, inside it, FLAC's own block or the file's
// chapters: cue.h), one track each, with what the file says of all of it beneath what the sheet
// says of the part. False, and nothing taken, if it names fewer than two parts of this file.
bool take_parts(const std::string& path, const TrackRecord& t, const CueSheet& sheet, FileRecord& record) {
	std::vector<const CueTrack*> mine;
	for (const CueTrack& c : sheet.tracks)
		if (in_file(c, path)) mine.push_back(&c);
	if (mine.size() > 1) {
		for (size_t i = 0; i < mine.size(); ++i) {
			const CueTrack& c = *mine[i];
			TrackRecord part = t;                  // what the file says holds for all of it; the sheet says more
			part.subtrack = (int)i;
			part.from = c.from;
			part.to = c.to;
			part.audio.seconds = std::max(0.0, (c.to > c.from ? c.to : t.audio.seconds) - c.from);
			part.tags.title = c.title;
			part.tags.title_sort.clear();
			part.tags.artist.clear();
			if (!c.performer.empty()) part.tags.artists = {c.performer};
			else if (!sheet.performer.empty()) part.tags.artists = {sheet.performer};
			if (!sheet.title.empty()) part.tags.album = sheet.title;
			if (!sheet.performer.empty()) {
				part.tags.album_artists = {sheet.performer};
				part.tags.album_artist.clear();
			}
			if (!sheet.date.empty()) part.tags.date = sheet.date;
			if (!sheet.genre.empty()) part.tags.genres = {sheet.genre};
			if (part.tags.disc == 0) part.tags.disc = sheet.disc;
			if (part.tags.disc_total == 0) part.tags.disc_total = sheet.discs;
			part.tags.track = c.number > 0 ? c.number : (int)i + 1;
			part.tags.track_total = (int)mine.size();
			part.tags.lyrics.clear();
			// The recording's codes in the file's tags are about all of it, not this part.
			part.isrc = c.isrc;
			part.tags.mb_recording_id.clear();
			part.tags.mb_track_id.clear();
			record.tracks.push_back(std::move(part));
		}
		return true;
	}
	return false;
}

FileRecord probe_with_decoder(const std::string& path, const std::string& tag_error) {
	FileRecord record;
	try {
		const std::unique_ptr<Source> source = open_source({path});
		TrackRecord t;
		const TrackInfo& info = source->info();
		// (The decoder calls a file without a title by its name; here the name is read with more
		// care later, track number and all, if no title is given.)
		if (info.title != std::filesystem::path(path).stem().generic_string()) t.tags.title = info.title;
		if (!info.artist.empty()) t.tags.artists.push_back(info.artist);
		t.tags.album = info.album;
		t.tags.date = info.date;
		if (!info.genre.empty()) t.tags.genres.push_back(info.genre);
		t.tags.track = (int)info.track_number;
		const AudioFormat& f = source->format();
		// Plain samples are named after what they lie in; what is packed, after how.
		const std::string codec = source->codec();
		const std::string ending = lower_ending(path);
		const bool plain = codec.rfind("PCM_", 0) == 0;
		t.audio.format = !plain ? codec : ending == ".w64" ? "Wave64" : ending == ".caf" ? "CAF" : ending == ".aif" || ending == ".aiff" ? "AIFF" : ending == ".wav" ? "WAV" : "PCM";
		static const char* const kept_whole[] = {"ALAC", "FLAC", "APE", "TTA", "TAK", "SHORTEN", "MLP", "TRUEHD", "WAVPACK"};
		t.audio.lossless = plain && f.pcm != PcmFormat::F32 ? true : std::any_of(std::begin(kept_whole), std::end(kept_whole), [&](const char* name) { return codec == name; });
		t.audio.seconds = source->duration();
		t.audio.rate = (int)f.rate;
		t.audio.channels = (int)f.channels;
		t.audio.bits = f.kind == SampleKind::DSD ? 1 : (int)f.bits;
		if (ending == ".m2ts") {
			const auto file = std::filesystem::path(path);
			const auto dir = file.parent_path();
			const auto clips = bluray_tracks(dir);
			if (const auto clip = clips.find(file.filename().generic_string()); clip != clips.end()) {
				const auto& entry = clip->second;
				const auto album = dir.parent_path().parent_path().filename().generic_string();
				const auto names = guess_from_path(album + "/track.m2ts", false);
				t.tags.album = (names.album.empty() ? album : names.album) + " [Blu-ray " + entry.playlist + "]";
				if (!names.album_artist.empty()) t.tags.album_artists = {names.album_artist};
				if (t.tags.artists.empty() && !names.artist.empty()) t.tags.artists = {names.artist};
				if (t.tags.date.empty()) t.tags.date = names.date;
				t.tags.track = entry.number;
				t.tags.track_total = entry.total;
				if (t.tags.title.empty()) t.tags.title = "Track " + std::to_string(entry.number);
			}
		}
		// An album in one file that the tag reader does not know (TAK, Matroska with an older
		// TagLib) is its parts all the same, as where the file is handed over (expand_path).
		if (!is_video_file(path) && !is_tracker_module(path)) {
			CueSheet sheet;
			const std::string cue = cue_beside(path);
			if (((!cue.empty() && read_cue(cue, sheet)) || (cue.empty() && read_embedded_cue(path, sheet))) && take_parts(path, t, sheet, record)) return record;
		}
		record.tracks.push_back(std::move(t));
	} catch (const std::exception& e) {
		record.problem = tag_error.empty() ? e.what() : tag_error + "; " + e.what();
	}
	return record;
}

// --- Records as bytes ----------------------------------------------------------------------------

constexpr char kMagic[4] = {'A', 'R', 'r', '3'};

struct Writer {
	std::string out;
	void number(int64_t v) {
		for (int i = 0; i < 8; ++i) out.push_back((char)((uint64_t)v >> (8 * i)));
	}
	void real(double v) {
		uint64_t bits;
		std::memcpy(&bits, &v, 8);
		number((int64_t)bits);
	}
	void text(const std::string& s) {
		number((int64_t)s.size());
		out += s;
	}
	void list(const std::vector<std::string>& v) {
		number((int64_t)v.size());
		for (const std::string& s : v) text(s);
	}
	void pairs(const std::vector<std::pair<std::string, std::string>>& v) {
		number((int64_t)v.size());
		for (const auto& [a, b] : v) {
			text(a);
			text(b);
		}
	}
};

struct Reader {
	std::string_view in;
	size_t at = 0;
	bool ok = true;
	int64_t number() {
		if (!ok || in.size() - at < 8) {
			ok = false;
			return 0;
		}
		uint64_t v = 0;
		for (int i = 0; i < 8; ++i) v |= (uint64_t)(unsigned char)in[at + i] << (8 * i);
		at += 8;
		return (int64_t)v;
	}
	double real() {
		const auto bits = (uint64_t)number();
		double v;
		std::memcpy(&v, &bits, 8);
		return v;
	}
	std::string text() {
		const int64_t n = number();
		if (!ok || n < 0 || (uint64_t)n > in.size() - at) {
			ok = false;
			return {};
		}
		std::string s(in.substr(at, (size_t)n));
		at += (size_t)n;
		return s;
	}
	// How many entries follow; never more than could fit into what is left.
	size_t count() {
		const int64_t n = number();
		if (!ok || n < 0 || (uint64_t)n > (in.size() - at) / 8) {
			ok = false;
			return 0;
		}
		return (size_t)n;
	}
	std::vector<std::string> list() {
		std::vector<std::string> v;
		for (size_t n = count(); n > 0 && ok; --n) v.push_back(text());
		return v;
	}
	std::vector<std::pair<std::string, std::string>> pairs() {
		std::vector<std::pair<std::string, std::string>> v;
		for (size_t n = count(); n > 0 && ok; --n) {
			std::string a = text(), b = text();
			v.emplace_back(std::move(a), std::move(b));
		}
		return v;
	}
};

}  // namespace

bool is_audio_file(std::string_view name) {
	static const char* const endings[] = {".dsf", ".dff", ".iso", ".flac", ".wav", ".aif", ".aiff", ".alac", ".m4a", ".m4b", ".mp3", ".mp2", ".ogg", ".oga",
	                                      ".opus", ".ape", ".wv", ".wma", ".aac", ".mka", ".tta", ".mpc", ".ac3", ".dts", ".caf", ".w64", ".shn", ".spx"};
	const std::string e = lower_ending(name);
	if (std::any_of(std::begin(endings), std::end(endings), [&](const char* x) { return e == x; })) return true;
	// A tracker's module only where FFmpeg can play it: elsewhere it would be listed and not play.
	return (is_tracker_module(name) && tracker_modules_play()) || (is_game_music(name) && game_music_plays());
}

bool is_video_file(std::string_view name) {
	static const char* const endings[] = {".mkv", ".mk3d", ".webm", ".mp4", ".m4v", ".mov", ".m2ts", ".mts", ".ts", ".vob", ".avi", ".wmv"};
	const std::string e = lower_ending(name);
	return std::any_of(std::begin(endings), std::end(endings), [&](const char* x) { return e == x; });
}

bool is_cue_file(std::string_view name) { return lower_ending(name) == ".cue"; }

bool watched_name(std::string_view name) {
	const std::string ending = lower_ending(name);
	return is_audio_file(name) || is_image_file(name) || is_cue_file(name) || is_playlist_file(name) || ending == ".m2ts" || ending == ".mpls";
}

bool is_image_file(std::string_view name) {
	const std::string e = lower_ending(name);
	return e == ".jpg" || e == ".jpeg" || e == ".png" || e == ".webp" || e == ".gif" || e == ".bmp";
}

namespace {

FileRecord probe_contents(const std::string& path) {
	try {
		if (lower_ending(path) == ".iso") return probe_disc(path);
		if (is_game_music(path) && game_music_plays()) return probe_game_music(path);
		// The sound of a film: described by the decoder, which plays the track it describes (the
		// tag reader would describe the first sound track, which need not be that one).
		// The decoder chooses a film's sound track; a tracker's module has its length and names
		// from the reader that renders it (the tag reader knows its title and no length).
		if (is_video_file(path) || is_tracker_module(path)) return probe_with_decoder(path, {});
		FileRecord record;
		TrackRecord t;
		std::string error;
		if (!read_tags(path, t.tags, &t.audio, nullptr, &error, &record.has_picture)) return probe_with_decoder(path, error);
		if (t.audio.rate == 0) {
			// It has tags, or could have, and no sound that the tag reader knows of: a few bytes under a name, while another program writes the rest,
			// are no song. The decoder says.
			const FileRecord heard = probe_with_decoder(path, {});
			if (!heard.problem.empty()) return heard;
			if (heard.tracks.size() == 1) {
				const FileAudio& is = heard.tracks[0].audio;
				t.audio.rate = is.rate, t.audio.channels = is.channels, t.audio.bits = is.bits;
				if (t.audio.seconds <= 0) t.audio.seconds = is.seconds;
			}
		}
		t.isrc = t.tags.isrc;
		// A cue sheet kept inside the file is no tag to show or to search by: it is taken out of
		// the tags, and used if no sheet lies beside the file.
		std::string inside;
		for (auto tag = t.tags.other.begin(); tag != t.tags.other.end();) {
			std::string name = tag->first;
			for (char& c : name) c = (char)std::toupper((unsigned char)c);
			if (name != "CUESHEET") {
				++tag;
				continue;
			}
			if (inside.empty()) inside = std::move(tag->second);
			tag = t.tags.other.erase(tag);
		}
		// An album in one file with a cue sheet: one track per track of the sheet.
		CueSheet sheet;
		const std::string cue = cue_beside(path);
		const size_t slash = path.rfind('/');
		// Else what the file says of its parts otherwise (cue.h): FLAC's own block, chapters (only
		// a file that may be long enough for them is opened again for those).
		if ((!cue.empty() && read_cue(cue, sheet)) || (!inside.empty() && parse_cue(inside, slash == std::string::npos ? "." : path.substr(0, slash), sheet, path)) ||
		    (cue.empty() && inside.empty() && (read_flac_cue_block(path, sheet) || (t.audio.seconds >= kChaptersFrom * 0.9 && read_chapters(path, sheet))))) {
			if (take_parts(path, t, sheet, record)) return record;
		}
		record.tracks.push_back(std::move(t));
		return record;
	} catch (const std::exception& e) {
		FileRecord record;
		record.problem = e.what();
		return record;
	}
}

}  // namespace

FileRecord probe_file(const std::string& path) {
	FileRecord record = probe_contents(path);
	if (record.problem.empty()) record.signature = file_signature(path);
	return record;
}

std::string pack(const FileRecord& record) {
	Writer w;
	w.out.append(kMagic, 4);
	w.number(record.size);
	w.number(record.mtime);
	w.text(record.problem);
	w.number(record.has_picture);
	w.text(record.signature);
	w.number((int64_t)record.tracks.size());
	for (const TrackRecord& r : record.tracks) {
		const Tags& t = r.tags;
		w.number(r.subtrack);
		w.number(r.area);
		w.number(r.alternate);
		w.real(r.from);
		w.real(r.to);
		w.text(r.isrc);
		for (const std::string* s : {&t.title, &t.title_sort, &t.subtitle, &t.artist, &t.artist_sort, &t.album, &t.album_sort, &t.album_artist, &t.album_artist_sort,
		                             &t.work, &t.movement, &t.date, &t.original_date, &t.disc_subtitle, &t.label, &t.catalog_number, &t.comment, &t.lyrics,
		                             &t.mb_recording_id, &t.mb_track_id, &t.mb_album_id, &t.mb_release_group_id})
			w.text(*s);
		for (const std::vector<std::string>* v : {&t.artists, &t.album_artists, &t.composers, &t.genres, &t.conductors, &t.lyricists}) w.list(*v);
		w.pairs(t.performers);
		w.pairs(t.other);
		for (const int v : {t.movement_number, t.movement_total, t.track, t.track_total, t.disc, t.disc_total, (int)t.compilation, (int)t.track_gain.known, (int)t.album_gain.known,
		                    t.rating})
			w.number(v);
		for (const double v : {t.track_gain.db, t.track_gain.peak, t.album_gain.db, t.album_gain.peak, r.audio.seconds}) w.real(v);
		w.text(r.audio.format);
		for (const int v : {r.audio.rate, r.audio.channels, r.audio.bits, r.audio.kbps, (int)r.audio.lossless}) w.number(v);
	}
	return std::move(w.out);
}

bool unpack(std::string_view bytes, FileRecord& record) {
	record = FileRecord{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kMagic, 4) != 0) return false;
	Reader r{bytes.substr(4)};
	record.size = r.number();
	record.mtime = r.number();
	record.problem = r.text();
	record.has_picture = r.number() != 0;
	record.signature = r.text();
	for (size_t n = r.count(); n > 0 && r.ok; --n) {
		TrackRecord tr;
		Tags& t = tr.tags;
		tr.subtrack = (int)r.number();
		tr.area = (int)r.number();
		tr.alternate = r.number() != 0;
		tr.from = r.real();
		tr.to = r.real();
		tr.isrc = r.text();
		for (std::string* s : {&t.title, &t.title_sort, &t.subtitle, &t.artist, &t.artist_sort, &t.album, &t.album_sort, &t.album_artist, &t.album_artist_sort,
		                       &t.work, &t.movement, &t.date, &t.original_date, &t.disc_subtitle, &t.label, &t.catalog_number, &t.comment, &t.lyrics,
		                       &t.mb_recording_id, &t.mb_track_id, &t.mb_album_id, &t.mb_release_group_id})
			*s = r.text();
		for (std::vector<std::string>* v : {&t.artists, &t.album_artists, &t.composers, &t.genres, &t.conductors, &t.lyricists}) *v = r.list();
		t.performers = r.pairs();
		t.other = r.pairs();
		t.movement_number = (int)r.number();
		t.movement_total = (int)r.number();
		t.track = (int)r.number();
		t.track_total = (int)r.number();
		t.disc = (int)r.number();
		t.disc_total = (int)r.number();
		t.compilation = r.number() != 0;
		t.track_gain.known = r.number() != 0;
		t.album_gain.known = r.number() != 0;
		t.rating = std::clamp((int)r.number(), 0, 10);
		t.track_gain.db = r.real();
		t.track_gain.peak = r.real();
		t.album_gain.db = r.real();
		t.album_gain.peak = r.real();
		tr.audio.seconds = r.real();
		tr.audio.format = r.text();
		tr.audio.rate = (int)r.number();
		tr.audio.channels = (int)r.number();
		tr.audio.bits = (int)r.number();
		tr.audio.kbps = (int)r.number();
		tr.audio.lossless = r.number() != 0;
		record.tracks.push_back(std::move(tr));
	}
	if (!r.ok || r.at != r.in.size()) {
		record = FileRecord{};
		return false;
	}
	return true;
}

// --- Loudness ------------------------------------------------------------------------------------

namespace {

constexpr char kLoudnessQuestion[2] = {'\x01', 'L'};
constexpr char kLoudnessMagic[4] = {'A', 'R', 'l', '1'};

}  // namespace

std::string loudness_question(const TrackRef& ref) {
	Writer w;
	w.out.append(kLoudnessQuestion, 2);
	w.text(ref.path);
	w.number(ref.subtrack);
	w.number(ref.area == TrackRef::Area::Multichannel ? 1 : 0);
	w.real(ref.from);
	w.real(ref.to);
	return std::move(w.out);
}

std::string pack(const LoudnessResult& r) {
	Writer w;
	w.out.append(kLoudnessMagic, 4);
	w.number(r.ok);
	w.text(r.problem);
	for (const double v : {r.lufs, r.sample_peak, r.true_peak, r.seconds}) w.real(v);
	w.number((int64_t)r.blocks.size());
	if (!r.blocks.empty()) w.out.append((const char*)r.blocks.data(), r.blocks.size() * sizeof(float));
	return std::move(w.out);
}

bool unpack(std::string_view bytes, LoudnessResult& r) {
	r = LoudnessResult{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kLoudnessMagic, 4) != 0) return false;
	Reader in{bytes.substr(4)};
	r.ok = in.number() != 0;
	r.problem = in.text();
	r.lufs = in.real();
	r.sample_peak = in.real();
	r.true_peak = in.real();
	r.seconds = in.real();
	const int64_t blocks = in.number();
	// The rest is the blocks, exactly. (Compared by division: a count near 2^62 times four came
	// round to the right length, found by fuzzing, and then asked for that many blocks.)
	const size_t rest = in.in.size() - in.at;
	if (!in.ok || blocks < 0 || rest % sizeof(float) != 0 || (uint64_t)blocks != rest / sizeof(float)) return false;
	r.blocks.resize((size_t)blocks);
	if (blocks > 0) std::memcpy(r.blocks.data(), in.in.data() + in.at, (size_t)blocks * sizeof(float));
	return true;
}

// --- The picture inside a file -------------------------------------------------------------------

namespace {

constexpr char kPictureQuestion[2] = {'\x05', 'P'};
constexpr char kPictureMagic[4] = {'A', 'R', 'p', '1'};

}  // namespace

std::string picture_question(const std::string& path) { return std::string(kPictureQuestion, 2) + path; }

std::string pack(const Picture& picture) {
	Writer w;
	w.out.append(kPictureMagic, 4);
	w.text(picture.mime);
	w.text(picture.kind);
	w.text(picture.description);
	w.text(std::string(picture.data.begin(), picture.data.end()));
	return w.out;
}

bool unpack(std::string_view bytes, Picture& picture) {
	picture = Picture{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kPictureMagic, 4) != 0) return false;
	Reader in{bytes.substr(4)};
	picture.mime = in.text();
	picture.kind = in.text();
	picture.description = in.text();
	const std::string data = in.text();
	if (!in.ok || in.at != in.in.size()) {
		picture = Picture{};
		return false;
	}
	picture.data.assign(data.begin(), data.end());
	return true;
}

// --- Lyrics --------------------------------------------------------------------------------------

namespace {

constexpr char kLyricsQuestion[2] = {'\x02', 'Y'};
constexpr char kLyricsMagic[4] = {'A', 'R', 'y', '2'};

}  // namespace

std::string lyrics_question(const std::string& path) { return std::string(kLyricsQuestion, 2) + path; }

std::string pack(const Lyrics& lyrics) {
	Writer w;
	w.out.append(kLyricsMagic, 4);
	w.number(lyrics.timed);
	w.number(lyrics.word_times);
	w.text(lyrics.from);
	w.number((int64_t)lyrics.lines.size());
	for (const LyricLine& line : lyrics.lines) {
		w.real(line.at);
		w.text(line.text);
		w.number(line.own_times);
		w.number((int64_t)line.pieces.size());
		for (const LyricPiece& p : line.pieces) {
			w.text(p.text);
			w.real(p.from);
			w.real(p.to);
		}
	}
	return std::move(w.out);
}

bool unpack(std::string_view bytes, Lyrics& lyrics) {
	lyrics = Lyrics{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kLyricsMagic, 4) != 0) return false;
	Reader in{bytes.substr(4)};
	lyrics.timed = in.number() != 0;
	lyrics.word_times = in.number() != 0;
	lyrics.from = in.text();
	for (size_t n = in.count(); n > 0 && in.ok; --n) {
		LyricLine line;
		line.at = in.real();
		line.text = in.text();
		line.own_times = in.number() != 0;
		for (size_t k = in.count(); k > 0 && in.ok; --k) {
			LyricPiece p;
			p.text = in.text();
			p.from = in.real();
			p.to = in.real();
			line.pieces.push_back(std::move(p));
		}
		lyrics.lines.push_back(std::move(line));
	}
	if (!in.ok || in.at != in.in.size()) {
		lyrics = Lyrics{};
		return false;
	}
	return true;
}

// --- Names into files ----------------------------------------------------------------------------

namespace {

constexpr char kNamesQuestion[2] = {'\x03', 'W'};
constexpr char kNamesMagic[4] = {'A', 'R', 'w', '2'};

}  // namespace

std::string names_question(const std::string& path, const std::vector<NameChange>& changes, const std::string& copy) {
	Writer w;
	w.out.append(kNamesQuestion, 2);
	w.text(path);
	w.text(copy);
	w.number((int64_t)changes.size());
	for (const NameChange& c : changes) {
		w.text(c.field);
		w.text(c.value);
	}
	return std::move(w.out);
}

std::string pack(const NamesWrite& p) {
	Writer w;
	w.out.append(kNamesMagic, 4);
	w.number(p.ok);
	w.number(p.same);
	w.text(p.problem);
	w.text(p.file);
	w.text(p.copy);
	for (const FileMark* m : {&p.seen, &p.made}) {
		w.number((int64_t)m->id);
		w.number((int64_t)m->size);
		w.number(m->written);
		w.number(m->changed);
		w.number((int64_t)m->names);
	}
	w.list(p.written);
	w.number(p.rating);
	return std::move(w.out);
}

bool unpack(std::string_view bytes, NamesWrite& p) {
	p = NamesWrite{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kNamesMagic, 4) != 0) return false;
	Reader in{bytes.substr(4)};
	p.ok = in.number() != 0;
	p.same = in.number() != 0;
	p.problem = in.text();
	p.file = in.text();
	p.copy = in.text();
	for (FileMark* m : {&p.seen, &p.made}) {
		m->id = (uint64_t)in.number();
		m->size = (uint64_t)in.number();
		m->written = in.number();
		m->changed = in.number();
		m->names = (uint64_t)in.number();
	}
	p.written = in.list();
	p.rating = (int)std::clamp<int64_t>(in.number(), -1, 10);
	if (!in.ok || in.at != in.in.size()) {
		p = NamesWrite{};
		return false;
	}
	return true;
}

constexpr char kConvertQuestion[2] = {'\x04', 'C'};
constexpr char kConvertEvenly = 'E';          // in the place of the 'C': with dither whose hiss is even
constexpr char kConvertUnder[2] = {'\x04', 'W'};     // the same with a working file's name in front
constexpr char kConvertMagic[4] = {'A', 'R', 'c', '2'};

static void put_ref(Writer& w, const TrackRef& ref) {
	w.text(ref.path);
	w.number(ref.subtrack);
	w.number(ref.area == TrackRef::Area::Multichannel ? 1 : 0);
	w.real(ref.from);
	w.real(ref.to);
}

static TrackRef take_ref(Reader& in) {
	TrackRef ref;
	ref.path = in.text();
	ref.subtrack = (int)in.number();
	ref.area = in.number() == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
	ref.from = in.real();
	ref.to = in.real();
	return ref;
}

std::string convert_question(const ConvertTrack& job, const ConvertOptions& options) {
	Writer w;
	w.out.append(kConvertQuestion, 2);
	put_ref(w, job.ref);
	w.text(job.out);
	w.number((int64_t)job.names.size());
	for (const NameChange& n : job.names) {
		w.text(n.field);
		w.text(n.value);
	}
	w.text(job.picture);
	w.number(job.picture_inside);
	w.number((int64_t)options.as);
	w.number(options.kbps);
	w.number(options.highest_rate);
	w.number(options.bits);
	w.number(options.stereo);
	// (Only where there are any: the records of folders keep a sum of this question without them.)
	if (!job.before.empty() || !job.after.path.empty()) {
		w.number((int64_t)job.before.size());
		for (const TrackRef& ref : job.before) put_ref(w, ref);
		put_ref(w, job.after);
	}
	return std::move(w.out);
}

std::string convert_question_now(const ConvertTrack& job, const ConvertOptions& options) {
	std::string question = convert_question(job, options);
	question[1] = noise_shaping() ? kConvertQuestion[1] : kConvertEvenly;
	if (job.work.empty()) return question;
	Writer w;
	w.out.append(kConvertUnder, 2);
	w.text(job.work);
	return w.out + question;
}

std::string pack(const ConvertResult& r) {
	Writer w;
	w.out.append(kConvertMagic, 4);
	w.number(r.ok);
	w.text(r.problem);
	w.text(r.made);
	w.real(r.seconds);
	w.text(r.sum);
	w.list(r.notes);
	return std::move(w.out);
}

bool unpack(std::string_view bytes, ConvertResult& r) {
	r = ConvertResult{};
	if (bytes.size() < 4 || std::memcmp(bytes.data(), kConvertMagic, 4) != 0) return false;
	Reader in{bytes.substr(4)};
	r.ok = in.number() != 0;
	r.problem = in.text();
	r.made = in.text();
	r.seconds = in.real();
	r.sum = in.text();
	r.notes = in.list();
	return in.ok && in.at == in.in.size();
}

std::string answer_question(const std::string& asked) {
	std::string work, question = asked;
	if (question.size() >= 2 && std::memcmp(question.data(), kConvertUnder, 2) == 0) {
		Reader in{std::string_view(asked).substr(2)};
		work = in.text();
		question = in.ok && !work.empty() ? asked.substr(2 + in.at) : std::string(kConvertQuestion, 2);
	}
	if (question.size() >= 2 && question[0] == kConvertQuestion[0] && (question[1] == kConvertQuestion[1] || question[1] == kConvertEvenly)) {
		set_noise_shaping(question[1] == kConvertQuestion[1]);      // (each time: one helper answers many)
		Reader in{std::string_view(question).substr(2)};
		ConvertTrack job;
		ConvertOptions options;
		job.ref = take_ref(in);
		job.out = in.text();
		job.work = work;
		for (size_t n = in.count(); n > 0 && in.ok; --n) {
			NameChange c;
			c.field = in.text();
			c.value = in.text();
			job.names.push_back(std::move(c));
		}
		job.picture = in.text();
		job.picture_inside = in.number() != 0;
		const int64_t as = in.number();
		options.kbps = (unsigned)std::clamp<int64_t>(in.number(), 0, 2000);
		options.highest_rate = (uint32_t)std::clamp<int64_t>(in.number(), 0, 1 << 24);
		options.bits = (unsigned)std::clamp<int64_t>(in.number(), 0, 32);
		options.stereo = in.number() != 0;
		if (in.ok && in.at != in.in.size()) {
			for (size_t n = in.count(); n > 0 && in.ok; --n) job.before.push_back(take_ref(in));
			job.after = take_ref(in);
		}
		ConvertResult none;
		if (!in.ok || in.at != in.in.size() || as < 0 || as > (int64_t)EncodeAs::Mp3) {
			none.problem = "the question makes no sense";
			return pack(none);
		}
		options.as = (EncodeAs)as;
		return pack(convert_track(job, options));
	}
	if (question.size() >= 2 && std::memcmp(question.data(), kNamesQuestion, 2) == 0) {
		Reader in{std::string_view(question).substr(2)};
		const std::string path = in.text(), copy = in.text();
		std::vector<NameChange> changes;
		for (size_t n = in.count(); n > 0 && in.ok; --n) {
			NameChange c;
			c.field = in.text();
			c.value = in.text();
			changes.push_back(std::move(c));
		}
		if (!in.ok || in.at != in.in.size()) {
			NamesWrite none;
			none.problem = "the question makes no sense";
			return pack(none);
		}
		return pack(prepare_names(path, changes, {}, copy));
	}
	if (question.size() >= 2 && std::memcmp(question.data(), kPictureQuestion, 2) == 0) {
		Picture picture;
		if (!load_embedded_picture(question.substr(2), picture)) picture = Picture{};
		return pack(picture);
	}
	if (question.size() >= 2 && std::memcmp(question.data(), kLyricsQuestion, 2) == 0) {
		TrackRef ref;
		ref.path = question.substr(2);
		return pack(lyrics_of(ref));
	}
	if (question.size() >= 2 && std::memcmp(question.data(), kLoudnessQuestion, 2) == 0) {
		Reader in{std::string_view(question).substr(2)};
		TrackRef ref;
		ref.path = in.text();
		ref.subtrack = (int)in.number();
		ref.area = in.number() == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		ref.from = in.real();
		ref.to = in.real();
		if (!in.ok) {
			LoudnessResult none;
			none.problem = "the question makes no sense";
			return pack(none);
		}
		return pack(measure_loudness(ref));
	}
	return pack(probe_file(question));
}

}  // namespace arietta
