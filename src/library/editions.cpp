// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Editions of one album grouped by the listener, and the booklets beside an album's music (see library.h).
#include "library/library.h"

#include <algorithm>
#include <map>
#include <set>

namespace arietta {

namespace {

// The family an album's tracks are in; 0: none.
int64_t family_of(Db& db, int64_t album) {
	Statement s = db.prepare("SELECT COALESCE(MIN(e.family), 0) FROM editions e JOIN tracks t ON t.id = e.track WHERE t.album = ?");
	s.bind(1, album);
	return s.step() ? s.integer(0) : 0;
}

std::string lower(std::string text) {
	for (char& c : text)
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return text;
}

// "a/b" is in "a" (and in itself); "" holds everything.
bool within(const std::string& folder, const std::string& in) {
	return in.empty() || folder == in || (folder.size() > in.size() && folder.compare(0, in.size(), in) == 0 && folder[in.size()] == '/');
}

}  // namespace

void Library::group_editions(int64_t album, int64_t with) {
	if (album == with || album <= 0 || with <= 0) return;
	Together change(*this);
	const int64_t a = family_of(db_, album), w = family_of(db_, with);
	int64_t family = a ? a : w;
	if (!family) {
		Statement next = db_.prepare("SELECT COALESCE(MAX(family), 0) + 1 FROM editions");
		next.step();
		family = next.integer(0);
	}
	if (a && w && a != w) {
		// Two families become one, which has one edition preferred at most: the one of the family
		// the listener began from, where it has one (each kept its own until 2026-12-17).
		Statement chosen = db_.prepare("SELECT 1 FROM editions WHERE family = ? AND preferred = 1 LIMIT 1");
		chosen.bind(1, a);
		if (chosen.step()) db_.prepare("UPDATE editions SET preferred = 0 WHERE family = ?").bind(1, w).run();
		db_.prepare("UPDATE editions SET family = ? WHERE family = ?").bind(1, family).bind(2, w).run();
	}
	// Every track of both, those that are away for now too: they are the album when they come back.
	Statement add = db_.prepare("INSERT INTO editions (track, family) SELECT id, ?1 FROM tracks WHERE album IN (?2, ?3)"
	                            " ON CONFLICT (track) DO UPDATE SET family = ?1");
	add.bind(1, family).bind(2, album).bind(3, with).run();
	change.done();
}

void Library::ungroup_edition(int64_t album) {
	const int64_t family = family_of(db_, album);
	if (!family) return;
	Together change(*this);
	db_.prepare("DELETE FROM editions WHERE track IN (SELECT id FROM tracks WHERE album = ?)").bind(1, album).run();
	// A family of one album is no family.
	Statement left = db_.prepare("SELECT COUNT(DISTINCT t.album) FROM editions e JOIN tracks t ON t.id = e.track WHERE e.family = ? AND t.album IS NOT NULL");
	left.bind(1, family);
	if (left.step() && left.integer(0) < 2) db_.prepare("DELETE FROM editions WHERE family = ?").bind(1, family).run();
	change.done();
}

void Library::prefer_edition(int64_t album) {
	const int64_t family = family_of(db_, album);
	if (!family) return;
	Together change(*this);
	db_.prepare("UPDATE editions SET preferred = 0 WHERE family = ?").bind(1, family).run();
	db_.prepare("UPDATE editions SET preferred = 1 WHERE track IN (SELECT id FROM tracks WHERE album = ?)").bind(1, album).run();
	change.done();
}

std::unordered_map<int64_t, Library::EditionOf> Library::editions() {
	std::unordered_map<int64_t, EditionOf> out;
	// Start with grouped tracks. Otherwise SQLite can walk the entire album
	// index to avoid sorting, even when no editions have been grouped.
	Statement s = db_.prepare("SELECT t.album, MIN(e.family), MAX(e.preferred) FROM editions e CROSS JOIN tracks t ON t.id = e.track"
	                          " WHERE t.album IS NOT NULL AND t.present = 1 GROUP BY t.album");
	std::map<int64_t, int> albums;
	while (s.step()) {
		EditionOf& e = out[s.integer(0)];
		e.family = s.integer(1);
		e.preferred = s.integer(2) != 0;
		++albums[e.family];
	}
	for (auto& [album, e] : out) e.albums = albums[e.family];
	// A family whose other albums are all away for now is, for the time being, no family.
	std::erase_if(out, [](const auto& entry) { return entry.second.albums < 2; });
	return out;
}

std::vector<AlbumRow> Library::editions_of(int64_t album) {
	const auto all = editions();
	const auto it = all.find(album);
	std::vector<AlbumRow> out;
	if (it == all.end()) return out;
	for (const auto& [other, e] : all) {
		AlbumRow row;
		if (other != album && e.family == it->second.family && this->album(other, row)) out.push_back(std::move(row));
	}
	std::sort(out.begin(), out.end(), [](const AlbumRow& a, const AlbumRow& b) {
		const int ya = a.year ? a.year : 1 << 30, yb = b.year ? b.year : 1 << 30;   // those without a year last
		return ya != yb ? ya < yb : a.id < b.id;
	});
	return out;
}

std::vector<AlbumRow> Library::release_group_editions(int64_t album) {
	Statement s = db_.prepare("SELECT DISTINCT o.album FROM tracks t JOIN tracks o ON o.mb_release_group_id = t.mb_release_group_id"
	                          " WHERE t.album = ? AND COALESCE(t.mb_release_group_id, '') <> '' AND o.album IS NOT NULL AND o.album <> t.album AND o.present = 1");
	s.bind(1, album);
	std::vector<int64_t> found;
	while (s.step()) found.push_back(s.integer(0));
	const auto all = editions();
	const auto mine = all.find(album);
	std::vector<AlbumRow> out;
	for (const int64_t other : found) {
		const auto theirs = all.find(other);
		if (mine != all.end() && theirs != all.end() && theirs->second.family == mine->second.family) continue;
		AlbumRow row;
		if (this->album(other, row)) out.push_back(std::move(row));
	}
	std::sort(out.begin(), out.end(), [](const AlbumRow& a, const AlbumRow& b) { return a.year != b.year ? a.year < b.year : a.id < b.id; });
	return out;
}

void Library::set_folder_documents(int64_t root, const std::vector<FolderImage>& documents) {
	Together change(*this);
	db_.prepare("DELETE FROM folder_documents WHERE root = ?").bind(1, root).run();
	Statement add = db_.prepare("INSERT INTO folder_documents (root, folder, name, size, mtime) VALUES (?, ?, ?, ?, ?)");
	for (const FolderImage& d : documents) {
		add.bind(1, root).bind(2, d.folder).bind(3, d.name).bind(4, d.size).bind(5, d.mtime).run();
		add.reset();
	}
	change.done();
}

std::vector<std::string> Library::booklets_of(int64_t album) {
	// The folders of its tracks, by library folder.
	std::map<int64_t, std::pair<std::string, std::set<std::string>>> roots;
	Statement s = db_.prepare("SELECT DISTINCT f.root, r.path, f.path FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root WHERE t.album = ? AND t.present = 1");
	s.bind(1, album);
	while (s.step()) {
		const std::string path = s.text(2);
		const size_t slash = path.rfind('/');
		auto& [base, folders] = roots[s.integer(0)];
		base = s.text(1);
		folders.insert(slash == std::string::npos ? std::string() : path.substr(0, slash));
	}
	std::vector<std::pair<std::string, std::string>> found;   // sort key, whole path
	for (const auto& [root, entry] : roots) {
		const auto& [base, folders] = entry;
		// The folder above all of its tracks; at the top of a library folder, only its own folders.
		std::string common = *folders.begin();
		for (const std::string& f : folders)
			while (!within(f, common)) {
				const size_t slash = common.rfind('/');
				common = slash == std::string::npos ? std::string() : common.substr(0, slash);
			}
		Statement docs = db_.prepare("SELECT folder, name FROM folder_documents WHERE root = ?");
		docs.bind(1, root);
		std::map<std::string, bool> others;   // a folder below, and whether another album's music lies in it
		while (docs.step()) {
			const std::string folder = docs.text(0), name = docs.text(1);
			bool take = folders.count(folder) > 0;
			if (!take && !common.empty() && within(folder, common)) {
				auto it = others.find(folder);
				if (it == others.end()) {
					Statement other = db_.prepare("SELECT 1 FROM files f JOIN tracks t ON t.file = f.id WHERE f.root = ?1 AND t.present = 1 AND t.album <> ?2"
					                              " AND substr(f.path, 1, length(?3) + 1) = ?3 || '/' LIMIT 1");
					other.bind(1, root).bind(2, album).bind(3, folder);
					it = others.emplace(folder, other.step()).first;
				}
				take = !it->second;
			}
			if (!take) continue;
			const std::string whole = (base == "/" ? std::string() : base) + "/" + (folder.empty() ? name : folder + "/" + name);
			found.emplace_back((lower(name).find("booklet") != std::string::npos ? "0" : "1") + lower(folder + "/" + name), whole);
		}
	}
	std::sort(found.begin(), found.end());
	std::vector<std::string> out;
	for (size_t i = 0; i < found.size() && i < 20; ++i) out.push_back(found[i].second);
	return out;
}

}  // namespace arietta
