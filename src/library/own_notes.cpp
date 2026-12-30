// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The listener's own notes on tracks and albums (see library.h), and what of an addition to a
// playlist is in it already.
#include <set>
#include <tuple>

#include "library/library.h"

namespace arietta {

namespace {

constexpr int kAboutTrack = 0, kAboutAlbum = 1;

// Nothing but blanks is no note.
bool blank(const std::string& text) { return text.find_first_not_of(" \t\r\n") == std::string::npos; }

}  // namespace

std::string Library::track_note(int64_t track) {
	Statement s = db_.prepare("SELECT text FROM notes WHERE track = ? AND about = ?");
	s.bind(1, track).bind(2, (int64_t)kAboutTrack);
	return s.step() ? s.text(0) : std::string();
}

void Library::set_track_note(int64_t track, const std::string& text) {
	if (blank(text)) {
		db_.prepare("DELETE FROM notes WHERE track = ? AND about = ?").bind(1, track).bind(2, (int64_t)kAboutTrack).run();
		return;
	}
	db_.prepare("INSERT INTO notes (track, about, text, changed) SELECT id, ?, ?, ? FROM tracks WHERE id = ?"
	            " ON CONFLICT (track, about) DO UPDATE SET text = excluded.text, changed = excluded.changed")
		.bind(1, (int64_t)kAboutTrack).bind(2, text).bind(3, now()).bind(4, track).run();
}

std::string Library::album_note(int64_t album) {
	// The one most of its tracks carry: a track that was filed under another album brings that one's along.
	Statement s = db_.prepare("SELECT n.text FROM notes n JOIN tracks t ON t.id = n.track WHERE t.album = ? AND n.about = ?"
	                          " GROUP BY n.text ORDER BY count(*) DESC, max(n.changed) DESC LIMIT 1");
	s.bind(1, album).bind(2, (int64_t)kAboutAlbum);
	return s.step() ? s.text(0) : std::string();
}

void Library::set_album_note(int64_t album, const std::string& text) {
	Together change(*this);
	db_.prepare("DELETE FROM notes WHERE about = ? AND track IN (SELECT id FROM tracks WHERE album = ?)").bind(1, (int64_t)kAboutAlbum).bind(2, album).run();
	if (!blank(text))
		db_.prepare("INSERT INTO notes (track, about, text, changed) SELECT id, ?, ?, ? FROM tracks WHERE album = ?")
			.bind(1, (int64_t)kAboutAlbum).bind(2, text).bind(3, now()).bind(4, album).run();
	change.done();
}

std::vector<bool> Library::in_playlist_already(int64_t id, const std::vector<PlaylistAddition>& what) {
	std::set<int64_t> tracks;
	std::set<std::tuple<std::string, int64_t, int64_t, double, double>> files;
	Statement s = db_.prepare("SELECT track, path, subtrack, area, part_from, part_to FROM playlist_items WHERE playlist = ?");
	s.bind(1, id);
	while (s.step()) {
		if (!s.is_null(0)) tracks.insert(s.integer(0));
		files.emplace(s.text(1), s.integer(2), s.integer(3), s.real(4), s.real(5));
	}
	std::vector<bool> there;
	there.reserve(what.size());
	for (const PlaylistAddition& a : what) {
		const int64_t track = a.track != 0 ? a.track : (a.ref.path.empty() ? 0 : find_track(a.ref));
		if (track != 0) {
			there.push_back(tracks.count(track) > 0);
			continue;
		}
		const TrackRef& r = a.ref;
		there.push_back(!r.path.empty() && files.count({r.path, (int64_t)r.subtrack, r.area == TrackRef::Area::Multichannel ? 1 : 0, r.from, r.to}) > 0);
	}
	return there;
}

}  // namespace arietta
