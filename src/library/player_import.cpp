// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/player_import.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <system_error>
#include <unordered_map>

#include "library/db.h"

namespace arietta {
namespace fs = std::filesystem;

namespace {

// --- Text ------------------------------------------------------------------------------------------

int hex_digit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

std::string percent_decoded(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '%' && i + 2 < s.size()) {
			const int a = hex_digit(s[i + 1]), b = hex_digit(s[i + 2]);
			if (a >= 0 && b >= 0) {
				out += (char)(a * 16 + b);
				i += 2;
				continue;
			}
		}
		out += s[i];
	}
	return out;
}

void put_utf8(std::string& out, uint32_t c) {
	if (c == 0 || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
	if (c < 0x80) {
		out += (char)c;
	} else if (c < 0x800) {
		out += (char)(0xC0 | (c >> 6));
		out += (char)(0x80 | (c & 0x3F));
	} else if (c < 0x10000) {
		out += (char)(0xE0 | (c >> 12));
		out += (char)(0x80 | ((c >> 6) & 0x3F));
		out += (char)(0x80 | (c & 0x3F));
	} else {
		out += (char)(0xF0 | (c >> 18));
		out += (char)(0x80 | ((c >> 12) & 0x3F));
		out += (char)(0x80 | ((c >> 6) & 0x3F));
		out += (char)(0x80 | (c & 0x3F));
	}
}

// "&amp;", "&#233;" and the like, read as what they stand for.
std::string unescaped(std::string_view s) {
	if (s.find('&') == std::string_view::npos) return std::string(s);
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] != '&') {
			out += s[i];
			continue;
		}
		const size_t end = s.find(';', i);
		if (end == std::string_view::npos || end - i > 10) {
			out += s[i];
			continue;
		}
		const std::string_view name = s.substr(i + 1, end - i - 1);
		if (name == "amp") out += '&';
		else if (name == "lt") out += '<';
		else if (name == "gt") out += '>';
		else if (name == "quot") out += '"';
		else if (name == "apos") out += '\'';
		else if (name.size() > 1 && name[0] == '#') {
			uint32_t c = 0;
			const bool hex = name[1] == 'x' || name[1] == 'X';
			bool good = name.size() > (hex ? 2u : 1u);
			for (size_t k = hex ? 2 : 1; k < name.size() && good; ++k) {
				const int d = hex ? hex_digit(name[k]) : (name[k] >= '0' && name[k] <= '9' ? name[k] - '0' : -1);
				if (d < 0 || c > 0x10FFFF) good = false;
				else c = c * (hex ? 16 : 10) + (uint32_t)d;
			}
			if (!good) {
				out += s[i];
				continue;
			}
			put_utf8(out, c);
		} else {
			out += s[i];
			continue;
		}
		i = end;
	}
	return out;
}

int64_t number(std::string_view s, int64_t otherwise = 0) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) s.remove_prefix(1);
	bool negative = false;
	if (!s.empty() && (s.front() == '-' || s.front() == '+')) {
		negative = s.front() == '-';
		s.remove_prefix(1);
	}
	if (s.empty() || s.front() < '0' || s.front() > '9') return otherwise;
	int64_t n = 0;
	for (const char c : s) {
		if (c < '0' || c > '9') break;
		if (n > (INT64_MAX - 9) / 10) return otherwise;
		n = n * 10 + (c - '0');
	}
	return negative ? -n : n;
}

int clamp_count(int64_t n) { return (int)std::clamp<int64_t>(n, 0, 1000000); }
int clamp_rating(long n) { return (int)std::clamp<long>(n, 0, 10); }
int64_t clamp_time(int64_t t) { return t > 0 && t < 32503680000 ? t : 0; }     // before the year 3000

// "2020-01-02T03:04:05Z" (iTunes) or "2020-01-02 03:04:05" (Kodi, the clock of the computer).
int64_t time_of(std::string_view s, bool utc) {
	if (s.size() < 19) return 0;
	std::tm t{};
	const auto two = [&](size_t at) { return (int)number(s.substr(at, 2), -1); };
	t.tm_year = (int)number(s.substr(0, 4), -1) - 1900;
	t.tm_mon = two(5) - 1;
	t.tm_mday = two(8);
	t.tm_hour = two(11);
	t.tm_min = two(14);
	t.tm_sec = two(17);
	if (t.tm_year < 70 || t.tm_mon < 0 || t.tm_mon > 11 || t.tm_mday < 1 || t.tm_mday > 31 || t.tm_hour < 0 || t.tm_hour > 23 || t.tm_min < 0 ||
	    t.tm_min > 59 || t.tm_sec < 0 || t.tm_sec > 60)
		return 0;
	t.tm_isdst = -1;
#ifdef _WIN32
	const int64_t at = utc ? (int64_t)_mkgmtime(&t) : (int64_t)std::mktime(&t);
#else
	const int64_t at = utc ? (int64_t)timegm(&t) : (int64_t)std::mktime(&t);
#endif
	return clamp_time(at);
}

// --- A reader of XML that goes through it once ---------------------------------------------------
// Elements, their attributes and the text between them, as they come; what is not well formed
// ends the document (never a fault). Prefixes before a colon are dropped from names.
class XmlPull {
public:
	enum Kind { Start, End, Text, Done };
	explicit XmlPull(std::string_view doc) : d_(doc) {}

	Kind next() {
		if (pending_end_) {
			pending_end_ = false;
			--depth_;
			return End;
		}
		while (at_ < d_.size()) {
			if (d_[at_] != '<') {
				const size_t end = std::min(d_.find('<', at_), d_.size());
				text_ = unescaped(d_.substr(at_, end - at_));
				at_ = end;
				return Text;
			}
			if (starts("<?")) {
				if (!skip_past("?>")) return done();
			} else if (starts("<!--")) {
				if (!skip_past("-->")) return done();
			} else if (starts("<![CDATA[")) {
				const size_t end = d_.find("]]>", at_ + 9);
				if (end == std::string_view::npos) return done();
				text_ = std::string(d_.substr(at_ + 9, end - at_ - 9));
				at_ = end + 3;
				return Text;
			} else if (starts("<!")) {
				// A DOCTYPE, perhaps with declarations in brackets.
				int brackets = 0;
				size_t i = at_ + 2;
				for (; i < d_.size(); ++i) {
					if (d_[i] == '[') ++brackets;
					else if (d_[i] == ']') --brackets;
					else if (d_[i] == '>' && brackets <= 0) break;
				}
				if (i >= d_.size()) return done();
				at_ = i + 1;
			} else if (starts("</")) {
				const size_t end = d_.find('>', at_);
				if (end == std::string_view::npos || depth_ == 0) return done();
				name_ = local(trimmed(d_.substr(at_ + 2, end - at_ - 2)));
				at_ = end + 1;
				--depth_;
				return End;
			} else {
				return start_tag() ? Start : done();
			}
		}
		return done();
	}

	std::string_view name() const { return name_; }
	const std::string& text() const { return text_; }
	int depth() const { return depth_; }          // of the element just begun, counted from 1
	std::string attribute(std::string_view name) const {
		for (const auto& [key, value] : attributes_)
			if (key == name) return value;
		return {};
	}

private:
	bool starts(std::string_view s) const { return d_.substr(at_, s.size()) == s; }
	bool skip_past(std::string_view s) {
		const size_t end = d_.find(s, at_);
		if (end == std::string_view::npos) return false;
		at_ = end + s.size();
		return true;
	}
	Kind done() {
		at_ = d_.size();
		return Done;
	}
	static std::string_view trimmed(std::string_view s) {
		while (!s.empty() && std::isspace((unsigned char)s.front())) s.remove_prefix(1);
		while (!s.empty() && std::isspace((unsigned char)s.back())) s.remove_suffix(1);
		return s;
	}
	static std::string_view local(std::string_view s) {
		const size_t colon = s.find(':');
		return colon == std::string_view::npos ? s : s.substr(colon + 1);
	}
	bool start_tag() {
		if (depth_ >= kDeepest) return false;
		size_t i = at_ + 1;
		const size_t from = i;
		while (i < d_.size() && !std::isspace((unsigned char)d_[i]) && d_[i] != '>' && d_[i] != '/') ++i;
		if (i == from || i >= d_.size()) return false;
		name_ = local(d_.substr(from, i - from));
		attributes_.clear();
		for (;;) {
			while (i < d_.size() && std::isspace((unsigned char)d_[i])) ++i;
			if (i >= d_.size()) return false;
			if (d_[i] == '>') {
				at_ = i + 1;
				++depth_;
				return true;
			}
			if (d_[i] == '/') {
				if (i + 1 >= d_.size() || d_[i + 1] != '>') return false;
				at_ = i + 2;
				++depth_;
				pending_end_ = true;
				return true;
			}
			const size_t key_from = i;
			while (i < d_.size() && d_[i] != '=' && d_[i] != '>' && d_[i] != '/' && !std::isspace((unsigned char)d_[i])) ++i;
			const std::string_view key = d_.substr(key_from, i - key_from);
			while (i < d_.size() && std::isspace((unsigned char)d_[i])) ++i;
			if (i >= d_.size() || d_[i] != '=') return false;
			++i;
			while (i < d_.size() && std::isspace((unsigned char)d_[i])) ++i;
			if (i >= d_.size() || (d_[i] != '"' && d_[i] != '\'')) return false;
			const char quote = d_[i++];
			const size_t end = d_.find(quote, i);
			if (end == std::string_view::npos) return false;
			if (attributes_.size() < 32) attributes_.emplace_back(std::string(local(key)), unescaped(d_.substr(i, end - i)));
			i = end + 1;
		}
	}

	static constexpr int kDeepest = 64;
	std::string_view d_;
	size_t at_ = 0;
	int depth_ = 0;
	bool pending_end_ = false;
	std::string_view name_;
	std::string text_;
	std::vector<std::pair<std::string, std::string>> attributes_;
};

// The text inside the element just begun, to its end (elements inside it add their text).
std::string text_inside(XmlPull& x) {
	std::string text;
	const int depth = x.depth();
	for (;;) {
		const XmlPull::Kind k = x.next();
		if (k == XmlPull::Done) return text;
		if (k == XmlPull::Text) text += x.text();
		if (k == XmlPull::End && x.depth() < depth) return text;
	}
}

// Passes over the rest of the element just begun.
void skip_element(XmlPull& x) {
	const int depth = x.depth();
	for (;;) {
		const XmlPull::Kind k = x.next();
		if (k == XmlPull::Done || (k == XmlPull::End && x.depth() < depth)) return;
	}
}

// --- Files -----------------------------------------------------------------------------------------

std::string read_file(const fs::path& path, size_t most) {
	std::ifstream in(path, std::ios::binary);
	if (!in) throw ImportError("cannot be opened: " + (path).generic_string());
	std::error_code ec;
	const auto size = fs::file_size(path, ec);
	if (!ec && size > most) throw ImportError("too large to be a player's record: " + (path).generic_string());
	std::string data;
	data.resize(ec ? 0 : (size_t)size);
	if (!data.empty()) in.read(data.data(), (std::streamsize)data.size());
	data.resize((size_t)in.gcount());
	return data;
}

// A folder of its own for copies, gone with this.
struct Scratch {
	fs::path dir;
	Scratch() {
		std::random_device random;
		for (int tries = 0; tries < 20 && dir.empty(); ++tries) {
			const fs::path d = fs::temp_directory_path() / ("arietta-import-" + std::to_string(random()));
			std::error_code ec;
			if (fs::create_directory(d, ec)) dir = d;
		}
		if (dir.empty()) throw ImportError("no folder for a copy could be made");
	}
	~Scratch() {
		std::error_code ec;
		fs::remove_all(dir, ec);
	}
};

// A copy of a database (and of what it has not yet written into itself) to read without
// touching the player's own file.
std::unique_ptr<Db> copied_database(const fs::path& file, Scratch& scratch) {
	std::error_code ec;
	const fs::path copy = scratch.dir / "record.db";
	if (!fs::copy_file(file, copy, fs::copy_options::overwrite_existing, ec)) throw ImportError("cannot be read: " + (file).generic_string());
	fs::path wal = file;
	wal += "-wal";
	if (fs::exists(wal, ec)) {
		fs::path wal_copy = copy;
		wal_copy += "-wal";
		fs::copy_file(wal, wal_copy, fs::copy_options::overwrite_existing, ec);
	}
	try {
		auto db = std::make_unique<Db>((copy).generic_string());
		db->exec("PRAGMA query_only = 1");
		return db;
	} catch (const DbError&) {
		throw ImportError("not a database that can be read: " + (file).generic_string());
	}
}

std::set<std::string> tables_of(Db& db) {
	std::set<std::string> names;
	try {
		Statement s = db.prepare("SELECT name FROM sqlite_master WHERE type = 'table'");
		while (s.step()) names.insert(s.text(0));
	} catch (const DbError&) {
		throw ImportError("not a database that can be read");
	}
	return names;
}

std::set<std::string> columns_of(Db& db, const std::string& table) {
	std::set<std::string> names;
	Statement s = db.prepare("PRAGMA table_info(" + table + ")");
	while (s.step()) names.insert(s.text(1));
	return names;
}

// --- Strawberry and Clementine ---------------------------------------------------------------------

// Both keep a rating as a fraction of five stars (0.2 a star, -1 for none), in a column
// declared INTEGER by Strawberry, which SQLite keeps as the fraction all the same.
int rating_of_fraction(double r) {
	if (!(r > 0)) return 0;
	if (r <= 1.0) return clamp_rating(std::lround(r * 10));
	return clamp_rating(std::lround(r));
}

PlayerRecord read_clementine_kind(Db& db, PlayerRecord record) {
	const std::set<std::string> song = columns_of(db, "songs");
	const std::string url = song.count("url") ? "url" : song.count("filename") ? "filename" : "";
	if (url.empty()) throw ImportError("its songs name no files");
	const auto col = [&](const char* name, const char* otherwise) { return song.count(name) ? std::string(name) : std::string(otherwise); };
	std::string sql = "SELECT ROWID, " + url + ", " + col("title", "''") + ", " + col("artist", "''") + ", " + col("album", "''") + ", " +
	                  col("rating", "-1") + ", " + col("playcount", "0") + ", " + col("skipcount", "0") + ", " + col("lastplayed", "-1") + " FROM songs";
	if (song.count("unavailable")) sql += " WHERE unavailable = 0";
	std::unordered_map<int64_t, std::string> paths;
	Statement s = db.prepare(sql);
	while (s.step()) {
		ImportedTrack t;
		t.path = path_of_url(s.text(1));
		if (t.path.empty()) {
			++record.left_out;
			continue;
		}
		t.title = s.text(2);
		t.artist = s.text(3);
		t.album = s.text(4);
		t.rating = rating_of_fraction(s.real(5));
		t.plays = clamp_count(s.integer(6));
		t.skips = clamp_count(s.integer(7));
		t.last_played = clamp_time(s.integer(8));
		paths[s.integer(0)] = t.path;
		record.tracks.push_back(std::move(t));
	}
	// Playlists: an entry is a song of the collection (by its row) or a file of its own.
	const std::set<std::string> tables = tables_of(db);
	if (!tables.count("playlists") || !tables.count("playlist_items")) return record;
	const std::set<std::string> list = columns_of(db, "playlists"), item = columns_of(db, "playlist_items");
	if (!list.count("name") || !item.count("playlist")) return record;
	const std::string ref = item.count("collection_id") ? "collection_id" : item.count("library_id") ? "library_id" : "NULL";
	const auto icol = [&](const char* name) { return item.count(name) ? std::string(name) : std::string("''"); };
	std::string lists_sql = "SELECT ROWID, name FROM playlists";
	if (list.count("special_type")) lists_sql += " WHERE special_type IS NULL OR special_type = ''";
	lists_sql += " ORDER BY ROWID";
	Statement lists = db.prepare(lists_sql);
	while (lists.step()) {
		ImportedPlaylist p;
		p.name = lists.text(1);
		if (p.name.empty()) continue;
		Statement items = db.prepare("SELECT " + ref + ", " + icol("url") + ", " + icol("title") + ", " + icol("artist") + ", " + icol("album") +
		                             " FROM playlist_items WHERE playlist = ? ORDER BY ROWID");
		items.bind(1, lists.integer(0));
		while (items.step()) {
			// The entry's own address where it has one; else the song of the collection it names
			// (by its row, which is how both players keep the songs of their collections).
			ImportedTrack e;
			e.path = path_of_url(items.text(1));
			if (e.path.empty() && !items.is_null(0))
				if (const auto known = paths.find(items.integer(0)); known != paths.end()) e.path = known->second;
			if (e.path.empty()) {
				++record.left_out;
				continue;
			}
			e.title = items.text(2);
			e.artist = items.text(3);
			e.album = items.text(4);
			p.entries.push_back(std::move(e));
		}
		record.playlists.push_back(std::move(p));
	}
	return record;
}

// --- Kodi -------------------------------------------------------------------------------------------

PlayerRecord read_kodi(Db& db, PlayerRecord record) {
	const std::set<std::string> song = columns_of(db, "song");
	if (!song.count("strFileName") || !song.count("idPath")) throw ImportError("its songs name no files");
	const auto col = [&](const char* name, const char* otherwise) { return song.count(name) ? "s." + std::string(name) : std::string(otherwise); };
	// The listener's own rating is "userrating" (0 to 10); "rating" is what the file's tags said.
	const std::string artist = song.count("strArtistDisp") ? "s.strArtistDisp" : song.count("strArtists") ? "s.strArtists" : "''";
	Statement s = db.prepare("SELECT p.strPath, s.strFileName, " + col("strTitle", "''") + ", " + artist + ", " + col("userrating", "0") + ", " +
	                         col("iTimesPlayed", "0") + ", " + col("lastplayed", "''") + " FROM song s JOIN path p ON p.idPath = s.idPath");
	while (s.step()) {
		std::string folder = s.text(0);
		std::string name = s.text(1);
		ImportedTrack t;
		t.path = path_of_url(folder + name);
		if (t.path.empty()) {
			++record.left_out;
			continue;
		}
		t.title = s.text(2);
		t.artist = s.text(3);
		t.rating = clamp_rating(s.integer(4));
		t.plays = clamp_count(s.integer(5));
		t.last_played = time_of(s.text(6), false);
		record.tracks.push_back(std::move(t));
	}
	return record;
}

// --- MPD's stickers ---------------------------------------------------------------------------------
// Clients keep "rating" (0 to 10: ncmpcpp, Cantata, myMPD) and myMPD "playCount", "skipCount"
// and "lastPlayed". Places are inside MPD's music folder.

PlayerRecord read_mpd(Db& db, PlayerRecord record) {
	std::map<std::string, ImportedTrack> songs;
	Statement s = db.prepare("SELECT uri, name, value FROM sticker WHERE type = 'song'");
	while (s.step()) {
		const std::string uri = s.text(0), name = s.text(1), value = s.text(2);
		if (uri.empty() || uri.find("://") != std::string::npos) continue;
		ImportedTrack& t = songs[uri];
		t.path = path_of_url(uri);
		if (name == "rating") t.rating = clamp_rating((long)number(value));
		else if (name == "playCount") t.plays = clamp_count(number(value));
		else if (name == "skipCount") t.skips = clamp_count(number(value));
		else if (name == "lastPlayed") t.last_played = clamp_time(number(value));
	}
	for (auto& [uri, t] : songs)
		if (t.rating || t.plays || t.skips || t.last_played) record.tracks.push_back(std::move(t));
	return record;
}

PlayerRecord database_record(const fs::path& file) {
	Scratch scratch;
	std::unique_ptr<Db> db = copied_database(file, scratch);
	PlayerRecord record;
	record.file = (file).generic_string();
	try {
		const std::set<std::string> tables = tables_of(*db);
		if (tables.count("songs")) {
			const std::set<std::string> song = columns_of(*db, "songs");
			const bool strawberry = song.count("url") != 0;
			record.kind = strawberry ? "strawberry" : "clementine";
			record.name = strawberry ? "Strawberry" : "Clementine";
			return read_clementine_kind(*db, std::move(record));
		}
		if (tables.count("song") && tables.count("path")) {
			record.kind = "kodi";
			record.name = "Kodi";
			return read_kodi(*db, std::move(record));
		}
		if (tables.count("sticker")) {
			record.kind = "mpd";
			record.name = "MPD";
			return read_mpd(*db, std::move(record));
		}
	} catch (const DbError& e) {
		throw ImportError(std::string("its record could not be read: ") + e.what());
	}
	throw ImportError("not the record of a player Arietta knows: " + (file).generic_string());
}

// --- iTunes' list -------------------------------------------------------------------------------------
// A property list: <dict> of <key> and a value each, <array>, <string>, <integer>, <date>,
// <true/>, <false/> and others. The tracks and playlists are taken one by one as they come, so a
// list of a hundred thousand tracks is never held as a whole.

struct Plist {
	std::string text;                                      // a value that is no dict and no array
	// A dict's keys beside its values, or an array's items in `values`. (Not a vector of pairs:
	// a pair of a type that is not complete yet is refused by some compilers.)
	std::vector<std::string> keys;
	std::vector<Plist> values;
	bool is_true() const { return text == "true"; }
	const Plist* at(std::string_view key) const {
		for (size_t i = 0; i < keys.size() && i < values.size(); ++i)
			if (keys[i] == key) return &values[i];
		return nullptr;
	}
	std::string value(std::string_view key) const {
		const Plist* v = at(key);
		return v ? v->text : std::string();
	}
};

// The value whose element was just begun, read whole (a track's or a playlist's dict: small).
Plist read_value(XmlPull& x, int budget = 1 << 20) {
	Plist v;
	const std::string name(x.name());
	if (name == "true" || name == "false") {
		v.text = name;
		skip_element(x);
		return v;
	}
	if (name != "dict" && name != "array") {
		v.text = text_inside(x);
		return v;
	}
	const int depth = x.depth();
	std::string key;
	for (;;) {
		const XmlPull::Kind k = x.next();
		if (k == XmlPull::Done || (k == XmlPull::End && x.depth() < depth)) return v;
		if (k != XmlPull::Start) continue;
		if (--budget <= 0) {
			skip_element(x);
			continue;
		}
		if (name == "dict" && x.name() == "key") {
			key = text_inside(x);
			continue;
		}
		Plist item = read_value(x, budget);
		if (name == "dict") v.keys.push_back(std::move(key));
		v.values.push_back(std::move(item));
		key.clear();
	}
}

ImportedTrack itunes_track(const Plist& t) {
	ImportedTrack out;
	out.path = path_of_url(t.value("Location"));
	out.title = t.value("Name");
	out.artist = t.value("Artist");
	out.album = t.value("Album");
	// "Rating Computed": the album's rating shown for the track, not one given to it.
	const Plist* computed = t.at("Rating Computed");
	if (!(computed && computed->is_true())) out.rating = clamp_rating(std::lround((double)number(t.value("Rating")) / 10.0));
	out.plays = clamp_count(number(t.value("Play Count")));
	out.skips = clamp_count(number(t.value("Skip Count")));
	out.last_played = time_of(t.value("Play Date UTC"), true);
	return out;
}

}  // namespace

std::string path_of_url(std::string_view url) {
	if (url.empty()) return {};
	std::string_view rest = url;
	const size_t scheme_end = url.find("://");
	if (scheme_end != std::string_view::npos && scheme_end < 12) {
		std::string scheme(url.substr(0, scheme_end));
		std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return (char)std::tolower(c); });
		if (scheme == "file") {
			rest = url.substr(scheme_end + 3);
			if (rest.substr(0, 9) == "localhost") rest.remove_prefix(9);
			std::string path = percent_decoded(rest);
			// "/C:/Music": a Windows drive.
			if (path.size() >= 3 && path[0] == '/' && std::isalpha((unsigned char)path[1]) && path[2] == ':') path.erase(0, 1);
			if (path.empty() || (path[0] != '/' && !(path.size() >= 2 && path[1] == ':'))) return {};
			std::replace(path.begin(), path.end(), '\\', '/');
			return path;
		}
		// Shares of other computers (Kodi's): kept as they are named, for the matching by the
		// end of the path. Anything else is a stream or a place inside a program.
		if (scheme == "smb" || scheme == "nfs" || scheme == "sftp" || scheme == "ftp" || scheme == "dav" || scheme == "davs") {
			std::string path = percent_decoded(url);
			std::replace(path.begin(), path.end(), '\\', '/');
			return path;
		}
		return {};
	}
	std::string path(url);
	std::replace(path.begin(), path.end(), '\\', '/');
	return path;
}

PlayerRecord parse_rhythmdb(std::string_view songs_xml, std::string_view playlists_xml) {
	PlayerRecord record;
	record.kind = "rhythmbox";
	record.name = "Rhythmbox";
	XmlPull x(songs_xml);
	for (XmlPull::Kind k = x.next(); k != XmlPull::Done; k = x.next()) {
		if (k != XmlPull::Start || x.name() != "entry") continue;
		if (x.attribute("type") != "song") {
			if (!x.attribute("type").empty()) ++record.left_out;
			skip_element(x);
			continue;
		}
		ImportedTrack t;
		const int depth = x.depth();
		for (XmlPull::Kind e = x.next(); e != XmlPull::Done && !(e == XmlPull::End && x.depth() < depth); e = x.next()) {
			if (e != XmlPull::Start) continue;
			const std::string field(x.name());
			const std::string value = text_inside(x);
			if (field == "location") t.path = path_of_url(value);
			else if (field == "title") t.title = value;
			else if (field == "artist") t.artist = value;
			else if (field == "album") t.album = value;
			else if (field == "rating") t.rating = clamp_rating((long)std::clamp<int64_t>(number(value), 0, 5) * 2);
			else if (field == "play-count") t.plays = clamp_count(number(value));
			else if (field == "last-played") t.last_played = clamp_time(number(value));
		}
		if (t.path.empty()) ++record.left_out;
		else record.tracks.push_back(std::move(t));
	}
	XmlPull p(playlists_xml);
	for (XmlPull::Kind k = p.next(); k != XmlPull::Done; k = p.next()) {
		if (k != XmlPull::Start || p.name() != "playlist") continue;
		// "automatic" lists are rules of Rhythmbox's own, and the queue is no list.
		if (p.attribute("type") != "static" || p.attribute("name").empty()) {
			skip_element(p);
			continue;
		}
		ImportedPlaylist list;
		list.name = p.attribute("name");
		const int depth = p.depth();
		for (XmlPull::Kind e = p.next(); e != XmlPull::Done && !(e == XmlPull::End && p.depth() < depth); e = p.next()) {
			if (e != XmlPull::Start) continue;
			if (p.name() != "location") {
				skip_element(p);
				continue;
			}
			ImportedTrack entry;
			entry.path = path_of_url(text_inside(p));
			if (entry.path.empty()) ++record.left_out;
			else list.entries.push_back(std::move(entry));
		}
		record.playlists.push_back(std::move(list));
	}
	return record;
}

PlayerRecord parse_itunes_xml(std::string_view plist) {
	PlayerRecord record;
	record.kind = "itunes";
	record.name = "iTunes";
	std::unordered_map<std::string, size_t> by_id;
	XmlPull x(plist);
	// To the outermost dict.
	XmlPull::Kind k = x.next();
	while (k != XmlPull::Done && !(k == XmlPull::Start && x.name() == "dict")) k = x.next();
	if (k == XmlPull::Done) return record;
	const int top = x.depth();
	std::string key;
	for (k = x.next(); k != XmlPull::Done && !(k == XmlPull::End && x.depth() < top); k = x.next()) {
		if (k != XmlPull::Start) continue;
		if (x.name() == "key") {
			key = text_inside(x);
			continue;
		}
		if (key == "Application Version" || key == "Features") {
			skip_element(x);
		} else if (key == "Tracks" && x.name() == "dict") {
			const int depth = x.depth();
			std::string id;
			for (XmlPull::Kind e = x.next(); e != XmlPull::Done && !(e == XmlPull::End && x.depth() < depth); e = x.next()) {
				if (e != XmlPull::Start) continue;
				if (x.name() == "key") {
					id = text_inside(x);
					continue;
				}
				const Plist t = read_value(x);
				ImportedTrack track = itunes_track(t);
				if (track.path.empty()) {
					++record.left_out;
					continue;
				}
				by_id[t.value("Track ID").empty() ? id : t.value("Track ID")] = record.tracks.size();
				record.tracks.push_back(std::move(track));
			}
		} else if (key == "Playlists" && x.name() == "array") {
			const int depth = x.depth();
			for (XmlPull::Kind e = x.next(); e != XmlPull::Done && !(e == XmlPull::End && x.depth() < depth); e = x.next()) {
				if (e != XmlPull::Start) continue;
				const Plist p = read_value(x);
				// The whole library, the lists iTunes keeps of its own kinds (music, films,
				// podcasts), lists by a rule, and folders of lists are no playlists of the listener's.
				const auto yes = [&](std::string_view k) {
					const Plist* v = p.at(k);
					return v && v->is_true();
				};
				if (yes("Master") || yes("Folder") || p.at("Distinguished Kind") || p.at("Smart Info") || p.at("Smart Criteria") || p.value("Name").empty()) continue;
				const Plist* visible = p.at("Visible");
				if (visible && visible->text == "false") continue;
				ImportedPlaylist list;
				list.name = p.value("Name");
				if (const Plist* items = p.at("Playlist Items"))
					for (const Plist& item : items->values)
						if (const auto known = by_id.find(item.value("Track ID")); known != by_id.end()) {
							const ImportedTrack& t = record.tracks[known->second];
							ImportedTrack entry;
							entry.path = t.path;
							entry.title = t.title;
							entry.artist = t.artist;
							entry.album = t.album;
							list.entries.push_back(std::move(entry));
						}
				record.playlists.push_back(std::move(list));
			}
		} else {
			skip_element(x);
		}
		key.clear();
	}
	return record;
}

PlayerRecord read_player(const std::string& file) {
	const fs::path path = fs::path(file);
	std::error_code ec;
	if (!fs::is_regular_file(path, ec)) throw ImportError("is not there: " + file);
	std::string head;
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) throw ImportError("cannot be opened: " + file);
		head.resize(4096);
		in.read(head.data(), (std::streamsize)head.size());
		head.resize((size_t)in.gcount());
	}
	if (head.compare(0, 16, std::string("SQLite format 3\0", 16)) == 0) return database_record(path);
	if (head.find("<rhythmdb") != std::string::npos) {
		const std::string songs = read_file(path, (size_t)1 << 30);
		std::string lists;
		const fs::path beside = path.parent_path() / "playlists.xml";
		if (fs::is_regular_file(beside, ec)) lists = read_file(beside, (size_t)1 << 28);
		PlayerRecord record = parse_rhythmdb(songs, lists);
		record.file = file;
		return record;
	}
	if (head.find("<plist") != std::string::npos || head.find("<!DOCTYPE plist") != std::string::npos) {
		PlayerRecord record = parse_itunes_xml(read_file(path, (size_t)1 << 30));
		record.file = file;
		// MusicBee writes the same list for programs that read iTunes' (where it is asked to).
		if (path.parent_path().filename().generic_string() == "MusicBee") {
			record.kind = "musicbee";
			record.name = "MusicBee";
		}
		return record;
	}
	throw ImportError("not the record of a player Arietta knows: " + file);
}

std::string home_folder() {
	if (const char* home = std::getenv("HOME"); home && *home) return std::string(home);
#ifdef _WIN32
	if (const char* profile = std::getenv("USERPROFILE"); profile && *profile) {
		std::string h = profile;
		std::replace(h.begin(), h.end(), '\\', '/');
		return h;
	}
#endif
	return {};
}

std::vector<PlayerSource> find_players(const std::string& home, bool xdg) {
	const auto env = [xdg](const char* name) {
		const char* v = xdg ? std::getenv(name) : nullptr;
		return v && *v ? std::string(v) : std::string();
	};
	const std::string data = !env("XDG_DATA_HOME").empty() ? env("XDG_DATA_HOME") : home + "/.local/share";
	const std::string config = !env("XDG_CONFIG_HOME").empty() ? env("XDG_CONFIG_HOME") : home + "/.config";
	const std::string flatpak = home + "/.var/app/";
	std::vector<PlayerSource> candidates = {
		{"strawberry", "Strawberry", data + "/strawberry/strawberry/strawberry.db"},
		{"strawberry", "Strawberry (Flatpak)", flatpak + "org.strawberrymusicplayer.strawberry/data/strawberry/strawberry/strawberry.db"},
		{"clementine", "Clementine", config + "/Clementine/clementine.db"},
		{"clementine", "Clementine (Flatpak)", flatpak + "org.clementine_player.Clementine/config/Clementine/clementine.db"},
		{"rhythmbox", "Rhythmbox", data + "/rhythmbox/rhythmdb.xml"},
		{"rhythmbox", "Rhythmbox (Flatpak)", flatpak + "org.gnome.Rhythmbox3/data/rhythmbox/rhythmdb.xml"},
		{"mpd", "MPD", data + "/mpd/sticker.sql"},
		{"mpd", "MPD", config + "/mpd/sticker.sql"},
		{"mpd", "MPD", home + "/.mpd/sticker.sql"},
		{"itunes", "iTunes", home + "/Music/iTunes/iTunes Music Library.xml"},
		{"itunes", "iTunes", home + "/Music/iTunes/iTunes Library.xml"},
		{"musicbee", "MusicBee", home + "/Music/MusicBee/iTunes Music Library.xml"},
	};
	std::vector<std::pair<std::string, std::string>> kodi = {{"Kodi", home + "/.kodi/userdata/Database"},
	                                                         {"Kodi (Flatpak)", flatpak + "tv.kodi.Kodi/data/userdata/Database"}};
#ifdef _WIN32
	const auto windows_folder = [&](const char* name) {
		std::string f = env(name);
		std::replace(f.begin(), f.end(), '\\', '/');
		return f;
	};
	if (const std::string local = windows_folder("LOCALAPPDATA"); !local.empty())
		candidates.push_back({"strawberry", "Strawberry", local + "/strawberry/strawberry/strawberry.db"});
	if (const std::string roaming = windows_folder("APPDATA"); !roaming.empty()) kodi.emplace_back("Kodi", roaming + "/Kodi/userdata/Database");
#endif
	// Kodi numbers its database by the version of its layout: the highest is the one in use.
	for (const auto& [name, folder] : kodi) {
		std::error_code ec;
		std::string best;
		int highest = -1;
		for (fs::directory_iterator it(fs::path(folder), ec), end; !ec && it != end; it.increment(ec)) {
			const std::string n = it->path().filename().generic_string();
			if (n.size() > 10 && n.compare(0, 7, "MyMusic") == 0 && n.compare(n.size() - 3, 3, ".db") == 0) {
				const int version = (int)number(n.substr(7), -1);
				if (version > highest) {
					highest = version;
					best = (it->path()).generic_string();
				}
			}
		}
		if (!best.empty()) candidates.push_back({"kodi", name, best});
	}
	std::vector<PlayerSource> found;
	std::set<std::string> seen;
	for (const PlayerSource& c : candidates) {
		std::error_code ec;
		if (fs::is_regular_file(fs::path(c.file), ec) && seen.insert(c.file).second) found.push_back(c);
	}
	return found;
}

}  // namespace arietta
