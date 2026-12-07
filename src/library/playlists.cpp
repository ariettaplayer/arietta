// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The playlists of the library (see library.h).
#include <algorithm>
#include <filesystem>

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

int64_t Library::find_playlist(const std::string& name) {
	Statement s = db_.prepare("SELECT id FROM playlists WHERE folded = ? ORDER BY id LIMIT 1");
	s.bind(1, fold(one_line(name)));
	return s.step() ? s.integer(0) : 0;
}

int64_t Library::add_playlist(const std::string& wanted) {
	begin();
	std::string base = one_line(wanted);
	if (base.empty()) base = "Playlist";
	std::string name = base;
	for (int n = 2; find_playlist(name) != 0; ++n) name = base + " " + std::to_string(n);
	db_.prepare("INSERT INTO playlists (name, folded, created, changed) VALUES (?, ?, ?, ?)").bind(1, name).bind(2, fold(name)).bind(3, now()).bind(4, now()).run();
	const int64_t id = db_.last_id();
	commit();
	return id;
}

int64_t Library::add_smart_playlist(const std::string& name, const std::string& rule, QueryError* error) {
	TrackQuery query;
	if (!parse_query(rule, now(), query, error)) return 0;
	begin();
	const int64_t id = add_playlist(name);
	db_.prepare("UPDATE playlists SET rule = ? WHERE id = ?").bind(1, rule).bind(2, id).run();
	commit();
	return id;
}

bool Library::set_playlist_rule(int64_t id, const std::string& rule, QueryError* error) {
	TrackQuery query;
	if (!parse_query(rule, now(), query, error)) return false;
	db_.prepare("UPDATE playlists SET rule = ?, changed = ? WHERE id = ? AND rule IS NOT NULL").bind(1, rule).bind(2, now()).bind(3, id).run();
	return db_.changes() > 0;
}

void Library::rename_playlist(int64_t id, const std::string& wanted) {
	const std::string name = one_line(wanted);
	if (name.empty()) return;
	// Another playlist's name is not taken away from it.
	const int64_t other = find_playlist(name);
	if (other != 0 && other != id) return;
	db_.prepare("UPDATE playlists SET name = ?, folded = ?, changed = ? WHERE id = ?").bind(1, name).bind(2, fold(name)).bind(3, now()).bind(4, id).run();
}

void Library::remove_playlist(int64_t id) { db_.prepare("DELETE FROM playlists WHERE id = ?").bind(1, id).run(); }

void Library::playlist_changed(int64_t id) { db_.prepare("UPDATE playlists SET changed = ? WHERE id = ?").bind(1, now()).bind(2, id).run(); }

std::vector<PlaylistRow> Library::playlists() {
	std::vector<PlaylistRow> out;
	Statement s = db_.prepare("SELECT p.id, p.name, p.changed, COUNT(i.id), COALESCE(SUM(COALESCE(t.seconds, i.seconds)), 0), p.rule"
	                          " FROM playlists p LEFT JOIN playlist_items i ON i.playlist = p.id LEFT JOIN tracks t ON t.id = i.track GROUP BY p.id ORDER BY p.folded, p.id");
	while (s.step()) {
		PlaylistRow p;
		p.id = s.integer(0);
		p.name = s.text(1);
		p.changed = s.integer(2);
		p.entries = (int)s.integer(3);
		p.seconds = s.real(4);
		p.smart = !s.is_null(5);
		p.rule = s.text(5);
		out.push_back(std::move(p));
	}
	// One that keeps itself holds what its rule finds now.
	for (PlaylistRow& p : out) {
		if (!p.smart) continue;
		TrackQuery query;
		QueryError error;
		p.entries = 0;
		p.seconds = 0;
		if (!parse_query(p.rule, now(), query, &error)) {
			p.rule_problem = error.what;
			continue;
		}
		totals_where(query, p.entries, p.seconds);
	}
	return out;
}

bool Library::playlist(int64_t id, PlaylistRow& out) {
	for (PlaylistRow& p : playlists())
		if (p.id == id) {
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
			find_by_rule(rule.text(0), found);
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
	for (PlaylistEntry& e : out) {
		TrackRow row;
		if (e.track.id != 0 && track(e.track.id, row)) {
			e.in_library = true;
			e.there = row.present;
			e.track = std::move(row);
		} else {
			e.track.id = 0;
			std::error_code ec;
			e.there = std::filesystem::exists(e.track.path, ec);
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

void Library::add_to_playlist(int64_t id, const std::vector<PlaylistAddition>& what, int at) {
	if (what.empty() || keeps_itself(id)) return;        // a rule decides what such a list holds, not a hand
	begin();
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
	commit();
}

void Library::remove_from_playlist(int64_t id, int at, int count) {
	if (at < 0 || count <= 0 || keeps_itself(id)) return;
	begin();
	db_.prepare("DELETE FROM playlist_items WHERE playlist = ? AND position >= ? AND position < ?").bind(1, id).bind(2, at).bind(3, at + count).run();
	const int64_t gone = db_.changes();
	if (gone > 0) {
		db_.prepare("UPDATE playlist_items SET position = position - ? WHERE playlist = ? AND position >= ?").bind(1, gone).bind(2, id).bind(3, at + count).run();
		playlist_changed(id);
	}
	commit();
}

void Library::move_in_playlist(int64_t id, int from, int to) {
	if (keeps_itself(id)) return;
	begin();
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
	commit();
}

// Entries whose track the library lost and has again (a drive that was away for long, a folder
// taken out of the library and put back) point at it again.
void Library::relink_playlists() {
	struct Loose {
		int64_t id;
		TrackRef ref;
	};
	std::vector<Loose> loose;
	Statement s = db_.prepare("SELECT id, path, subtrack, area FROM playlist_items WHERE track IS NULL");
	while (s.step()) {
		Loose l;
		l.id = s.integer(0);
		l.ref.path = s.text(1);
		l.ref.subtrack = (int)s.integer(2);
		l.ref.area = s.integer(3) == 1 ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		loose.push_back(std::move(l));
	}
	Statement link = db_.prepare("UPDATE playlist_items SET track = ? WHERE id = ?");
	for (const Loose& l : loose)
		if (const int64_t track = find_track(l.ref); track != 0) link.bind(1, track).bind(2, l.id).run();
}

}  // namespace arietta
