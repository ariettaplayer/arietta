// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/query.h"

#include <algorithm>
#include <cmath>
#include <ctime>

#include "engine/numbers.h"
#include "library/text.h"

namespace arietta {

namespace {

struct Token {
	enum class Kind { Word, Text, Sign, End } kind = Kind::End;
	std::string text;                  // a word as written, a quoted text without its quotes, a sign
	std::string low;                   // a word in small letters, for telling the rule's own words
	size_t at = 0;
};

struct Fail {
	size_t at;
	std::string what;
};

// A moment by the listener's clock.
std::tm by_the_clock(int64_t moment) {
	const std::time_t then = (std::time_t)moment;
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &then);
#else
	localtime_r(&then, &tm);
#endif
	return tm;
}

// A number for the listener's day a moment lies in, another for every day.
int64_t day_of(int64_t moment) {
	const std::tm tm = by_the_clock(moment);
	return (int64_t)tm.tm_year * 366 + tm.tm_yday;
}

// (The last step of the generator "splitmix64", which is public domain.)
uint64_t mixed(uint64_t x) {
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9u;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBu;
	return x ^ (x >> 31);
}

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return out;
}

std::vector<Token> tokens_of(std::string_view text) {
	std::vector<Token> out;
	size_t i = 0;
	const auto sign = [](char c) { return c == '(' || c == ')' || c == ',' || c == '=' || c == '!' || c == '<' || c == '>'; };
	while (i < text.size()) {
		const char c = text[i];
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
			++i;
			continue;
		}
		Token t;
		t.at = i;
		if (c == '"' || c == '\'') {
			t.kind = Token::Kind::Text;
			++i;
			bool closed = false;
			while (i < text.size()) {
				if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == c || text[i + 1] == '\\')) {
					t.text += text[i + 1];
					i += 2;
				} else if (text[i] == c) {
					++i;
					closed = true;
					break;
				} else {
					t.text += text[i++];
				}
			}
			if (!closed) throw Fail{t.at, "the text that begins here has no closing quote"};
		} else if (sign(c)) {
			t.kind = Token::Kind::Sign;
			t.text = std::string(1, c);
			++i;
			if ((c == '!' || c == '<' || c == '>') && i < text.size() && text[i] == '=') {
				t.text += '=';
				++i;
			}
			if (t.text == "!") throw Fail{t.at, "\"!\" alone means nothing: \"!=\" is \"is not\""};
		} else {
			t.kind = Token::Kind::Word;
			while (i < text.size() && !sign(text[i]) && text[i] != ' ' && text[i] != '\t' && text[i] != '\n' && text[i] != '\r' && text[i] != '"') t.text += text[i++];
			t.low = lower(t.text);
		}
		out.push_back(std::move(t));
	}
	Token end;
	end.at = text.size();
	out.push_back(end);
	return out;
}

enum class TextKind { Column, People, Genre };
struct TextField {
	const char* name;
	TextKind kind;
	const char* column;                // the text itself (Column), or the line a track shows for these people (People; may be null)
	int role;                          // People: as in the library's credits
};
constexpr TextField kTextFields[] = {
	{"title", TextKind::Column, "t.title", 0},
	{"album", TextKind::Column, "COALESCE(t.album_title, '')", 0},
	{"label", TextKind::Column, "COALESCE(t.label, '')", 0},
	{"work", TextKind::Column, "COALESCE(t.work, '')", 0},
	{"comment", TextKind::Column, "COALESCE(t.comment, '')", 0},
	{"format", TextKind::Column, "COALESCE(t.format, '')", 0},
	{"path", TextKind::Column, "(r.path || '/' || f.path)", 0},
	{"artist", TextKind::People, "COALESCE(t.artist, t.album_artist, '')", 1},
	{"albumartist", TextKind::People, "COALESCE(t.album_artist, '')", 2},
	{"composer", TextKind::People, nullptr, 3},
	{"conductor", TextKind::People, nullptr, 4},
	{"lyricist", TextKind::People, nullptr, 5},
	{"performer", TextKind::People, nullptr, 6},
	{"genre", TextKind::Genre, nullptr, 0},
};

enum class Number { Plain, Year, Rating, Length, Rate, Channels };
struct NumberField {
	const char* name;
	const char* column;
	Number kind;
};
constexpr NumberField kNumberFields[] = {
	{"year", "t.year", Number::Year},           {"rating", "COALESCE(t.rating, 0)", Number::Rating}, {"plays", "t.play_count", Number::Plain},
	{"skips", "t.skip_count", Number::Plain},   {"track", "t.track", Number::Plain},                 {"disc", "t.disc", Number::Plain},
	{"length", "t.seconds", Number::Length},    {"rate", "t.rate", Number::Rate},                    {"bits", "t.bits", Number::Plain},
	{"channels", "t.channels", Number::Channels}, {"bitrate", "t.kbps", Number::Plain},
};

struct Flag {
	const char* name;
	const char* sql;
	bool about_channels;
};
constexpr Flag kFlags[] = {
	{"lossless", "t.lossless = 1", false},       {"lossy", "t.lossless = 0", false},           {"dsd", "t.bits = 1", false},
	{"pcm", "t.bits != 1", false},               {"rated", "COALESCE(t.rating, 0) > 0", false}, {"unrated", "COALESCE(t.rating, 0) = 0", false},
	{"played", "t.play_count > 0", false},       {"unplayed", "t.play_count = 0", false},      {"mono", "t.channels = 1", true},
	{"stereo", "t.channels = 2", true},          {"multichannel", "t.channels > 2", true},     {"compilation", "t.compilation = 1", false},
	{"guessed", "(t.guessed & 31) != 0", false},   // (names; not a disc's number: GuessedDisc)
};

struct OrderKey {
	const char* name;
	const char* sql;
};
constexpr OrderKey kOrderKeys[] = {
	{"title", "t.sort"},
	{"artist", "COALESCE(t.artist_sort, t.album_artist_sort, '')"},
	{"album", "COALESCE(a.sort, '')"},
	{"year", "t.year"},
	{"added", "t.added"},
	{"played", "COALESCE(t.last_played, 0)"},
	{"plays", "t.play_count"},
	{"skips", "t.skip_count"},
	{"rating", "COALESCE(t.rating, 0)"},
	{"length", "t.seconds"},
	{"rate", "t.rate"},
	{"bits", "t.bits"},
	{"format", "COALESCE(t.format, '')"},
	{"path", "(r.path || '/' || f.path)"},
};

// The order of the library, and what settles the order among tracks a rule's own order leaves equal.
constexpr const char* kLibraryOrder = "a.artist_sort, a.year, a.sort, t.album, t.disc, t.track, f.path, t.subtrack";

template <typename Field, size_t N>
const Field* find(const Field (&fields)[N], const std::string& name) {
	for (const Field& f : fields)
		if (name == f.name) return &f;
	return nullptr;
}

template <typename Field, size_t N>
std::string names_of(const Field (&fields)[N]) {
	std::string out;
	for (const Field& f : fields) out += (out.empty() ? "" : ", ") + std::string(f.name);
	return out;
}

// "%", "_" and "\" as themselves in a pattern for LIKE ... ESCAPE '\'.
std::string like_text(const std::string& s) {
	std::string out;
	for (const char c : s) {
		if (c == '%' || c == '_' || c == '\\') out += '\\';
		out += c;
	}
	return out;
}

// The start of a day in the listener's own time, as seconds since 1970.
int64_t day_start(int year, int month, int day) {
	std::tm tm{};
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_isdst = -1;
	return (int64_t)std::mktime(&tm);
}

struct Parser {
	int64_t now;
	TrackQuery& q;
	std::vector<Token> tokens;
	size_t at = 0;
	const RuleContext* context = nullptr;
	std::vector<int64_t> within = {};   // the playlists whose rules are being read, the outermost first
	int* readings = nullptr;           // how many rules of playlists the whole reading has read so far

	const Token& peek(size_t ahead = 0) const { return tokens[std::min(at + ahead, tokens.size() - 1)]; }
	bool word(const char* w, size_t ahead = 0) const { return peek(ahead).kind == Token::Kind::Word && peek(ahead).low == w; }
	bool sign(const char* s, size_t ahead = 0) const { return peek(ahead).kind == Token::Kind::Sign && peek(ahead).text == s; }
	bool take_word(const char* w) {
		if (!word(w)) return false;
		++at;
		return true;
	}
	static std::string shown(const Token& t) { return t.kind == Token::Kind::End ? "the end" : "\"" + t.text + "\""; }

	// --- values ---
	std::string text_value(const char* after) {
		const Token& t = peek();
		if (t.kind != Token::Kind::Word && t.kind != Token::Kind::Text) throw Fail{t.at, std::string("a text is expected after \"") + after + "\" (in quotes if it is more than a word)"};
		++at;
		return t.text;
	}
	double number_value(const std::string& of) {
		const Token& t = peek();
		size_t used = 0;
		const double value = t.kind == Token::Kind::Word ? parse_number(t.text, 0, &used) : 0;
		if (t.kind != Token::Kind::Word || used != t.text.size() || t.text.empty()) throw Fail{t.at, "a number is expected for " + of + ", not " + shown(t)};
		++at;
		return value;
	}
	// A length: seconds, or minutes and seconds ("4:30"), or hours too ("1:02:03").
	double length_value() {
		const Token& t = peek();
		if (t.kind == Token::Kind::Word && t.text.find(':') != std::string::npos) {
			double total = 0;
			size_t from = 0;
			int parts = 0;
			for (;;) {
				const size_t colon = t.text.find(':', from);
				const std::string part = t.text.substr(from, colon == std::string::npos ? std::string::npos : colon - from);
				size_t used = 0;
				const double value = parse_number(part, 0, &used);
				if (part.empty() || used != part.size() || ++parts > 3) throw Fail{t.at, "a length is written as seconds or like 4:30, not " + shown(t)};
				total = total * 60 + value;
				if (colon == std::string::npos) break;
				from = colon + 1;
			}
			++at;
			return total;
		}
		return number_value("a length");
	}
	// A year, a month of it or a day: where that time begins and where it ends.
	void date_value(const std::string& after, int64_t& begins, int64_t& ends) {
		const Token& t = peek();
		int year = 0, month = 0, day = 0, parts = 0;
		bool fine = t.kind == Token::Kind::Word && !t.text.empty();
		if (fine) {
			int* into[] = {&year, &month, &day};
			int digits = 0;
			for (const char c : t.text) {
				if (c >= '0' && c <= '9' && digits < 4) {
					*into[parts] = *into[parts] * 10 + (c - '0');
					++digits;
				} else if (c == '-' && digits > 0 && parts < 2) {
					++parts;
					digits = 0;
				} else {
					fine = false;
					break;
				}
			}
			fine = fine && digits > 0 && year >= 1900 && year <= 9999 && (parts < 1 || (month >= 1 && month <= 12)) && (parts < 2 || (day >= 1 && day <= 31));
		}
		if (!fine) throw Fail{t.at, "after \"" + after + "\" a year, a month or a day is expected (2025, 2025-06, 2025-06-01), not " + shown(t)};
		++at;
		if (parts == 0) {
			begins = day_start(year, 1, 1);
			ends = day_start(year + 1, 1, 1);
		} else if (parts == 1) {
			begins = day_start(year, month, 1);
			ends = day_start(year, month + 1, 1);
		} else {
			begins = day_start(year, month, day);
			ends = day_start(year, month, day + 1);
		}
	}

	// --- conditions ---
	// What a text is asked to be: "expr OP ?" with the value put by.
	std::string text_test(const std::string& expr, const std::string& how, const std::string& folded) {
		if (how == "is") {
			q.values.emplace_back(folded);
			return expr + " = ?";
		}
		if (how == "has") {
			q.values.emplace_back(folded);
			return "instr(" + expr + ", ?) > 0";
		}
		if (how == "starts") {
			q.values.emplace_back(like_text(folded) + "%");
			return expr + " LIKE ? ESCAPE '\\'";
		}
		q.values.emplace_back("%" + like_text(folded));
		return expr + " LIKE ? ESCAPE '\\'";
	}

	std::string text_condition(const TextField& field) {
		const Token& op = peek();
		std::string how;
		bool negated = false;
		if (word("is") || sign("=")) {
			++at;
			how = "is";
			if (op.kind == Token::Kind::Word && take_word("not")) negated = true;
		} else if (sign("!=")) {
			++at;
			how = "is";
			negated = true;
		} else if (word("has") || word("contains")) {
			++at;
			how = "has";
		} else if (word("starts") || word("ends")) {
			how = op.low;
			++at;
			take_word("with");
		} else {
			throw Fail{op.at, std::string("after \"") + field.name + "\" one of these is expected: is, is not, has, starts, ends; not " + shown(op)};
		}
		const std::string typed = text_value(how == "is" ? "is" : how.c_str());
		const std::string folded = fold(typed);
		std::string sql;
		if (folded.empty() && !typed.empty()) {
			// Signs only ("%", "?!"): folding leaves nothing of them, and nothing is in every text.
			// Such a text is looked for as it is written; names of genres hold none, and
			// people whose names are such signs ("!!!") are known by them.
			const auto credited = [&] { return "t.id IN (SELECT c.track FROM people p CROSS JOIN credits c ON c.person = p.id AND c.role = " + std::to_string(field.role) + " WHERE " + text_test("p.key", how, typed) + ")"; };
			sql = field.kind == TextKind::Column ? text_test(field.column, how, typed) : field.kind == TextKind::Genre ? "0" : credited();
		} else if (field.kind == TextKind::Column) {
			sql = text_test(std::string("fold(") + field.column + ")", how, folded);
		} else if (field.kind == TextKind::Genre) {
			// The tracks of the genres that fit, found once; not "is there such a genre" asked of
			// every track (which, on a hundred thousand tracks, took a minute and a half).
			sql = "t.id IN (SELECT x.track FROM genres g JOIN track_genres x ON x.genre = g.id WHERE " + text_test("g.key", how, folded) + ")";
		} else {
			// Match each name once, then use credits_person for the matching
			// people and role, even on a database without planner statistics.
			sql = "t.id IN (SELECT c.track FROM people p CROSS JOIN credits c ON c.person = p.id AND c.role = " + std::to_string(field.role) + " WHERE " + text_test("p.key", how, folded) + ")";
			// The line a track shows for them counts too: "has" finds a guest named only there.
			if (field.column) sql = "(" + sql + " OR " + text_test(std::string("fold(") + field.column + ")", how, folded) + ")";
		}
		return negated ? "NOT " + sql : sql;
	}

	std::string number_condition(const NumberField& field) {
		const Token& op = peek();
		std::string how;
		if (op.kind == Token::Kind::Sign && (op.text == "=" || op.text == "!=" || op.text == "<" || op.text == "<=" || op.text == ">" || op.text == ">=")) {
			how = op.text;
			++at;
		} else if (word("is")) {
			++at;
			how = take_word("not") ? "!=" : "=";
		} else {
			throw Fail{op.at, std::string("after \"") + field.name + "\" one of these is expected: = != < <= > >= (or \"is\", \"is not\"); not " + shown(op)};
		}
		const size_t value_at = peek().at;
		const double value = field.kind == Number::Length ? length_value() : number_value(std::string("\"") + field.name + "\"");
		std::string sql = std::string(field.column) + " " + how + " ?";
		switch (field.kind) {
		case Number::Rating:
			if (value < 0 || value > 5) throw Fail{value_at, "a rating is a number from 0 to 5 (halves count: 3.5)"};
			q.values.emplace_back((int64_t)std::llround(value * 2));
			break;
		case Number::Rate:
			q.values.emplace_back((int64_t)std::llround(value * 1000));
			break;
		case Number::Length:
			q.values.emplace_back(value);
			break;
		case Number::Year:
			q.values.emplace_back((int64_t)std::llround(value));
			// A track of no known year is of no year: only "year = 0" finds it.
			if (std::llround(value) != 0) sql = how == "!=" ? "(" + sql + " OR t.year = 0)" : "(t.year > 0 AND " + sql + ")";
			break;
		case Number::Channels:
			q.any_form = true;
			q.values.emplace_back((int64_t)std::llround(value));
			break;
		case Number::Plain:
			q.values.emplace_back((int64_t)std::llround(value));
			break;
		}
		return sql;
	}

	// "added in 30 days", "played before 2025", "added after 2025-06-01".
	std::string time_condition(bool played) {
		const std::string name = played ? "played" : "added";
		const Token& how = peek();
		if (take_word("in")) {
			take_word("the");
			take_word("last");
			const size_t count_at = peek().at;
			const double count = number_value("how long ago");
			if (count < 0 || count > 100000) throw Fail{count_at, "that is not a time to count back"};
			const Token& unit = peek();
			int64_t since = 0;
			if (word("day") || word("days")) {
				since = now - (int64_t)std::llround(count * 86400);
			} else if (word("week") || word("weeks")) {
				since = now - (int64_t)std::llround(count * 7 * 86400);
			} else if (word("month") || word("months") || word("year") || word("years")) {
				// By the calendar: a month ago is the same day of the month before.
				std::tm tm = by_the_clock(now);
				const int months = (int)std::llround(count * (unit.low[0] == 'y' ? 12 : 1));
				tm.tm_mon -= months;
				tm.tm_isdst = -1;
				since = (int64_t)std::mktime(&tm);
			} else {
				throw Fail{unit.at, "days, weeks, months or years are expected here, not " + shown(unit)};
			}
			++at;
			q.values.emplace_back(since);
			return std::string(played ? "COALESCE(t.last_played, 0)" : "t.added") + " >= ?";
		}
		if (word("before") || word("after")) {
			const bool before = how.low == "before";
			++at;
			int64_t begins = 0, ends = 0;
			date_value(how.low, begins, ends);
			q.values.emplace_back(before ? begins : ends);
			const std::string column = played ? "t.last_played" : "t.added";
			const std::string sql = column + (before ? " < ?" : " >= ?");
			return played ? "(t.last_played IS NOT NULL AND " + sql + ")" : sql;
		}
		throw Fail{how.at, "after \"" + name + "\" one of these is expected: in (30 days), before, after (a date); not " + shown(how)};
	}

	// Whether the token after "tag mood" or "in playlist" names what is wanted, or is already the
	// rule's own next word.
	bool names_something(size_t ahead) const {
		const Token& t = peek(ahead);
		if (t.kind == Token::Kind::Text) return true;
		if (t.kind != Token::Kind::Word) return false;
		return t.low != "and" && t.low != "or" && t.low != "order" && t.low != "sorted" && t.low != "limit";
	}

	// "tag mood", "tag mood is calm", "tag grouping has live".
	std::string tag_condition() {
		const Token& key_token = peek();
		if (key_token.kind != Token::Kind::Word && key_token.kind != Token::Kind::Text)
			throw Fail{key_token.at, "the name of a field of the files is expected after \"tag\" (MOOD, GROUPING)"};
		++at;
		if (key_token.text.empty()) throw Fail{key_token.at, "a field has a name"};
		std::string sql = "t.id IN (SELECT x.track FROM track_tags x WHERE x.key = ? COLLATE NOCASE";
		q.values.emplace_back(key_token.text);
		const bool has_test = word("is") || sign("=") || sign("!=") || word("has") || word("contains") || word("starts") || word("ends");
		if (!has_test) return sql + ")";
		bool negated = false;
		std::string how;
		if (word("is") || sign("=")) {
			++at;
			how = "is";
			negated = take_word("not");
		} else if (sign("!=")) {
			++at;
			how = "is";
			negated = true;
		} else if (word("has") || word("contains")) {
			++at;
			how = "has";
		} else {
			how = peek().low;
			++at;
			take_word("with");
		}
		const std::string typed = text_value(how.c_str());
		const std::string folded = fold(typed);
		sql += " AND " + (folded.empty() && !typed.empty() ? text_test("x.value", how, typed) : text_test("fold(x.value)", how, folded)) + ")";
		return negated ? "NOT " + sql : sql;
	}

	// "in Favourites", "in playlist "Road trip"".
	std::string in_playlist() {
		if (word("playlist") && names_something(1)) ++at;
		const Token& name_token = peek();
		const std::string name = text_value("in");
		const std::string folded = fold(name);
		if (folded.empty() && name.find_first_not_of(' ') == std::string::npos) throw Fail{name_token.at, "a playlist is named here"};
		if (context && context->playlist) {
			std::string rule;
			int64_t id = 0;
			const int kind = context->playlist(name, id, rule);
			if (kind == 0) throw Fail{name_token.at, "there is no playlist called \"" + name + "\""};
			if (kind == 2) return in_rule(name_token.at, name, id, rule);
			q.values.emplace_back(id);
			return "t.id IN (SELECT track FROM playlist_items WHERE playlist = ? AND track IS NOT NULL)";
		}
		q.values.emplace_back(folded);
		// The one of that name the lookup took: the listener's own before one found in a folder.
		return "t.id IN (SELECT track FROM playlist_items WHERE playlist = (SELECT id FROM playlists WHERE folded = ? ORDER BY found_path IS NOT NULL, id LIMIT 1)"
		       " AND track IS NOT NULL)";
	}

	// Playlists that keep themselves within each other's rules, at most this deep; and at most this
	// many readings of their rules in all (a rule that names one playlist many times, at each of
	// eight levels, would otherwise be read that many times to the eighth power).
	static constexpr size_t kDeepestPlaylists = 8;
	static constexpr int kMostReadings = 64;

	// What a playlist that keeps itself finds, with its order and its limit, as a statement of its
	// own inside this rule. Its values are those of its conditions, in their order (an order holds
	// none), so they go here, at the place of the statement.
	std::string in_rule(size_t place, const std::string& name, int64_t id, const std::string& rule) {
		if (std::find(within.begin(), within.end(), id) != within.end())
			throw Fail{place, "the playlist \"" + name + "\" asks, by way of its own rule, for what is in itself: that has no end"};
		if (within.size() >= kDeepestPlaylists)
			throw Fail{place, "playlists go deeper within each other's rules here than a rule may (" + std::to_string(kDeepestPlaylists) + ")"};
		if (readings && ++*readings > kMostReadings)
			throw Fail{place, "the rule reads the rules of more playlists, within each other, than a rule may (" + std::to_string(kMostReadings) + " in all)"};
		TrackQuery sub;
		Parser inner{now, sub, tokens_of(rule)};
		inner.context = context;
		inner.readings = readings;
		inner.within = within;
		inner.within.push_back(id);
		try {
			inner.rule();
		} catch (const Fail& fail) {
			throw Fail{place, "the rule of the playlist \"" + name + "\" is not one: " + fail.what};
		}
		std::string from = "FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root LEFT JOIN albums a ON a.id = t.album WHERE t.present = 1";
		if (!sub.any_form) from += " AND t.alternate = 0";
		if (!sub.where.empty()) from += " AND (" + sub.where + ")";
		std::string sql;
		if (sub.limit_seconds > 0) {
			// As many as fit into the time, from the front (Library::tracks_where): the running sum.
			sql = "t.id IN (SELECT id FROM (SELECT t.id AS id, SUM(t.seconds) OVER (ORDER BY " + sub.order + " ROWS UNBOUNDED PRECEDING) AS upto " + from + " ORDER BY " + sub.order +
			      (sub.limit_tracks > 0 ? " LIMIT " + std::to_string(sub.limit_tracks) : std::string()) + ") WHERE upto <= " + plain_number(sub.limit_seconds) + ")";
		} else if (sub.limit_tracks > 0) {
			sql = "t.id IN (SELECT t.id " + from + " ORDER BY " + sub.order + " LIMIT " + std::to_string(sub.limit_tracks) + ")";
		} else {
			sql = "t.id IN (SELECT t.id " + from + ")";
		}
		for (auto& value : sub.values) q.values.push_back(std::move(value));
		// What it holds of a disc's other form (it asks about channels) counts here too.
		q.any_form = q.any_form || sub.any_form;
		return sql;
	}

	std::string condition() {
		const Token& t = peek();
		if (t.kind != Token::Kind::Word) throw Fail{t.at, "a condition is expected here, not " + shown(t)};
		if (t.low == "added" || (t.low == "played" && (word("in", 1) || word("before", 1) || word("after", 1)))) {
			++at;
			return time_condition(t.low == "played");
		}
		if (const Flag* flag = find(kFlags, t.low)) {
			++at;
			q.any_form = q.any_form || flag->about_channels;
			return flag->sql;
		}
		if (const TextField* field = find(kTextFields, t.low)) {
			++at;
			return text_condition(*field);
		}
		if (const NumberField* field = find(kNumberFields, t.low)) {
			++at;
			return number_condition(*field);
		}
		if (t.low == "tag") {
			++at;
			return tag_condition();
		}
		if (t.low == "in") {
			++at;
			return in_playlist();
		}
		throw Fail{t.at, shown(t) + " is not something a rule can ask about. Texts: " + names_of(kTextFields) + ". Numbers: " + names_of(kNumberFields) +
		                     ". Times: added, played. Words: " + names_of(kFlags) + ". And: tag (a field of the files), in (a playlist)."};
	}

	// Brackets and "not" within each other, at most this deep: each is a call of `unary`, and a
	// rule of thousands of brackets ran the stack out (found by the fuzzer). No rule anybody
	// writes comes near; SQLite's own limit for an expression is 1000.
	static constexpr int kDeepest = 64;
	int depth = 0;

	std::string unary() {
		if (!word("not") && !sign("(")) return condition();
		if (depth >= kDeepest) throw Fail{peek().at, "brackets and \"not\" go deeper here than a rule may (" + std::to_string(kDeepest) + " within each other)"};
		++depth;
		struct Out {
			int& depth;
			~Out() { --depth; }
		} out{depth};
		if (take_word("not")) return "NOT (" + unary() + ")";
		if (sign("(")) {
			const size_t opened = peek().at;
			++at;
			std::string inside = any();
			if (!sign(")")) throw Fail{opened, "the bracket that opens here is not closed"};
			++at;
			return "(" + inside + ")";
		}
		return condition();
	}

	std::string all() {
		std::string sql = unary();
		while (take_word("and")) sql += " AND " + unary();
		return sql;
	}

	std::string any() {
		std::string sql = all();
		bool several = false;
		while (take_word("or")) {
			sql += " OR " + all();
			several = true;
		}
		return several ? "(" + sql + ")" : sql;
	}

	void order() {
		if (!take_word("by")) throw Fail{peek().at, "\"by\" is expected here, and then what to sort by"};
		for (;;) {
			const Token& t = peek();
			std::string key;
			if (t.kind == Token::Kind::Word && t.low == "random") {
				// Another order every day, the same within one: a list does not change at every look.
				// The day is written into the order (it is no value typed), so that an order holds no
				// value to bind and a rule can stand inside another one (in_playlist).
				key = "at_random(t.id, " + std::to_string(day_of(now)) + ")";
			} else if (const OrderKey* found = t.kind == Token::Kind::Word ? find(kOrderKeys, t.low) : nullptr) {
				key = found->sql;
			} else {
				throw Fail{t.at, shown(t) + " is not something to sort by. It can be: " + names_of(kOrderKeys) + ", random."};
			}
			++at;
			if (take_word("down") || take_word("desc") || take_word("descending")) key += " DESC";
			else if (take_word("up") || take_word("asc") || take_word("ascending")) key += " ASC";
			q.order += (q.order.empty() ? "" : ", ") + key;
			if (!sign(",")) break;
			++at;
		}
	}

	void limit() {
		const size_t count_at = peek().at;
		const double count = number_value("a limit");
		if (count <= 0) throw Fail{count_at, "a limit is more than nothing"};
		if (take_word("minute") || take_word("minutes")) q.limit_seconds = count * 60;
		else if (take_word("hour") || take_word("hours")) q.limit_seconds = count * 3600;
		else {
			if (!take_word("track")) take_word("tracks");
			if (count != std::floor(count) || count > 1e9) throw Fail{count_at, "a number of tracks is a whole number"};
			q.limit_tracks = (int)count;
		}
	}

	void rule() {
		const auto ends_conditions = [&] { return peek().kind == Token::Kind::End || word("order") || word("sorted") || word("limit"); };
		if (!ends_conditions()) q.where = any();
		bool ordered = false, limited = false;
		for (;;) {
			const Token& t = peek();
			if (t.kind == Token::Kind::End) break;
			if ((word("order") || word("sorted")) && !ordered) {
				++at;
				order();
				ordered = true;
			} else if (word("limit") && !limited) {
				++at;
				limit();
				limited = true;
			} else if (t.kind == Token::Kind::Sign && t.text == ")") {
				throw Fail{t.at, "this bracket closes nothing"};
			} else if (ordered || limited) {
				throw Fail{t.at, "nothing more is expected here, but there is " + shown(t)};
			} else {
				throw Fail{t.at, "between two conditions \"and\" or \"or\" is expected, not " + shown(t)};
			}
		}
		// Whatever a rule sorts by, tracks it leaves equal come in the library's order.
		q.order += (q.order.empty() ? "" : ", ") + std::string(kLibraryOrder);
	}
};

}  // namespace

int64_t at_random(int64_t id, int64_t seed) { return (int64_t)mixed(mixed((uint64_t)seed + 0x9E3779B97F4A7C15u) + (uint64_t)id); }

bool parse_query(std::string_view text, int64_t now, TrackQuery& out, QueryError* error, const RuleContext* context) {
	out = TrackQuery{};
	try {
		Parser parser{now, out, tokens_of(text)};
		parser.context = context;
		int readings = 0;
		parser.readings = &readings;
		if (context && context->self) parser.within.push_back(context->self);
		parser.rule();
		return true;
	} catch (const Fail& fail) {
		out = TrackQuery{};
		if (error) {
			error->at = fail.at;
			error->what = fail.what;
		}
		return false;
	}
}

std::string rule_text(std::string_view text) {
	std::string out = "\"";
	for (const char c : text) {
		if (c == '"' || c == '\\') out += '\\';
		out += c;
	}
	return out + "\"";
}

std::string browse_rule(const Browse& b) {
	std::vector<std::string> parts;
	if (b.kind == "dsd") parts.push_back("dsd");
	else if (b.kind == "hires") parts.push_back("pcm and lossless and (bits > 16 or rate > 48)");
	else if (b.kind == "cd") parts.push_back("pcm and lossless and bits <= 16 and rate <= 48");
	else if (b.kind == "lossless") parts.push_back("lossless");
	else if (b.kind == "lossy") parts.push_back("lossy");
	else if (b.kind.starts_with("format:") && b.kind.size() > 7) parts.push_back("format is " + rule_text(b.kind.substr(7)));
	if (b.channels == "stereo") parts.push_back("stereo");
	else if (b.channels == "multichannel") parts.push_back("multichannel");
	if (!b.genre.empty()) parts.push_back("genre is " + rule_text(b.genre));
	if (b.decade > 0) parts.push_back("year >= " + std::to_string(b.decade) + " and year <= " + std::to_string(b.decade + 9));
	// Each word somewhere among the names, in any order: "beatles abbey".
	std::string word;
	const auto take = [&] {
		if (word.empty()) return;
		const std::string w = rule_text(word);
		parts.push_back("(title has " + w + " or artist has " + w + " or albumartist has " + w + " or album has " + w + " or composer has " + w + ")");
		word.clear();
	};
	for (const char c : b.words) {
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r') take();
		else word += c;
	}
	take();
	std::string rule;
	for (const std::string& part : parts) rule += (rule.empty() ? "" : " and ") + part;
	return rule;
}

}  // namespace arietta
