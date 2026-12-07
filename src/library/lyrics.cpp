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

// The text of a line without the times of its words.
std::string without_word_times(std::string_view s) {
	std::string out;
	for (size_t i = 0; i < s.size();) {
		double unused = 0;
		const size_t took = time_at(s, i, '<', '>', unused);
		if (took > 0) {
			i += took;
			continue;
		}
		out.push_back(s[i++]);
	}
	return std::string(trimmed(out));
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

Lyrics parse_lyrics(std::string_view text) {
	// What the text says line by line: the times in front of a line, and its words.
	struct Read {
		std::vector<double> times;
		std::string words;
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
			r.words = without_word_times(line);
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
		return out;
	}
	// With times: a line without one belongs to the line with a time before it; before the
	// first such line it is a heading. Lines that say something about the file are left out.
	struct Timed {
		std::vector<double> times;
		std::string words;
	};
	std::vector<Timed> groups;
	for (Read& r : read) {
		if (!r.times.empty()) {
			groups.push_back({std::move(r.times), std::move(r.words)});
		} else if (r.tag || r.words.empty()) {
			continue;
		} else if (groups.empty() || groups.back().times.empty()) {
			groups.push_back({{}, std::move(r.words)});
		} else {
			groups.back().words += (groups.back().words.empty() ? "" : "\n") + r.words;
		}
	}
	for (const Timed& g : groups) {
		if (g.times.empty()) out.lines.push_back({-1, g.words});
		// A positive offset means: sooner.
		for (const double t : g.times) out.lines.push_back({std::max(0.0, t - offset), g.words});
	}
	std::stable_sort(out.lines.begin(), out.lines.end(), [](const LyricLine& a, const LyricLine& b) { return a.at < b.at; });
	// Times with nothing to sing at the very end say only that the song is over.
	while (!out.lines.empty() && out.lines.back().text.empty()) out.lines.pop_back();
	if (std::none_of(out.lines.begin(), out.lines.end(), [](const LyricLine& l) { return l.at >= 0 && !l.text.empty(); })) {
		// Times, and not a word with any of them: there is nothing to follow.
		out.timed = false;
		out.lines.erase(std::remove_if(out.lines.begin(), out.lines.end(), [](const LyricLine& l) { return l.text.empty(); }), out.lines.end());
		for (LyricLine& l : out.lines) l.at = -1;
	}
	return out;
}

std::string timed_text(const std::vector<LyricLine>& lines) {
	std::string out;
	for (const LyricLine& line : lines) {
		if (line.at >= 0) {
			const long long ms = std::llround(line.at * 1000.0);
			char stamp[40];
			std::snprintf(stamp, sizeof stamp, "[%02lld:%02lld.%03lld]", ms / 60000, ms / 1000 % 60, ms % 1000);
			out += stamp;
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
