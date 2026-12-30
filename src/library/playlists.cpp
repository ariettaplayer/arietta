// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The playlists of the library (see library.h).
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>

#include "engine/m3u.h"
#include "engine/path_text.h"
#include "library/library.h"
#include "library/text.h"

namespace arietta {

namespace {

std::string one_line(std::string name) {
	for (char& c : name)
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	while (!name.empty() && name.front() == ' ') name.erase(name.begin());
	while (!name.empty() && name.back() == ' ') name.pop_back();
	return name;
}

}  // namespace

int64_t Library::find_playlist(const std::string& name, bool own_only, int64_t* nearest) {
	if (nearest) *nearest = 0;
	// Names that differ in signs are two ("C" and "C#"); asked for by a name nobody has as written, it
	// is the one that differs from it in signs alone.
	Statement s = db_.prepare(own_only ? "SELECT id, name FROM playlists WHERE folded = ? AND found_path IS NULL ORDER BY id"
	                                   : "SELECT id, name FROM playlists WHERE folded = ? ORDER BY found_path IS NOT NULL, id");
	const std::string wanted = one_line(name), key = fold_keeping_signs(wanted);
	s.bind(1, fold(wanted));
	int64_t near = 0;
	while (s.step()) {
		if (fold_keeping_signs(s.text(1)) == key) return s.integer(0);
		if (near == 0) near = s.integer(0);
	}
	if (nearest) *nearest = near;
	return own_only || nearest ? 0 : near;
}

int64_t Library::add_playlist(const std::string& wanted) {
	Together change(*this);
	std::string base = one_line(wanted);
	if (base.empty()) base = "Playlist";
	std::string name = base;
	// Among the listener's own: one found in a folder may have any name (several "playlist").
	for (int n = 2; find_playlist(name, true) != 0; ++n) name = base + " " + std::to_string(n);
	const int64_t id = next_number("playlist");
	db_.prepare("INSERT INTO playlists (id, name, folded, created, changed) VALUES (?, ?, ?, ?, ?)").bind(1, id).bind(2, name).bind(3, fold(name)).bind(4, now()).bind(5, now()).run();
	change.done();
	return id;
}

int64_t Library::add_smart_playlist(const std::string& name, const std::string& rule, QueryError* error) {
	TrackQuery query;
	if (!parse_rule(rule, query, error)) return 0;
	Together change(*this);
	const int64_t id = add_playlist(name);
	db_.prepare("UPDATE playlists SET rule = ? WHERE id = ?").bind(1, rule).bind(2, id).run();
	change.done();
	return id;
}

bool Library::set_playlist_rule(int64_t id, const std::string& rule, QueryError* error) {
	TrackQuery query;
	if (!parse_rule(rule, query, error, id)) return false;
	db_.prepare("UPDATE playlists SET rule = ?, changed = ? WHERE id = ? AND rule IS NOT NULL").bind(1, rule).bind(2, now()).bind(3, id).run();
	return db_.changes() > 0;
}

bool Library::rename_playlist(int64_t id, const std::string& wanted) {
	const std::string name = one_line(wanted);
	if (name.empty()) return false;
	// Another playlist's name is not taken away from it.
	const int64_t other = find_playlist(name, true);
	if (other != 0 && other != id) return false;
	db_.prepare("UPDATE playlists SET name = ?, folded = ?, changed = ? WHERE id = ? AND found_path IS NULL").bind(1, name).bind(2, fold(name)).bind(3, now()).bind(4, id).run();
	return db_.changes() > 0;
}

void Library::remove_playlist(int64_t id) { db_.prepare("DELETE FROM playlists WHERE id = ? AND found_path IS NULL").bind(1, id).run(); }

int64_t Library::copy_playlist(int64_t id, const std::string& name) {
	PlaylistRow row;
	if (!playlist(id, row)) return 0;
	std::vector<PlaylistAddition> what;
	for (const PlaylistEntry& e : playlist_entries(id)) {
		PlaylistAddition a;
		a.track = e.in_library ? e.track.id : 0;
		a.ref = e.track.ref();
		a.title = e.track.title;
		a.artist = !e.track.artist.empty() ? e.track.artist : e.track.album_artist;
		a.album = e.track.album;
		a.seconds = e.track.seconds;
		what.push_back(std::move(a));
	}
	Together change(*this);
	const int64_t copy = add_playlist(!name.empty() ? name : row.name);
	put_into_playlist(copy, what, -1);
	change.done();
	return copy;
}

std::unordered_map<std::string, Library::FoundPlaylist> Library::found_playlists(int64_t root) {
	std::unordered_map<std::string, FoundPlaylist> out;
	Statement s = db_.prepare("SELECT found_path, id, found_mark FROM playlists WHERE found_root = ?1 UNION ALL SELECT path, 0, mark FROM passed_lists WHERE root = ?1");
	s.bind(1, root);
	while (s.step()) out[s.text(0)] = {s.integer(1), s.integer(2)};
	return out;
}

void Library::pass_over_list(int64_t root, const std::string& path, int64_t mark) {
	Together change(*this);
	db_.prepare("DELETE FROM playlists WHERE found_root = ? AND found_path = ?").bind(1, root).bind(2, path).run();
	db_.prepare("INSERT OR REPLACE INTO passed_lists (root, path, mark) VALUES (?, ?, ?)").bind(1, root).bind(2, path).bind(3, mark).run();
	change.done();
}

void Library::forget_found_list(int64_t root, const std::string& path) {
	Together change(*this);
	db_.prepare("DELETE FROM playlists WHERE found_root = ? AND found_path = ?").bind(1, root).bind(2, path).run();
	db_.prepare("DELETE FROM passed_lists WHERE root = ? AND path = ?").bind(1, root).bind(2, path).run();
	change.done();
}

int64_t Library::keep_found_playlist(int64_t root, const std::string& path, int64_t mark, const std::string& wanted, const std::vector<PlaylistAddition>& entries) {
	std::string name = one_line(wanted);
	if (name.empty()) name = "Playlist";
	Together change(*this);
	Statement there = db_.prepare("SELECT id FROM playlists WHERE found_root = ? AND found_path = ?");
	there.bind(1, root).bind(2, path);
	int64_t id = there.step() ? there.integer(0) : 0;
	there.reset();
	if (id != 0) {
		db_.prepare("UPDATE playlists SET name = ?, folded = ?, found_mark = ?, changed = ? WHERE id = ?").bind(1, name).bind(2, fold(name)).bind(3, mark).bind(4, now()).bind(5, id).run();
		db_.prepare("DELETE FROM playlist_items WHERE playlist = ?").bind(1, id).run();
	} else {
		id = next_number("playlist");
		db_.prepare("INSERT INTO playlists (id, name, folded, created, changed, found_root, found_path, found_mark) VALUES (?, ?, ?, ?, ?, ?, ?, ?)")
			.bind(1, id).bind(2, name).bind(3, fold(name)).bind(4, now()).bind(5, now()).bind(6, root).bind(7, path).bind(8, mark).run();
	}
	db_.prepare("DELETE FROM passed_lists WHERE root = ? AND path = ?").bind(1, root).bind(2, path).run();
	put_into_playlist(id, entries, -1);
	change.done();
	return id;
}

void Library::playlist_changed(int64_t id) { db_.prepare("UPDATE playlists SET changed = ? WHERE id = ?").bind(1, now()).bind(2, id).run(); }

std::vector<PlaylistRow> Library::playlists(bool totals) {
	std::vector<PlaylistRow> out;
	Statement s = db_.prepare("SELECT p.id, p.name, p.changed, COUNT(i.id), COALESCE(SUM(COALESCE(t.seconds, i.seconds)), 0), p.rule, p.found_path, r.path"
	                          " FROM playlists p LEFT JOIN playlist_items i ON i.playlist = p.id LEFT JOIN tracks t ON t.id = i.track LEFT JOIN roots r ON r.id = p.found_root"
	                          " GROUP BY p.id ORDER BY p.found_path IS NOT NULL, p.folded, p.id");
	while (s.step()) {
		PlaylistRow p;
		p.id = s.integer(0);
		p.name = s.text(1);
		p.changed = s.integer(2);
		p.entries = (int)s.integer(3);
		p.seconds = s.real(4);
		p.smart = !s.is_null(5);
		p.rule = s.text(5);
		if (!s.is_null(6)) {
			p.found = true;
			const std::string root = s.text(7);
			p.file = (root == "/" ? std::string() : root) + "/" + s.text(6);
		}
		out.push_back(std::move(p));
	}
	for (PlaylistRow& p : out)
		if (p.smart) count_smart(p, totals);
	return out;
}

// One that keeps itself holds what its rule finds now.
void Library::count_smart(PlaylistRow& p, bool totals) {
	TrackQuery query;
	QueryError error;
	p.entries = 0;
	p.seconds = 0;
	if (!parse_rule(p.rule, query, &error, p.id)) p.rule_problem = error.what;
	else if (totals) totals_where(query, p.entries, p.seconds);
}

bool Library::playlist(int64_t id, PlaylistRow& out) {
	for (PlaylistRow& p : playlists(false))
		if (p.id == id) {
			if (p.smart) count_smart(p, true);
			out = std::move(p);
			return true;
		}
	return false;
}

std::vector<PlaylistEntry> Library::playlist_entries(int64_t id) {
	std::vector<PlaylistEntry> out;
	{
		// One that keeps itself: its entries are what its rule finds at this moment.
		Statement rule = db_.prepare("SELECT rule FROM playlists WHERE id = ? AND rule IS NOT NULL");
		rule.bind(1, id);
		if (rule.step()) {
			std::vector<TrackRow> found;
			find_by_rule(rule.text(0), found, nullptr, id);
			for (TrackRow& t : found) {
				PlaylistEntry e;
				e.id = t.id;                               // each track is in such a list once
				e.in_library = true;
				e.there = true;
				e.track = std::move(t);
				out.push_back(std::move(e));
			}
			return out;
		}
	}
	Statement s = db_.prepare("SELECT id, COALESCE(track, 0), path, subtrack, area, part_from, part_to, title, artist, album, seconds FROM playlist_items WHERE playlist = ? ORDER BY position, id");
	s.bind(1, id);
	while (s.step()) {
		PlaylistEntry e;
		e.id = s.integer(0);
		e.track.id = s.integer(1);
		e.track.path = s.text(2);
		e.track.subtrack = (int)s.integer(3);
		e.track.area = (int)s.integer(4);
		e.track.from = s.real(5);
		e.track.to = s.real(6);
		e.track.title = s.text(7);
		e.track.artist = s.text(8);
		e.track.album = s.text(9);
		e.track.seconds = s.real(10);
		out.push_back(std::move(e));
	}
	// A file on another computer's share on which no library folder lies is not looked for: on
	// Windows looking signs in to that computer with the listener's name, and the list may be
	// anybody's (found in a music folder, or imported).
	std::set<std::string> shares;
	for (const Root& r : roots())
		if (const std::string host = share_host(r.path); !host.empty()) shares.insert(host);
	// Whether another song lies where an entry's was, as far as the library knows: for one whose track is gone any other that is known to
	// be there, and for one without a track one that is called something else.
	const auto taken = [&](const PlaylistEntry& e) {
		TrackRow other;
		const int64_t is = find_track(e.track.ref());
		if (is == 0 || is == e.track.id || !track(is, other) || !other.present) return false;
		if (e.track.id != 0) return true;
		FileSaid was, now;
		was.title = fold(e.track.title), was.artist = fold(e.track.artist), was.seconds = e.track.seconds;
		now.title = fold(other.title), now.artist = fold(other.artist), now.seconds = other.seconds;
		return was.another_song(now);
	};
	for (PlaylistEntry& e : out) {
		TrackRow row;
		if (e.track.id != 0 && track(e.track.id, row)) {
			e.in_library = true;
			e.there = row.present;
			if (!row.present) e.taken = taken(e);
			// (One that is gone while another lies at its place is kept elsewhere meanwhile: rearrange_files.)
			if (!row.present) row.path = std::move(e.track.path);
			e.track = std::move(row);
		} else {
			e.track.id = 0;
			std::error_code ec;
			const std::string host = share_host(e.track.path);
			e.taken = taken(e);
			e.there = !e.taken && (host.empty() || shares.count(host)) && std::filesystem::exists(e.track.path, ec);
			// A file that was never in the library has no title but its name.
			if (e.track.title.empty()) e.track.title = std::filesystem::path(e.track.path).stem().generic_string();
		}
	}
	return out;
}

bool Library::keeps_itself(int64_t playlist) {
	Statement s = db_.prepare("SELECT 1 FROM playlists WHERE id = ? AND rule IS NOT NULL");
	s.bind(1, playlist);
	return s.step();
}

bool Library::changed_by_hand(int64_t playlist) {
	Statement s = db_.prepare("SELECT 1 FROM playlists WHERE id = ? AND rule IS NULL AND found_path IS NULL");
	s.bind(1, playlist);
	return s.step();
}

// A rule decides what such a list holds, or its file, not a hand.
void Library::add_to_playlist(int64_t id, const std::vector<PlaylistAddition>& what, int at) {
	if (!what.empty() && changed_by_hand(id)) put_into_playlist(id, what, at);
}

void Library::put_into_playlist(int64_t id, const std::vector<PlaylistAddition>& what, int at) {
	if (what.empty()) return;
	Together change(*this);
	Statement count = db_.prepare("SELECT COUNT(*) FROM playlist_items WHERE playlist = ?");
	count.bind(1, id);
	count.step();
	const int entries = (int)count.integer(0);
	count.reset();
	if (at < 0 || at > entries) at = entries;
	db_.prepare("UPDATE playlist_items SET position = position + ? WHERE playlist = ? AND position >= ?").bind(1, (int64_t)what.size()).bind(2, id).bind(3, at).run();
	Statement insert = db_.prepare("INSERT INTO playlist_items (playlist, position, track, path, subtrack, area, part_from, part_to, title, artist, album, seconds)"
	                               " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
	int position = at;
	for (const PlaylistAddition& a : what) {
		// What is noted beside the track: the library's own words where it knows the track.
		PlaylistAddition noted = a;
		TrackRow row;
		if (noted.track == 0) noted.track = find_track(noted.ref);
		if (noted.track == 0) {
			// (The library knows files also while their disk is away, which reading the list did not see.)
			TrackRef reading = noted.ref;
			for (std::string& path : percent_readings(noted.ref.path)) {
				reading.path = std::move(path);
				if ((noted.track = find_track(reading)) != 0) break;
			}
		}
		if (noted.track != 0 && track(noted.track, row)) {
			noted.ref = row.ref();
			noted.title = row.title;
			noted.artist = !row.artist.empty() ? row.artist : row.album_artist;
			noted.album = row.album;
			noted.seconds = row.seconds;
		} else {
			noted.track = 0;
		}
		if (noted.ref.path.empty()) continue;
		// (SQLite takes NaN for nothing at all, which the column refuses: the whole change would fail.)
		if (!std::isfinite(noted.seconds) || noted.seconds < 0) noted.seconds = 0;
		insert.bind(1, id).bind(2, position++).bind_or_null(3, noted.track).bind(4, noted.ref.path).bind(5, noted.ref.subtrack)
			.bind(6, noted.ref.area == TrackRef::Area::Multichannel ? 1 : 0).bind(7, noted.ref.from).bind(8, noted.ref.to)
			.bind_or_null(9, noted.title).bind_or_null(10, noted.artist).bind_or_null(11, noted.album).bind(12, noted.seconds);
		insert.run();
	}
	// Entries that were passed over leave a gap behind those that follow: closed here.
	const int added = position - at;
	if (added != (int)what.size())
		db_.prepare("UPDATE playlist_items SET position = position - ? WHERE playlist = ? AND position >= ?").bind(1, (int64_t)what.size() - added).bind(2, id).bind(3, at + (int)what.size()).run();
	playlist_changed(id);
	change.done();
}

void Library::remove_from_playlist(int64_t id, int at, int count) {
	if (at < 0 || count <= 0 || !changed_by_hand(id)) return;
	Together change(*this);
	db_.prepare("DELETE FROM playlist_items WHERE playlist = ? AND position >= ? AND position < ?").bind(1, id).bind(2, at).bind(3, at + count).run();
	const int64_t gone = db_.changes();
	if (gone > 0) {
		db_.prepare("UPDATE playlist_items SET position = position - ? WHERE playlist = ? AND position >= ?").bind(1, gone).bind(2, id).bind(3, at + count).run();
		playlist_changed(id);
	}
	change.done();
}

void Library::move_in_playlist(int64_t id, int from, int to) {
	if (!changed_by_hand(id)) return;
	Together change(*this);
	Statement count = db_.prepare("SELECT COUNT(*) FROM playlist_items WHERE playlist = ?");
	count.bind(1, id);
	count.step();
	const int entries = (int)count.integer(0);
	count.reset();
	to = std::clamp(to, 0, std::max(entries - 1, 0));
	if (from >= 0 && from < entries && from != to) {
		Statement which = db_.prepare("SELECT id FROM playlist_items WHERE playlist = ? AND position = ?");
		which.bind(1, id).bind(2, from);
		if (which.step()) {
			const int64_t entry = which.integer(0);
			which.reset();
			if (from < to) db_.prepare("UPDATE playlist_items SET position = position - 1 WHERE playlist = ? AND position > ? AND position <= ?").bind(1, id).bind(2, from).bind(3, to).run();
			else db_.prepare("UPDATE playlist_items SET position = position + 1 WHERE playlist = ? AND position >= ? AND position < ?").bind(1, id).bind(2, to).bind(3, from).run();
			db_.prepare("UPDATE playlist_items SET position = ? WHERE id = ?").bind(1, to).bind(2, entry).run();
			playlist_changed(id);
		}
	}
	change.done();
}

// Entries whose track the library lost and has again (a drive that was away for long, a folder
// taken out of the library and put back) point at it again.
// Only when a track came or came back since the last time (entries the library does not hold,
// from another computer, stay unlinked for good and would be looked for at every step of a scan),
// and with no question for an entry under none of the library's folders: as find_track, with
// the folders read once and one statement. A name that was percent-encoded in a list read before its music
// was there is looked for decoded too, and is the file's own from then on.
void Library::relink_playlists() {
	if (!relink_due_) return;
	relink_due_ = false;
	struct Loose {
		int64_t id;
		int64_t root;
		std::string inside;
		int subtrack;
		int area;
		FileSaid said;                 // what it was called when its track was there, or the list said
	};
	std::vector<Root> folders = roots();
	std::vector<Loose> loose;
	Statement s = db_.prepare("SELECT id, path, subtrack, area, COALESCE(title, ''), COALESCE(artist, ''), seconds FROM playlist_items WHERE track IS NULL");
	while (s.step()) {
		const std::string text = s.text(1);
		const std::string_view path = text;
		for (const Root& root : folders) {
			const std::string_view base = root.path == "/" ? std::string_view() : std::string_view(root.path);
			if (path.size() <= base.size() + 1 || path.compare(0, base.size(), base) != 0 || path[base.size()] != '/') continue;
			loose.push_back({s.integer(0), root.id, std::string(path.substr(base.size() + 1)), (int)s.integer(2), s.integer(3) == 1 ? 1 : 0, {}});
			loose.back().said.title = fold(s.text(4));
			loose.back().said.artist = fold(s.text(5));
			loose.back().said.seconds = s.real(6);
		}
	}
	Statement find = db_.prepare("SELECT t.id, t.title, COALESCE(t.artist, ''), t.seconds FROM files f JOIN tracks t ON t.file = f.id WHERE f.root = ?1 AND f.path = ?2 AND t.subtrack = ?3 AND t.area = ?4 LIMIT 1");
	Statement link = db_.prepare("UPDATE playlist_items SET track = ? WHERE id = ? AND track IS NULL");
	Statement name = db_.prepare("UPDATE playlist_items SET path = (SELECT (CASE WHEN r.path = '/' THEN '' ELSE r.path END) || '/' || ?2 FROM roots r WHERE r.id = ?3) WHERE id = ?1");
	for (const Loose& l : loose) {
		const auto known = [&](const std::string& inside) {
			find.bind(1, l.root).bind(2, inside).bind(3, (int64_t)l.subtrack).bind(4, (int64_t)l.area);
			int64_t track = find.step() ? find.integer(0) : 0;
			// (Another song has the name since: the entry's own may come back.)
			FileSaid is;
			if (track != 0) is.title = fold(find.text(1)), is.artist = fold(find.text(2)), is.seconds = find.real(3);
			if (track != 0 && l.said.another_song(is)) track = 0;
			find.reset();
			return track;
		};
		int64_t track = known(l.inside);
		if (track == 0)
			for (const std::string& inside : percent_readings(l.inside))
				if ((track = known(inside)) != 0) {
					name.bind(1, l.id).bind(2, inside).bind(3, l.root).run();
					break;
				}
		if (track != 0) link.bind(1, track).bind(2, l.id).run();
	}
}

}  // namespace arietta
