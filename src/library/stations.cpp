// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The stations of internet radio kept in the library (see library.h).
#include <algorithm>

#include "library/library.h"

namespace arietta {

namespace {

std::string one_line(std::string text) {
	for (char& c : text)
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	while (!text.empty() && text.front() == ' ') text.erase(text.begin());
	while (!text.empty() && text.back() == ' ') text.pop_back();
	return text;
}

StationRow station_of(const Statement& s) {
	StationRow r;
	r.id = s.integer(0);
	r.name = s.text(1);
	r.url = s.text(2);
	r.homepage = s.text(3);
	r.genre = s.text(4);
	r.country = s.text(5);
	r.source = s.text(6);
	r.added = s.integer(7);
	r.last_played = s.is_null(8) ? 0 : s.integer(8);
	r.plays = (int)s.integer(9);
	return r;
}

constexpr const char* kStationSelect = "SELECT id, name, url, homepage, genre, country, source, added, last_played, play_count FROM stations";

}  // namespace

int64_t Library::find_station(const std::string& url) {
	Statement s = db_.prepare("SELECT id FROM stations WHERE url = ? ORDER BY id LIMIT 1");
	s.bind(1, url);
	return s.step() ? s.integer(0) : 0;
}

int64_t Library::add_station(const StationRow& station) {
	const std::string url = one_line(station.url);
	if (url.empty()) return 0;
	if (const int64_t there = find_station(url)) return there;
	Together change(*this);
	Statement last = db_.prepare("SELECT COALESCE(MAX(position), 0) FROM stations");
	const int64_t position = last.step() ? last.integer(0) + 1 : 1;
	std::string name = one_line(station.name);
	if (name.empty()) name = url;
	db_.prepare("INSERT INTO stations (name, url, homepage, genre, country, source, added, position) VALUES (?, ?, ?, ?, ?, ?, ?, ?)")
	    .bind(1, name)
	    .bind(2, url)
	    .bind(3, one_line(station.homepage))
	    .bind(4, one_line(station.genre))
	    .bind(5, one_line(station.country))
	    .bind(6, station.source)
	    .bind(7, now())
	    .bind(8, position)
	    .run();
	const int64_t id = db_.last_id();
	change.done();
	return id;
}

std::vector<StationRow> Library::stations() {
	Statement s = db_.prepare((std::string(kStationSelect) + " ORDER BY position, id").c_str());
	std::vector<StationRow> out;
	while (s.step()) out.push_back(station_of(s));
	return out;
}

bool Library::station(int64_t id, StationRow& out) {
	Statement s = db_.prepare((std::string(kStationSelect) + " WHERE id = ?").c_str());
	s.bind(1, id);
	if (!s.step()) return false;
	out = station_of(s);
	return true;
}

void Library::rename_station(int64_t id, const std::string& name) {
	const std::string n = one_line(name);
	if (n.empty()) return;
	db_.prepare("UPDATE stations SET name = ? WHERE id = ?").bind(1, n).bind(2, id).run();
}

void Library::remove_station(int64_t id) { db_.prepare("DELETE FROM stations WHERE id = ?").bind(1, id).run(); }

void Library::move_station(int64_t id, int to) {
	std::vector<StationRow> all = stations();
	const auto at = std::find_if(all.begin(), all.end(), [&](const StationRow& r) { return r.id == id; });
	if (at == all.end()) return;
	const StationRow moving = *at;
	all.erase(at);
	to = std::clamp(to, 0, (int)all.size());
	all.insert(all.begin() + to, moving);
	Together change(*this);
	for (size_t i = 0; i < all.size(); ++i) db_.prepare("UPDATE stations SET position = ? WHERE id = ?").bind(1, (int64_t)i + 1).bind(2, all[i].id).run();
	change.done();
}

void Library::station_heard(const std::string& url) {
	db_.prepare("UPDATE stations SET play_count = play_count + 1, last_played = ? WHERE url = ?").bind(1, now()).bind(2, url).run();
}

}  // namespace arietta
