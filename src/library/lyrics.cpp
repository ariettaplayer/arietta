// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/lyrics.h"

#include "engine/radio.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "engine/numbers.h"
#include "engine/text_in.h"
#include "library/probe.h"
#include "library/probe_pool.h"
#include "library/tags.h"

namespace fs = std::filesystem;

namespace arietta {

namespace {

// A file beside the music that is larger than this is not the words of a song.
constexpr uintmax_t kLargestFile = 1 << 20;
// Nor is a text that makes more lines than this, or more words than this in all (each time in
// front of a line makes a line of its own): 16 GB were asked for by a megabyte (one line behind
// 20,000 times). And a line is at most this many pieces, the last with the rest of its words.
constexpr size_t kMostLines = 20000;
constexpr size_t kMostText = 4u << 20;
constexpr size_t kMostPieces = 256;

std::string_view trimmed(std::string_view s) {
	const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
	while (!s.empty() && space(s.front())) s.remove_prefix(1);
	while (!s.empty() && space(s.back())) s.remove_suffix(1);
	// The wide space of East Asian text, which such files often have at a line's ends.
	while (s.size() >= 3 && s.substr(0, 3) == "\xE3\x80\x80") s.remove_prefix(3);
	while (s.size() >= 3 && s.substr(s.size() - 3) == "\xE3\x80\x80") s.remove_suffix(3);
	return s;
}

size_t digits(std::string_view s, size_t at, size_t most, int& value) {
	size_t n = 0;
	value = 0;
	while (at + n < s.size() && n < most && std::isdigit((unsigned char)s[at + n])) {
		value = value * 10 + (s[at + n] - '0');
		++n;
	}
	return n;
}

// A time as these files write it, between `open` and `close`: minutes, seconds and, behind a
// point (or a colon, in old files), parts of a second. Returns how many bytes it took, 0 if
// there is none at `at`.
size_t time_at(std::string_view s, size_t at, char open, char close, double& seconds) {
	if (at >= s.size() || s[at] != open) return 0;
	size_t i = at + 1;
	int minutes = 0, whole = 0, part = 0;
	size_t n = digits(s, i, 3, minutes);
	if (n == 0 || i + n >= s.size() || s[i + n] != ':') return 0;
	i += n + 1;
	n = digits(s, i, 2, whole);
	if (n == 0 || whole > 59) return 0;
	i += n;
	double fraction = 0;
	if (i < s.size() && (s[i] == '.' || s[i] == ':' || s[i] == ',')) {
		n = digits(s, i + 1, 3, part);
		if (n == 0) return 0;
		fraction = part / (n == 1 ? 10.0 : n == 2 ? 100.0 : 1000.0);
		i += n + 1;
	}
	if (i >= s.size() || s[i] != close) return 0;
	seconds = minutes * 60.0 + whole + fraction;
	return i + 1 - at;
}

// "[key:value]" and nothing else on the line: what such files say about themselves.
bool tag_line(std::string_view line, std::string& key, std::string& value) {
	if (line.size() < 3 || line.front() != '[' || line.back() != ']') return false;
	const std::string_view inside = line.substr(1, line.size() - 2);
	const size_t colon = inside.find(':');
	if (colon == std::string_view::npos || colon == 0 || inside.find_first_of("[]") != std::string_view::npos) return false;
	key.clear();
	for (const char c : inside.substr(0, colon)) {
		if (!std::isalpha((unsigned char)c) && c != '#' && c != '_') return false;
		key.push_back((char)std::tolower((unsigned char)c));
	}
	value = std::string(trimmed(inside.substr(colon + 1)));
	return true;
}

bool known_tag(const std::string& key) {
	for (const char* known : {"ar", "ti", "al", "au", "by", "re", "ve", "la", "lr", "length", "offset", "tool", "id", "hash", "total", "sign", "language", "#"})
		if (key == known) return true;
	return false;
}

// A space at `at` (also the wide space of East Asian text): how many bytes it takes, 0 if none.
size_t space_at(std::string_view s, size_t at) {
	if (at < s.size() && (s[at] == ' ' || s[at] == '\t')) return 1;
	if (s.substr(at, 3) == "\xE3\x80\x80") return 3;
	return 0;
}

bool ends_with_space(const std::string& s) { return !s.empty() && (s.back() == ' ' || s.back() == '\t' || (s.size() >= 3 && s.compare(s.size() - 3, 3, "\xE3\x80\x80") == 0)); }

std::string_view without_leading_space(std::string_view s) {
	while (size_t n = space_at(s, 0)) s.remove_prefix(n);
	return s;
}

std::string without_trailing_space(std::string s) {
	while (ends_with_space(s)) s.resize(s.back() == ' ' || s.back() == '\t' ? s.size() - 1 : s.size() - 3);
	return s;
}

// A line of text with times of single words in it ("<mm:ss.xx>" before a word or a syllable):
// the pieces, each with the time written before it (-1 for what comes before the first time),
// and where a time stands with nothing behind it, the end of the piece before. `timed`: there
// was such a time at all. The pieces put together are the line's text, its ends trimmed.
struct SplitLine {
	std::string text;
	std::vector<LyricPiece> pieces;    // `from` as written (-1: none), `to` as written (-1: none)
	bool timed = false;
};

SplitLine split_word_times(std::string_view s) {
	SplitLine out;
	std::vector<std::pair<double, std::string>> raw;
	std::string current;
	double current_at = -1;
	for (size_t i = 0; i < s.size();) {
		double at = 0;
		if (const size_t took = time_at(s, i, '<', '>', at); took > 0) {
			raw.emplace_back(current_at, std::move(current));
			current.clear();
			current_at = at;
			out.timed = true;
			i += took;
			continue;
		}
		current.push_back(s[i++]);
	}
	raw.emplace_back(current_at, std::move(current));
	for (const auto& [at, text] : raw) {
		std::string_view piece = text;
		const bool had_space = !piece.empty() && without_leading_space(piece).size() < piece.size();
		if (out.pieces.empty() || ends_with_space(out.pieces.back().text)) piece = without_leading_space(piece);
		if (trimmed(piece).empty()) {
			// Nothing sung behind this time: where the piece before ends (a breath, or the line's end).
			if (!out.pieces.empty()) {
				if (at >= 0 && out.pieces.back().to < 0) out.pieces.back().to = at;
				if ((had_space || !piece.empty()) && !ends_with_space(out.pieces.back().text)) out.pieces.back().text += ' ';
			}
			continue;
		}
		out.pieces.push_back({std::string(piece), at, -1});
	}
	if (!out.pieces.empty()) out.pieces.back().text = without_trailing_space(out.pieces.back().text);
	for (const LyricPiece& p : out.pieces) out.text += p.text;
	if (!out.timed) {
		out.pieces.clear();
		out.text = std::string(trimmed(s));
	}
	return out;
}

// One letter of UTF-8 text at `at`: its code point and length (a byte that begins none counts as one letter).
size_t letter_at(std::string_view s, size_t at, char32_t& c) {
	const auto b = (unsigned char)s[at];
	size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
	if (at + n > s.size()) n = 1;
	c = n == 1 ? b : n == 2 ? b & 0x1F : n == 3 ? b & 0x0F : b & 0x07;
	for (size_t i = 1; i < n; ++i) c = (c << 6) | ((unsigned char)s[at + i] & 0x3F);
	return n;
}

// Letters of the scripts written without spaces (Chinese, Japanese, Korean syllables and the
// like), each of which is sung as a syllable of its own.
bool wide_letter(char32_t c) { return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0x20000 && c <= 0x3FFFF); }

// How much singing a piece of text is: its letters, those written without spaces three times.
double weight_of(std::string_view s) {
	double w = 0;
	for (size_t i = 0; i < s.size();) {
		if (const size_t n = space_at(s, i)) {
			i += n;
			continue;
		}
		char32_t c = 0;
		i += letter_at(s, i, c);
		w += wide_letter(c) ? 3 : 1;
	}
	return w;
}

// As long as singing it takes at most.
double singing_seconds(std::string_view s) { return 0.5 + 0.15 * weight_of(s); }

// A line in words: each with the spaces behind it; a letter of a script written without spaces
// is a word by itself.
std::vector<std::string> words_of(std::string_view s) {
	std::vector<std::string> out;
	std::string word;
	bool spaced = false;               // the word has had its spaces: what comes now is another
	for (size_t i = 0; i < s.size();) {
		if (const size_t n = space_at(s, i)) {
			word.append(s.substr(i, n));
			spaced = !word.empty();
			i += n;
			continue;
		}
		char32_t c = 0;
		const size_t n = letter_at(s, i, c);
		if (spaced || (wide_letter(c) && !word.empty())) {
			out.push_back(std::move(word));
			word.clear();
			spaced = false;
		}
		word.append(s.substr(i, n));
		if (wide_letter(c)) spaced = true;
		i += n;
	}
	if (!word.empty()) out.push_back(std::move(word));
	return out;
}

bool read_small_file(const fs::path& path, std::string& bytes) {
	std::error_code ec;
	const uintmax_t size = fs::file_size(path, ec);
	if (ec || size == 0 || size > kLargestFile || !fs::is_regular_file(path, ec)) return false;
	std::FILE* f = std::fopen(path.generic_string().c_str(), "rb");
	if (!f) return false;
	bytes.resize((size_t)size);
	const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
	std::fclose(f);
	bytes.resize(got);
	return got > 0;
}

// The words in a file beside the music, if there is one with this ending.
Lyrics beside(const std::string& audio, std::initializer_list<const char*> endings) {
	const fs::path path(audio);
	for (const char* ending : endings) {
		fs::path candidate = path;
		candidate.replace_extension(ending);
		std::string bytes;
		if (!read_small_file(candidate, bytes)) continue;
		const std::string text = text_to_utf8(bytes);
		if (text.find('\0') != std::string::npos) continue;                // not text
		Lyrics lyrics = parse_lyrics(text);
		if (lyrics.empty()) continue;
		lyrics.from = candidate.filename().generic_string();
		return lyrics;
	}
	return {};
}

}  // namespace

std::string Lyrics::plain() const {
	std::string out;
	for (const LyricLine& line : lines) out += line.text + "\n";
	return out;
}

int Lyrics::line_at(double seconds) const {
	if (!timed) return -1;
	// Lines without a time stand first; behind them the times only rise.
	const auto first = std::find_if(lines.begin(), lines.end(), [](const LyricLine& l) { return l.at >= 0; });
	const auto after = std::upper_bound(first, lines.end(), seconds, [](double s, const LyricLine& l) { return s < l.at; });
	return after == first ? -1 : (int)(after - lines.begin()) - 1;
}

void spread_word_times(std::vector<LyricLine>& lines) {
	// Each line lasts until the next line that comes later (one at the same time is this one's
	// translation): found from the end in one pass, the lines being in the order of their times.
	std::vector<double> limits(lines.size(), 1e300);
	for (size_t i = lines.size(); i-- > 1;)
		limits[i - 1] = lines[i].at > lines[i - 1].at ? lines[i].at : limits[i];
	for (size_t i = 0; i < lines.size(); ++i) {
		LyricLine& line = lines[i];
		if (line.at < 0 || line.text.empty()) {
			line.pieces.clear();
			line.own_times = false;
			continue;
		}
		const double limit = limits[i];
		if (line.own_times && !line.pieces.empty()) {
			for (size_t k = 0; k < line.pieces.size(); ++k) {
				LyricPiece& p = line.pieces[k];
				if (k > 0) p.from = std::max(p.from, line.pieces[k - 1].from);
				// (The last one may begin after the next line's time, where a file says so: then it ends there too.)
				const double next = k + 1 < line.pieces.size() ? std::max(line.pieces[k + 1].from, p.from) : std::max(p.from, std::min(limit, p.from + singing_seconds(p.text)));
				if (p.to < p.from || p.to > next) p.to = next;
			}
			continue;
		}
		const std::string_view sung = std::string_view(line.text).substr(0, line.text.find('\n'));
		std::vector<std::string> words = words_of(sung);
		if (words.size() > kMostPieces) {
			for (size_t k = kMostPieces; k < words.size(); ++k) words[kMostPieces - 1] += words[k];
			words.resize(kMostPieces);
		}
		double total = 0;
		for (const std::string& w : words) total += std::max(1.0, weight_of(w));
		const double span = std::max(0.0, std::min(limit - line.at, singing_seconds(sung)));
		line.pieces.clear();
		line.own_times = false;
		double at = line.at, done = 0;
		for (const std::string& w : words) {
			done += std::max(1.0, weight_of(w));
			const double to = line.at + span * done / total;
			line.pieces.push_back({w, at, to});
			at = to;
		}
	}
}

Lyrics parse_lyrics(std::string_view text) {
	// What the text says line by line: the times in front of a line, and its words.
	struct Read {
		std::vector<double> times;
		std::string words;
		std::vector<LyricPiece> pieces;    // with the times of single words as written
		bool tag = false;                  // "[key:value]" of a key that is not known
	};
	std::vector<Read> read;
	double offset = 0;
	bool timed = false;
	for (size_t at = 0; at <= text.size();) {
		size_t end = text.find_first_of("\r\n", at);
		if (end == std::string_view::npos) end = text.size();
		std::string_view line = trimmed(text.substr(at, end - at));
		at = end + 1;
		if (end < text.size() && text[end] == '\r' && at < text.size() && text[at] == '\n') ++at;
		Read r;
		for (;;) {
			double seconds = 0;
			const size_t took = time_at(line, 0, '[', ']', seconds);
			if (took == 0) break;
			r.times.push_back(seconds);
			line = trimmed(line.substr(took));
		}
		// A line with times of words alone is sung at the time of its first.
		if (double first = 0; r.times.empty() && time_at(line, 0, '<', '>', first) > 0) r.times.push_back(first);
		if (r.times.empty()) {
			std::string key, value;
			if (tag_line(line, key, value)) {
				if (key == "offset") offset = parse_number(value) / 1000.0;
				if (known_tag(key)) continue;
				r.tag = true;
			}
			r.words = std::string(line);
		} else {
			timed = true;
			SplitLine split = split_word_times(line);
			r.words = std::move(split.text);
			// Times of words as seconds after the line's (first) time, so that a line sung more
			// than once has them each time and an offset moves them with it.
			for (LyricPiece& p : split.pieces) {
				p.from = std::max(0.0, p.from < 0 ? 0.0 : p.from - r.times.front());
				if (p.to >= 0) p.to = std::max(0.0, p.to - r.times.front());
			}
			r.pieces = std::move(split.pieces);
		}
		read.push_back(std::move(r));
	}

	Lyrics out;
	out.timed = timed;
	if (!timed) {
		// Plain text: as written, with one empty line at most between two verses and none at the ends.
		for (const Read& r : read) {
			if (r.words.empty() && (out.lines.empty() || out.lines.back().text.empty())) continue;
			out.lines.push_back({-1, r.words});
		}
		while (!out.lines.empty() && out.lines.back().text.empty()) out.lines.pop_back();
		if (out.lines.size() > kMostLines) return {};
		return out;
	}
	// With times: a line without one belongs to the line with a time before it; before the
	// first such line it is a heading. Lines that say something about the file are left out.
	struct Timed {
		std::vector<double> times;
		std::string words;
		std::vector<LyricPiece> pieces;
	};
	std::vector<Timed> groups;
	for (Read& r : read) {
		if (!r.times.empty()) {
			groups.push_back({std::move(r.times), std::move(r.words), std::move(r.pieces)});
		} else if (r.tag || r.words.empty()) {
			continue;
		} else if (groups.empty() || groups.back().times.empty()) {
			groups.push_back({{}, std::move(r.words), {}});
		} else {
			groups.back().words += (groups.back().words.empty() ? "" : "\n") + r.words;
		}
	}
	size_t lines = 0, made = 0;
	for (const Timed& g : groups) {
		size_t size = g.words.size();
		for (const LyricPiece& piece : g.pieces) size += piece.text.size();
		const size_t times = std::max<size_t>(1, g.times.size());
		lines += times;
		made += times * size;
		if (lines > kMostLines || made > kMostText) return {};
	}
	for (const Timed& g : groups) {
		if (g.times.empty()) out.lines.push_back({-1, g.words, {}, false});
		// A positive offset means: sooner.
		for (const double t : g.times) {
			LyricLine line{std::max(0.0, t - offset), g.words, g.pieces, !g.pieces.empty()};
			for (LyricPiece& p : line.pieces) {
				p.from += line.at;
				if (p.to >= 0) p.to += line.at;
			}
			out.lines.push_back(std::move(line));
		}
	}
	std::stable_sort(out.lines.begin(), out.lines.end(), [](const LyricLine& a, const LyricLine& b) { return a.at < b.at; });
	// Times with nothing to sing at the very end say only that the song is over.
	while (!out.lines.empty() && out.lines.back().text.empty()) out.lines.pop_back();
	if (std::none_of(out.lines.begin(), out.lines.end(), [](const LyricLine& l) { return l.at >= 0 && !l.text.empty(); })) {
		// Times, and not a word with any of them: there is nothing to follow.
		out.timed = false;
		out.lines.erase(std::remove_if(out.lines.begin(), out.lines.end(), [](const LyricLine& l) { return l.text.empty(); }), out.lines.end());
		for (LyricLine& l : out.lines) {
			l.at = -1;
			l.pieces.clear();
			l.own_times = false;
		}
		return out;
	}
	spread_word_times(out.lines);
	out.word_times = std::any_of(out.lines.begin(), out.lines.end(), [](const LyricLine& l) { return l.own_times; });
	return out;
}

namespace {

std::string stamp(double seconds, char open, char close) {
	const long long ms = std::llround(std::max(0.0, seconds) * 1000.0);
	char text[40];
	std::snprintf(text, sizeof text, "%c%02lld:%02lld.%03lld%c", open, ms / 60000, ms / 1000 % 60, ms % 1000, close);
	return text;
}

}  // namespace

std::string timed_text(const std::vector<LyricLine>& lines) {
	std::string out;
	for (const LyricLine& line : lines) {
		if (line.at >= 0) out += stamp(line.at, '[', ']');
		if (line.at >= 0 && line.own_times && !line.pieces.empty()) {
			// The enhanced form: each piece behind its time, the end behind the last; a
			// translation under the line as lines of their own, which belong to it.
			for (const LyricPiece& p : line.pieces) out += stamp(p.from, '<', '>') + p.text;
			if (line.pieces.back().to >= line.pieces.back().from) out += stamp(line.pieces.back().to, '<', '>');
			out += "\n";
			if (const size_t br = line.text.find('\n'); br != std::string::npos) out += line.text.substr(br + 1) + "\n";
			continue;
		}
		// One line of such text is one line of the song.
		std::string words = line.text;
		std::replace(words.begin(), words.end(), '\n', ' ');
		out += words + "\n";
	}
	return out;
}

Lyrics lyrics_of(const TrackRef& ref) {
	if (ref.subtrack >= 0 || ref.path.empty() || is_stream_url(ref.path)) return {};   // a station has no words beside it
	try {
		std::vector<Lyrics> found;
		found.push_back(beside(ref.path, {".lrc", ".LRC", ".Lrc"}));
		Tags tags;
		if (read_tags(ref.path, tags) && !tags.lyrics.empty()) {
			Lyrics inside = parse_lyrics(tags.lyrics);
			inside.from = "the file's tags";
			found.push_back(std::move(inside));
		}
		found.push_back(beside(ref.path, {".txt", ".TXT"}));
		for (Lyrics& l : found)
			if (l.timed) return std::move(l);
		for (Lyrics& l : found)
			if (!l.empty()) return std::move(l);
	} catch (const std::exception&) {
		// A name that cannot be a path, memory: no words.
	}
	return {};
}

Lyrics find_lyrics(const TrackRef& ref, const std::string& helper, const std::function<bool()>& cancelled) {
	if (ref.subtrack >= 0 || ref.path.empty()) return {};
	ProbePool::Options options;
	options.helper = helper;
	options.workers = 1;
	options.seconds_per_file = 5;
	ProbePool pool(options);
	if (!pool.isolated()) return lyrics_of(ref);
	Lyrics out;
	pool.ask_all({lyrics_question(ref.path)},
	             [&](size_t, std::string&& answer, const std::string& problem) {
		             if (problem.empty()) unpack(answer, out);
	             },
	             cancelled, [](std::string_view answer) {
		             Lyrics unused;
		             return unpack(answer, unused);
	             });
	return out;
}

}  // namespace arietta
