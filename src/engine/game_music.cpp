// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/game_music.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <thread>

#include "engine/helper_process.h"
#include "engine/text_in.h"

#if ARIETTA_HAVE_GME
#include <gme/gme.h>
#endif

namespace arietta {

bool is_game_music(std::string_view name) {
	static const char* const kEndings[] = {".nsf", ".nsfe", ".spc", ".sp2", ".gbs", ".vgm", ".vgz", ".gym", ".hes", ".kss", ".ay", ".sap"};
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos || name.size() - dot > 5) return false;
	std::string e(name.substr(dot));
	for (char& c : e) c = (char)std::tolower((unsigned char)c);
	return std::any_of(std::begin(kEndings), std::end(kEndings), [&](const char* x) { return e == x; });
}

namespace {
// Every line that is not a comment names a song of a game, and one at least: libgme takes any
// other line for the file's first song, and an ordinary playlist that happens to have the
// game's name would make every song that one.
bool is_game_list(const std::filesystem::path& list) {
	std::error_code ec;
	const auto size = std::filesystem::file_size(list, ec);
	if (ec || size == 0 || size > (1u << 20)) return false;
	std::FILE* f = std::fopen(list.generic_string().c_str(), "rb");
	if (!f) return false;
	std::string text(size, '\0');
	text.resize(std::fread(text.data(), 1, text.size(), f));
	std::fclose(f);
	bool any = false;
	for (size_t at = 0; at < text.size();) {
		size_t end = text.find_first_of("\r\n", at);
		if (end == std::string::npos) end = text.size();
		std::string_view line(text.data() + at, end - at);
		at = end + 1;
		while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
		if (line.empty() || line.front() == '#') continue;
		if (!names_a_game_song(line)) return false;
		any = true;
	}
	return any;
}
}  // namespace

std::string game_list_beside(const std::string& path) {
	if (!is_game_music(path)) return {};
	std::error_code ec;
	for (const char* ending : {".m3u", ".M3U"}) {
		const std::filesystem::path list = std::filesystem::path(path).replace_extension(ending);
		if (std::filesystem::is_regular_file(list, ec)) return is_game_list(list) ? list.generic_string() : std::string();
	}
	return {};
}

bool names_a_game_song(std::string_view line, std::string* file) {
	const size_t mark = line.find("::");
	if (mark == std::string_view::npos || !is_game_music(line.substr(0, mark))) return false;
	// The kind of file and a comma: "NSF,", "GBS,", "VGM,".
	size_t at = mark + 2, letters = 0;
	while (at < line.size() && std::isalnum((unsigned char)line[at])) ++at, ++letters;
	if (letters == 0 || letters > 5 || (at < line.size() && line[at] != ',')) return false;
	if (file) *file = std::string(line.substr(0, mark));
	return true;
}

#if ARIETTA_HAVE_GME

bool game_music_plays() { return true; }

#ifdef GME_VERSION
unsigned game_music_emu_version() { return GME_VERSION; }
#else
unsigned game_music_emu_version() { return 0x000600; }   // (the version macro came later)
#endif

namespace {

constexpr uint64_t kPiece = 4096;          // frames a call of the emulator makes, always
constexpr uint32_t kBatch = 8;             // pieces asked for at a time to be heard (0.7 s at 48 kHz)
constexpr uint32_t kStride = 64;           // pieces made at most in one question on the way to a place
constexpr uint32_t kMostAsked = 1024;      // what the helper makes for one question at most
constexpr size_t kLargestQuestion = 1u << 16;
constexpr size_t kLargestAnswer = 8u << 20;

// ---- What goes between this program and its helper: numbers lowest byte first, texts with their
// length in front. Both sides are Arietta, but what comes back is checked as it is read all the
// same (a helper may have been taken over by the file it reads): no count is believed beyond the
// bytes that are there.

struct Out {
	std::string s;
	void u8(uint8_t v) { s.push_back((char)v); }
	void u32(uint32_t v) {
		for (int i = 0; i < 4; ++i) s.push_back((char)(uint8_t)(v >> (8 * i)));
	}
	void u64(uint64_t v) {
		for (int i = 0; i < 8; ++i) s.push_back((char)(uint8_t)(v >> (8 * i)));
	}
	void text(const std::string& t) {
		u32((uint32_t)t.size());
		s += t;
	}
};

struct In {
	std::string_view s;
	size_t at = 0;
	bool ok = true;
	bool has(size_t n) {
		if (ok && s.size() - at < n) ok = false;
		return ok;
	}
	uint8_t u8() { return has(1) ? (uint8_t)s[at++] : 0; }
	uint64_t number(int bytes) {
		uint64_t v = 0;
		if (!has((size_t)bytes)) return 0;
		for (int i = 0; i < bytes; ++i) v |= (uint64_t)(uint8_t)s[at + (size_t)i] << (8 * i);
		at += (size_t)bytes;
		return v;
	}
	uint32_t u32() { return (uint32_t)number(4); }
	uint64_t u64() { return number(8); }
	std::string text() {
		const uint32_t n = u32();
		if (!has(n)) return {};
		std::string t(s.substr(at, n));
		at += n;
		return t;
	}
	std::string rest() {
		std::string t(s.substr(std::min(at, s.size())));
		at = s.size();
		return t;
	}
	bool done() const { return ok && at == s.size(); }
};

uint64_t frames_of(const GameSong& g) { return (uint64_t)std::llround(g.seconds * g.rate); }

void put(Out& o, const GameSong& g) {
	for (const std::string* t : {&g.title, &g.game, &g.author, &g.copyright, &g.comment, &g.date, &g.system, &g.kind}) o.text(*t);
	o.u64(frames_of(g));
	o.u32(g.rate);
}

bool get(In& in, GameSong& g) {
	for (std::string* t : {&g.title, &g.game, &g.author, &g.copyright, &g.comment, &g.date, &g.system, &g.kind}) *t = in.text();
	const uint64_t frames = in.u64();
	g.rate = in.u32();
	if (!in.ok || g.rate < 8000 || g.rate > 384000 || frames > (uint64_t{1} << 50)) return in.ok = false;
	g.seconds = (double)frames / g.rate;
	return true;
}

// A song as both sides know it.
struct GameTrack {
	GameSong song;
	uint32_t songs = 0;     // in its file
	uint64_t total = 0;     // frames meant to be played, the fade included
};

// ---- The emulator.

struct Emu {
	Music_Emu* p = nullptr;
	Emu() = default;
	Emu(const Emu&) = delete;
	Emu& operator=(const Emu&) = delete;
	~Emu() {
		if (p) gme_delete(p);
	}
};

struct Info {
	gme_info_t* p = nullptr;
	Info() = default;
	Info(const Info&) = delete;
	Info& operator=(const Info&) = delete;
	~Info() {
		if (p) gme_free_info(p);
	}
};

// The texts of these files are of any age: UTF-8 now and then, mostly a code page of the time
// (Shift JIS in Japanese rips).
std::string text(const char* s) { return s && *s ? text_to_utf8(s) : std::string(); }

std::string upper(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

// "1991 Somebody", "(c) 1991": a year standing by itself.
std::string year_in(const std::string& s) {
	for (size_t i = 0; i + 4 <= s.size(); ++i)
		if (std::all_of(s.begin() + (std::ptrdiff_t)i, s.begin() + (std::ptrdiff_t)i + 4, [](char c) { return std::isdigit((unsigned char)c); }) &&
		    (i == 0 || !std::isdigit((unsigned char)s[i - 1])) && (i + 4 == s.size() || !std::isdigit((unsigned char)s[i + 4])))
			return s.substr(i, 4);
	return {};
}

int rate_for(gme_type_t type) { return type == gme_spc_type ? 32000 : 48000; }

// How much of a song is played, and how long its fade is (see the header).
struct Plan {
	int play_ms = 0, fade_ms = 0;
};
Plan plan_of(const gme_info_t& i) {
	Plan plan;
	plan.play_ms = std::max(0, i.play_length);
#if GME_VERSION >= 0x000604
	plan.fade_ms = i.fade_length >= 0 ? i.fade_length : i.length > 0 ? 0 : 8000;
#else
	// Older versions say nothing of the fade a file names, and fade for 8 s whatever is asked.
	plan.fade_ms = i.length > 0 ? 0 : 8000;
#endif
	return plan;
}

// Every song the emulator now has can be told of: a list that names one the file does not have
// is no use.
bool every_song_there(Music_Emu* emu) {
	const int count = gme_track_count(emu);
	for (int i = 0; i < count; ++i) {
		Info info;
		if (gme_track_info(emu, &info.p, i)) return false;
	}
	return count > 0;
}

void open(const std::string& path, Emu& emu, gme_type_t& type, int rate) {
	type = nullptr;
	if (const char* error = gme_identify_file(path.c_str(), &type); error || !type) throw SourceError(error ? error : "not a kind of game music Game Music Emu knows");
	const auto load = [&] {
		if (emu.p) gme_delete(emu.p);
		emu.p = gme_new_emu(type, rate < 0 ? gme_info_only : rate);
		if (!emu.p) throw SourceError("out of memory");
		if (const char* error = gme_load_file(emu.p, path.c_str())) throw SourceError(error);
	};
	load();
	// A rip's list of songs beside it, which names them, says how long each is and in which order
	// they come (`game.nsf::NSF,3,Title,2:30,,10`): wherever the songs of the file are counted and
	// played, the same list, or none where it names a song the file does not have.
	if (const std::string list = game_list_beside(path); !list.empty() && !gme_load_m3u(emu.p, list.c_str()) && !every_song_there(emu.p)) load();
}

std::string kind_of(gme_type_t type, const std::string& path) {
	if (const char* e = gme_type_extension(type); e && *e) return upper(e);
	return upper(std::filesystem::path(path).extension().generic_string().substr(1));
}

GameSong song_of(const gme_info_t& i, gme_type_t type, const std::string& path) {
	GameSong s;
	s.title = text(i.song);
	s.game = text(i.game);
	s.author = text(i.author);
	s.copyright = text(i.copyright);
	s.date = year_in(s.copyright);
	s.comment = text(i.comment);
	s.system = text(gme_type_system(type));
	s.kind = kind_of(type, path);
	const Plan plan = plan_of(i);
	s.rate = (uint32_t)rate_for(type);
	s.seconds = (double)std::llround(((double)plan.play_ms + plan.fade_ms) * s.rate / 1000.0) / s.rate;
	return s;
}

// One song in the emulator: the helper's part. Made in pieces of `kPiece` frames, always from the
// song's beginning: the emulator is a program, and the only way to a place in a song is through
// everything before it. Its own way to jump mutes the sound chip meanwhile, which leaves its
// filters otherwise than playing does, and its fade goes in steps that begin where each piece
// asked for begins; played there in the same pieces, what is heard after a jump is, to the
// sample, what is heard there without one.
class Renderer {
public:
	Renderer(const std::string& path, int subtrack) {
		gme_type_t type = nullptr;
		Emu probe;
		open(path, probe, type, -1);
		const int rate = rate_for(type);
		open(path, emu_, type, rate);
		const int count = gme_track_count(emu_.p);
		track_ = std::max(0, subtrack);
		if (track_ >= count) throw SourceError("the file has " + std::to_string(count) + " songs, not " + std::to_string(track_ + 1));
		Info info;
		if (const char* error = gme_track_info(emu_.p, &info.p, track_)) throw SourceError(error);
		plan_ = plan_of(*info.p);
		song_.song = song_of(*info.p, type, path);
		song_.songs = (uint32_t)count;
		song_.total = frames_of(song_.song);
		fade_from_ = (uint64_t)std::llround(plan_.play_ms * (double)rate / 1000.0);
		// The emulator's own limits are left out (they would set a fade of their own at every start
		// of the song, a jump back included); the plan above is the one.
		gme_set_autoload_playback_limit(emu_.p, 0);
		gme_enable_accuracy(emu_.p, 1);
		start();
	}

	const GameTrack& track() const { return song_; }

	// Pieces `first` to `first + count` (the last one cut at the song's end), as little-endian
	// 16-bit samples into `pcm` where `keep`; `made`: how many there were, `ended`: none after them.
	void pieces(uint64_t first, uint32_t count, bool keep, std::string& pcm, bool& ended, uint32_t& made) {
		pcm.clear();
		made = 0;
		ended = false;
		if (first < made_ / kPiece) start();   // made already: from the beginning again
		while (made_ / kPiece < first)
			if (!next_piece()) {
				ended = true;
				return;
			}
		for (; made < std::min(count, kMostAsked); ++made) {
			if (!next_piece()) break;
			if (keep) {
				const size_t at = pcm.size();
				pcm.resize(at + held_n_ * 4);
				for (size_t i = 0; i < held_n_ * 2; ++i) {
					const auto v = (uint16_t)held_[i];
					pcm[at + i * 2] = (char)(uint8_t)(v & 0xFF);
					pcm[at + i * 2 + 1] = (char)(uint8_t)(v >> 8);
				}
			}
		}
		ended = !more();
	}

private:
	// Whether there is another piece: none once the song has ended before its fade (fallen
	// silent, which ends a song); in the fade (which the emulator ends in steps, a little early)
	// what it makes after the end is silence, to the end that was worked out.
	bool more() const { return made_ < song_.total && !(gme_track_ended(emu_.p) && (plan_.fade_ms <= 0 || made_ < fade_from_)); }

	void start() {
		if (const char* error = gme_start_track(emu_.p, track_)) throw SourceError(error);
		// (The fade is part of where the song was started, and a start again forgets it.)
		if (plan_.fade_ms > 0) {
#if GME_VERSION >= 0x000604
			gme_set_fade_msecs(emu_.p, plan_.play_ms, plan_.fade_ms);
#else
			gme_set_fade(emu_.p, plan_.play_ms);
#endif
		}
		made_ = 0;
	}

	bool next_piece() {
		if (!more()) return false;
		if (const char* error = gme_play(emu_.p, (int)(kPiece * 2), held_)) throw SourceError(std::string("the emulator stopped: ") + error);
		held_n_ = (size_t)std::min<uint64_t>(kPiece, song_.total - made_);
		made_ += kPiece;
		return true;
	}

	Emu emu_;
	int track_ = 0;
	Plan plan_;
	GameTrack song_;
	uint64_t fade_from_ = 0;
	uint64_t made_ = 0;      // frames made since the song's start (whole pieces)
	size_t held_n_ = 0;      // frames in the last piece that count
	short held_[kPiece * 2] = {};
};

// ---- Where the pieces come from: the emulator here, or in a helper.

class Pieces {
public:
	virtual ~Pieces() = default;
	// As `Renderer::pieces`. Throws SourceError.
	virtual void get(uint64_t first, uint32_t count, bool keep, std::string& pcm, bool& ended, uint32_t& made) = 0;
};

class Here final : public Pieces {
public:
	explicit Here(std::unique_ptr<Renderer> r) : r_(std::move(r)) {}
	void get(uint64_t first, uint32_t count, bool keep, std::string& pcm, bool& ended, uint32_t& made) override { r_->pieces(first, count, keep, pcm, ended, made); }

private:
	std::unique_ptr<Renderer> r_;
};

using Clock = std::chrono::steady_clock;

// How long a question may take: 15 s (one is at most `kStride` pieces of emulation, some
// seconds of music), or what ARIETTA_GAME_MUSIC_WAIT says in milliseconds (tests only).
int patience_ms() {
	if (const char* s = std::getenv("ARIETTA_GAME_MUSIC_WAIT"); s && *s) {
		const long v = std::strtol(s, nullptr, 10);
		if (v > 0) return (int)std::min(v, 600000L);
	}
	return 15000;
}

// A helper and the conversation with it: one question at a time, each answered within the time
// allowed or the helper is ended. A helper that failed once is not asked again.
class Conversation {
public:
	Conversation() = default;
	Conversation(const Conversation&) = delete;
	Conversation& operator=(const Conversation&) = delete;
	~Conversation() { helper_.stop(true); }   // it holds nothing worth waiting for

	bool start() { return helper_.start(default_helper_path(), {"--game-music"}); }

	std::string ask(const std::string& question) {
		if (!failed_.empty()) throw SourceError(failed_);
		Out head;
		head.u32((uint32_t)question.size());
		if (!helper_.send(head.s.data(), head.s.size()) || !helper_.send(question.data(), question.size()))
			fail("Game Music Emu failed on this file (its helper process ended)");
		const int patience = patience_ms();
		const Clock::time_point until = Clock::now() + std::chrono::milliseconds(patience);
		std::string got;
		char buffer[1 << 16];
		for (;;) {
			if (got.size() >= 4) {
				In in{got};
				const uint32_t promised = in.u32();
				if (promised > kLargestAnswer || got.size() > 4 + (size_t)promised) fail("Game Music Emu's helper answered nonsense");
				if (got.size() == 4 + (size_t)promised) return got.substr(4);
			}
			const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
			if (left <= 0) fail("Game Music Emu took longer than " + std::to_string((patience + 999) / 1000) + " s on this file and was stopped");
			HelperProcess::wait_any({&helper_}, (int)std::min<long long>(left, 200));
			const long n = helper_.take(buffer, sizeof buffer);
			if (n < 0) continue;
			if (n == 0) fail("Game Music Emu failed on this file (its helper process ended)");
			got.append(buffer, (size_t)n);
		}
	}

private:
	[[noreturn]] void fail(const std::string& why) {
		helper_.stop(true);
		failed_ = why;
		throw SourceError(why);
	}

	HelperProcess helper_;
	std::string failed_;
};

// An answer that is not the one hoped for: the helper's own words for what went wrong, or nonsense.
[[noreturn]] void refused(const std::string& answer) {
	if (!answer.empty() && answer[0] == '!') throw SourceError(answer.substr(1));
	throw SourceError("Game Music Emu's helper answered nonsense");
}

class InHelper final : public Pieces {
public:
	explicit InHelper(std::unique_ptr<Conversation> c) : c_(std::move(c)) {}
	void get(uint64_t first, uint32_t count, bool keep, std::string& pcm, bool& ended, uint32_t& made) override {
		Out q;
		q.u8('R');
		q.u64(first);
		q.u32(count);
		q.u8(keep ? 1 : 0);
		const std::string answer = c_->ask(q.s);
		In in{answer};
		if (in.u8() != '+') refused(answer);
		ended = in.u8() != 0;
		made = in.u32();
		pcm = in.rest();
		if (!in.ok || made > count || pcm.size() % 4 != 0 || pcm.size() > (uint64_t)made * kPiece * 4 || (!keep && !pcm.empty())) refused({});
	}

private:
	std::unique_ptr<Conversation> c_;
};

// ---- The source the player reads.

class GmeSource final : public Source {
public:
	GmeSource(const TrackRef& ref, const GameTrack& t, std::unique_ptr<Pieces> pieces) : pieces_(std::move(pieces)), total_(t.total) {
		const int track = std::max(0, ref.subtrack);
		info_.title = t.song.title;
		if (info_.title.empty()) info_.title = t.songs > 1 ? "Track " + std::to_string(track + 1) : std::filesystem::path(ref.path).stem().generic_string();
		info_.artist = t.song.author;
		info_.album = t.song.game;
		info_.date = t.song.date;
		if (t.songs > 1) info_.track_number = (unsigned)track + 1;
		codec_ = t.song.system.empty() ? t.song.kind : t.song.kind + " (" + t.song.system + ")";
		format_.kind = SampleKind::PCM;
		format_.rate = t.song.rate;
		format_.channels = 2;
		format_.pcm = PcmFormat::S16;
		format_.bits = 16;
		format_.layout = {Channel::FL, Channel::FR};
	}

	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return codec_; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return (double)total_ / format_.rate; }

	size_t read(uint8_t* dst, size_t max_bytes) override {
		const uint64_t want = std::min<uint64_t>(max_bytes / 4, total_ - std::min(total_, done_));
		uint64_t made = 0;
		while (made < want) {
			const uint64_t held = held_.size() / 4;
			if ((done_ < held_from_ || done_ - held_from_ >= held) && !fill(done_)) break;
			const uint64_t at = done_ - held_from_;
			const uint64_t n = std::min(want - made, held_.size() / 4 - at);
			std::memcpy(dst + made * 4, held_.data() + at * 4, (size_t)n * 4);
			made += n;
			done_ += n;
		}
		return (size_t)made * 4;
	}

	// Made when read: what a jump asks of the emulator is a question like any other, and it fails
	// where a read can.
	bool seek(double seconds) override {
		done_ = std::min<uint64_t>(total_, (uint64_t)std::llround(std::max(0.0, seconds) * format_.rate));
		return true;
	}

private:
	// The pieces from the one that holds `frame` on; false where the song has ended before it.
	bool fill(uint64_t frame) {
		const uint64_t piece = frame / kPiece;
		if (piece >= end_) return false;
		held_.clear();
		held_from_ = piece * kPiece;
		std::string pcm;
		bool ended = false;
		uint32_t made = 0;
		// The way there in steps, each a question of its own, so that none takes long. Behind
		// where the emulator is, it starts again from the beginning.
		uint64_t at = piece < next_ ? 0 : next_;
		while (piece - at > kStride) {
			at += kStride;
			pieces_->get(at, 0, false, pcm, ended, made);
			next_ = at;
			if (ended) {
				end_ = at;
				return false;
			}
		}
		pieces_->get(piece, kBatch, true, pcm, ended, made);
		next_ = piece + made;
		if (ended) end_ = piece + made;
		held_ = std::move(pcm);
		return frame - held_from_ < held_.size() / 4;
	}

	std::unique_ptr<Pieces> pieces_;
	uint64_t total_ = 0;
	uint64_t done_ = 0;                    // frames given out, or the place jumped to
	std::string held_;                     // pieces as asked for, from frame `held_from_` on
	uint64_t held_from_ = 0;
	uint64_t next_ = 0;                    // the piece the emulator makes next without starting again
	uint64_t end_ = UINT64_MAX;            // no piece from here on: the song has ended
	std::string codec_;
	TrackInfo info_;
	AudioFormat format_;
};

}  // namespace

std::vector<GameSong> game_songs_here(const std::string& path) {
	Emu emu;
	gme_type_t type = nullptr;
	open(path, emu, type, -1);
	std::vector<GameSong> out;
	const int count = gme_track_count(emu.p);
	for (int i = 0; i < count; ++i) {
		Info info;
		if (const char* error = gme_track_info(emu.p, &info.p, i)) throw SourceError(error);
		out.push_back(song_of(*info.p, type, path));
	}
	if (out.empty()) throw SourceError("a file of game music without songs");
	return out;
}

std::unique_ptr<Source> open_game_music_here(const TrackRef& ref) {
	auto r = std::make_unique<Renderer>(ref.path, ref.subtrack);
	const GameTrack t = r->track();
	return std::make_unique<GmeSource>(ref, t, std::make_unique<Here>(std::move(r)));
}

std::vector<GameSong> game_songs(const std::string& path) {
	Conversation c;
	if (!c.start()) return game_songs_here(path);   // no helper to be had
	Out q;
	q.u8('S');
	q.s += path;
	const std::string answer = c.ask(q.s);
	In in{answer};
	if (in.u8() != '+') refused(answer);
	const uint32_t count = in.u32();
	std::vector<GameSong> out;
	for (uint32_t i = 0; i < count && in.ok; ++i) {
		GameSong g;
		if (get(in, g)) out.push_back(std::move(g));
	}
	if (!in.done() || out.size() != count || out.empty()) refused({});
	return out;
}

std::unique_ptr<Source> open_game_music(const TrackRef& ref) {
	auto c = std::make_unique<Conversation>();
	if (!c->start()) return open_game_music_here(ref);   // no helper to be had
	Out q;
	q.u8('O');
	q.u32((uint32_t)std::max(0, ref.subtrack));
	q.s += ref.path;
	const std::string answer = c->ask(q.s);
	In in{answer};
	GameTrack t;
	if (in.u8() != '+') refused(answer);
	t.songs = in.u32();
	if (!get(in, t.song) || !in.done() || t.songs == 0) refused({});
	t.total = frames_of(t.song);
	return std::make_unique<GmeSource>(ref, t, std::make_unique<InHelper>(std::move(c)));
}

int game_music_helper(std::FILE* in, std::FILE* out) {
	// Tests only: "die" or "hang" at the first piece asked for.
	const char* const fault = std::getenv("ARIETTA_GAME_MUSIC_FAULT");
	std::unique_ptr<Renderer> renderer;
	for (;;) {
		unsigned char head[4];
		if (std::fread(head, 1, 4, in) != 4) return 0;
		const uint32_t length = head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16 | (uint32_t)head[3] << 24;
		if (length == 0 || length > kLargestQuestion) return 2;
		std::string question(length, '\0');
		if (std::fread(question.data(), 1, length, in) != length) return 2;
		Out answer;
		try {
			In q{question};
			const uint8_t what = q.u8();
			if (what == 'S') {
				const std::vector<GameSong> songs = game_songs_here(q.rest());
				answer.u8('+');
				answer.u32((uint32_t)songs.size());
				for (const GameSong& g : songs) put(answer, g);
			} else if (what == 'O') {
				const uint32_t track = q.u32();
				renderer.reset();
				renderer = std::make_unique<Renderer>(q.rest(), (int)std::min<uint32_t>(track, 1u << 20));
				answer.u8('+');
				answer.u32(renderer->track().songs);
				put(answer, renderer->track().song);
			} else if (what == 'R' && renderer) {
				const uint64_t first = q.u64();
				const uint32_t count = q.u32();
				const bool keep = q.u8() != 0;
				if (!q.done()) throw SourceError("a question the helper does not understand");
				if (fault && std::strcmp(fault, "die") == 0) std::_Exit(70);
				if (fault && std::strcmp(fault, "hang") == 0)
					for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
				std::string pcm;
				bool ended = false;
				uint32_t made = 0;
				renderer->pieces(first, count, keep, pcm, ended, made);
				answer.u8('+');
				answer.u8(ended ? 1 : 0);
				answer.u32(made);
				answer.s += pcm;
			} else {
				throw SourceError("a question the helper does not understand");
			}
		} catch (const std::exception& e) {
			answer.s = std::string("!") + e.what();
		}
		Out size;
		size.u32((uint32_t)answer.s.size());
		if (std::fwrite(size.s.data(), 1, 4, out) != 4 || std::fwrite(answer.s.data(), 1, answer.s.size(), out) != answer.s.size() || std::fflush(out) != 0) return 3;
	}
}

#else

bool game_music_plays() { return false; }
unsigned game_music_emu_version() { return 0; }

std::vector<GameSong> game_songs(const std::string&) { throw SourceError("this Arietta is built without Game Music Emu"); }
std::unique_ptr<Source> open_game_music(const TrackRef&) { throw SourceError("this Arietta is built without Game Music Emu"); }
std::vector<GameSong> game_songs_here(const std::string&) { throw SourceError("this Arietta is built without Game Music Emu"); }
std::unique_ptr<Source> open_game_music_here(const TrackRef&) { throw SourceError("this Arietta is built without Game Music Emu"); }
int game_music_helper(std::FILE*, std::FILE*) { return 2; }

#endif

}  // namespace arietta
