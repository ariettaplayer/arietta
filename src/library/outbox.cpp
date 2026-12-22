// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What waits to be sent to a service on the network (see library.h).
#include "library/library.h"

namespace arietta {

void Library::post_later(const std::string& service, int64_t at, const std::string& body) {
	db_.prepare("INSERT INTO outbox (service, at, body) VALUES (?, ?, ?)").bind(1, service).bind(2, at).bind(3, body).run();
}

std::vector<Library::Outgoing> Library::outgoing(const std::string& service, size_t most) {
	std::vector<Outgoing> out;
	Statement s = db_.prepare("SELECT id, at, body FROM outbox WHERE service = ? ORDER BY id LIMIT ?");
	s.bind(1, service).bind(2, (int64_t)most);
	while (s.step()) out.push_back({s.integer(0), s.integer(1), s.text(2)});
	return out;
}

void Library::sent(const std::vector<int64_t>& ids) {
	if (ids.empty()) return;
	Together change(*this);
	Statement s = db_.prepare("DELETE FROM outbox WHERE id = ?");
	for (const int64_t id : ids) {
		s.bind(1, id).run();
		s.reset();
	}
	change.done();
}

int64_t Library::waiting(const std::string& service) {
	Statement s = db_.prepare("SELECT COUNT(*) FROM outbox WHERE service = ?");
	s.bind(1, service);
	return s.step() ? s.integer(0) : 0;
}

void Library::forget_outgoing(const std::string& service, int64_t until) {
	db_.prepare("DELETE FROM outbox WHERE service = ? AND at <= ?").bind(1, service).bind(2, until).run();
}

bool Library::track_ids(int64_t track, TrackIds& out) {
	Statement s = db_.prepare(
		"SELECT mb_recording_id, mb_track_id, mb_album_id, mb_release_group_id, isrc, album_artist, disc, track FROM tracks WHERE id = ?");
	s.bind(1, track);
	if (!s.step()) return false;
	out = {};
	out.recording = s.text(0);
	out.release_track = s.text(1);
	out.release = s.text(2);
	out.release_group = s.text(3);
	out.isrc = s.text(4);
	out.album_artist = s.text(5);
	out.disc = (int)s.integer(6);
	out.track = (int)s.integer(7);
	return true;
}

}  // namespace arietta
