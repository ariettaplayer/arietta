// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Taking in what another player knows: its record (player_import.h) matched to the library's
// tracks by path, then ratings, counts, the last play and playlists.
#include <algorithm>
#include <unordered_map>

#include "library/library.h"
#include "library/player_import.h"
#include "library/text.h"

namespace arietta {

namespace {

std::vector<std::string_view> parts_of(std::string_view path) {
	std::vector<std::string_view> parts;
	size_t from = 0;
	while (from <= path.size()) {
		const size_t slash = std::min(path.find('/', from), path.size());
		if (slash > from) parts.push_back(path.substr(from, slash - from));
		from = slash + 1;
	}
	return parts;
}

// Each part folded by itself ("/" is a sign to fold(), which makes it a space): capitals and
// accents aside, so that a record from a computer whose disk takes "a" and "A" for the same
// letter, or that writes accents as two signs (macOS), still fits. The ending stays a word of
// its own: "01 Song.flac" is "01 song flac", never the same as "01 song mp3".
std::string folded_path(std::string_view path) {
	std::string out;
	for (const std::string_view part : parts_of(path)) {
		if (!out.empty()) out += '/';
		out += fold(part);
	}
	return out;
}

// The last `n` parts of a path joined with "/".
std::string tail(const std::vector<std::string_view>& parts, size_t n) {
	std::string out;
	for (size_t i = parts.size() - n; i < parts.size(); ++i) {
		if (!out.empty()) out += '/';
		out += parts[i];
	}
	return out;
}

constexpr size_t kLongestTail = 3;     // "Artist/Album/01 Song.flac"
constexpr size_t kShortestTail = 2;    // "Album/01 Song.flac": a file's name alone says too little

struct KnownTrack {
	int64_t id = 0;
	std::string title;                 // folded
	std::string artist;                // folded
	int rating = 0;
	int64_t plays = 0, skips = 0, last_played = 0;
};

// Every file of the library, found by its path in the three ways above.
class Shelves {
public:
	explicit Shelves(Db& db) {
		Statement s = db.prepare("SELECT f.id, r.path, f.path, t.id, t.title, COALESCE(t.rating, 0), t.play_count, t.skip_count, COALESCE(t.last_played, 0), t.artist"
		                         " FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root WHERE t.aside = 0 OR f.problem IS NOT NULL ORDER BY f.id, t.id");
		int64_t last_file = 0;
		while (s.step()) {
			const int64_t file = s.integer(0);
			if (file != last_file) {
				last_file = file;
				std::string root = s.text(1);
				if (!root.empty() && root.back() == '/') root.pop_back();
				const std::string path = root + "/" + s.text(2);
				exact_[path] = file;
				note(folded_[folded_path(path)], file);
				const std::string folded = folded_path(s.text(2));
				const std::vector<std::string_view> parts = parts_of(folded);
				for (size_t n = kShortestTail; n <= kLongestTail && n <= parts.size(); ++n) note(tails_[tail(parts, n)], file);
			}
			KnownTrack t;
			t.id = s.integer(3);
			t.title = fold(s.text(4));
			t.rating = (int)s.integer(5);
			t.plays = s.integer(6);
			t.skips = s.integer(7);
			t.last_played = s.integer(8);
			t.artist = fold(s.text(9));
			tracks_[file].push_back(std::move(t));
		}
	}

	// The file the path names; 0 if none, -1 if more than one fit. `by_tail`: found by the end of
	// its path only (a record from another computer, or of a file the library does not hold).
	int64_t file(const std::string& path, bool* by_tail = nullptr) const {
		if (by_tail) *by_tail = false;
		if (const auto it = exact_.find(path); it != exact_.end()) return it->second;
		const std::string folded = folded_path(path);
		if (const auto it = folded_.find(folded); it != folded_.end()) return it->second;
		const std::vector<std::string_view> parts = parts_of(folded);
		for (size_t n = std::min(kLongestTail, parts.size()); n >= kShortestTail; --n)
			if (const auto it = tails_.find(tail(parts, n)); it != tails_.end()) {
				if (by_tail) *by_tail = true;
				return it->second;
			}
		return 0;
	}

	std::vector<KnownTrack>& tracks(int64_t file) { return tracks_[file]; }

private:
	static void note(int64_t& slot, int64_t file) { slot = slot == 0 || slot == file ? file : -1; }
	std::unordered_map<std::string, int64_t> exact_, folded_, tails_;
	std::unordered_map<int64_t, std::vector<KnownTrack>> tracks_;
};

// Whether a track found by the end of its path is the song the record names: "Greatest Hits/01
// Intro.mp3" of an album the library does not hold is not the library's song of that folder and
// name, if the record calls it something else. What the record leaves empty says nothing.
bool same_song(const KnownTrack& known, const ImportedTrack& t) {
	return (t.title.empty() || fold(t.title) == known.title) && (t.artist.empty() || known.artist.empty() || fold(t.artist) == known.artist);
}

// The track of a file that the entry means: its only one, or the one of the same title.
KnownTrack* track_of(std::vector<KnownTrack>& tracks, const std::string& title) {
	if (tracks.size() == 1) return &tracks[0];
	if (title.empty()) return nullptr;
	const std::string folded = fold(title);
	KnownTrack* found = nullptr;
	for (KnownTrack& t : tracks)
		if (t.title == folded) {
			if (found) return nullptr;
			found = &t;
		}
	return found;
}

}  // namespace

ImportReport Library::import_player(const PlayerRecord& record, bool write) {
	ImportReport report;
	report.player = record.name;
	report.tracks = (int)record.tracks.size();
	report.left_out = record.left_out;
	Shelves shelves(db_);

	struct Change {
		const KnownTrack* known = nullptr;
		int64_t track = 0;
		int rating = 0;                    // to give; 0: none
		int64_t plays = 0, skips = 0;      // to add
		int64_t last_played = 0;           // to set; 0: as it is
		int64_t noted_plays = 0, noted_skips = 0;
	};
	std::vector<Change> changes;
	std::unordered_map<int64_t, size_t> changed;   // track to its place in `changes`
	Statement noted = db_.prepare("SELECT plays, skips FROM imported WHERE source = ? AND track = ?");

	for (const ImportedTrack& t : record.tracks) {
		bool by_tail = false;
		const int64_t file = shelves.file(t.path, &by_tail);
		if (file == 0 || file == -1) {
			if (file == -1) ++report.unclear;
			else ++report.unmatched;
			if (report.unmatched_examples.size() < 5) report.unmatched_examples.push_back(t.path);
			continue;
		}
		KnownTrack* known = track_of(shelves.tracks(file), t.title);
		if (!known || (by_tail && !same_song(*known, t))) {
			++report.unclear;
			if (known && report.unmatched_examples.size() < 5) report.unmatched_examples.push_back(t.path);
			continue;
		}
		++report.matched;
		// A record may name one track twice (a file in two folders of its collection, a song
		// that was added again): what it says is added up, ratings the highest.
		const auto [at, fresh] = changed.try_emplace(known->id, changes.size());
		if (fresh) {
			Change c;
			c.known = known;
			c.track = known->id;
			noted.bind(1, record.kind).bind(2, known->id);
			if (noted.step()) {
				c.noted_plays = noted.integer(0);
				c.noted_skips = noted.integer(1);
			}
			noted.reset();
			changes.push_back(c);
		}
		Change& c = changes[at->second];
		c.rating = std::max(c.rating, t.rating);
		c.plays += t.plays;
		c.skips += t.skips;
		c.last_played = std::max(c.last_played, t.last_played);
	}

	// What that comes to, against what the library has.
	for (Change& c : changes) {
		const KnownTrack& k = *c.known;
		const int64_t total_plays = c.plays, total_skips = c.skips;
		c.plays = std::max<int64_t>(0, total_plays - c.noted_plays);
		c.skips = std::max<int64_t>(0, total_skips - c.noted_skips);
		c.noted_plays = std::max(total_plays, c.noted_plays);
		c.noted_skips = std::max(total_skips, c.noted_skips);
		if (c.rating > 0 && k.rating > 0) {
			if (c.rating != k.rating) ++report.ratings_kept;
			c.rating = 0;
		}
		if (c.rating > 0) ++report.ratings;
		if (c.last_played <= k.last_played) c.last_played = 0;
		if (c.last_played > 0) ++report.last_played;
		report.plays += c.plays;
		report.skips += c.skips;
	}

	// Playlists: made where the library has none of the name, of the entries it holds.
	struct NewList {
		std::string name;
		std::vector<PlaylistAddition> entries;
	};
	std::vector<NewList> lists;
	for (const ImportedPlaylist& p : record.playlists) {
		if (find_playlist(p.name, true) != 0 || std::any_of(lists.begin(), lists.end(), [&](const NewList& l) { return fold(l.name) == fold(p.name); })) {
			report.playlists_there.push_back(p.name);
			continue;
		}
		NewList list;
		list.name = p.name;
		for (const ImportedTrack& e : p.entries) {
			bool by_tail = false;
			const int64_t file = shelves.file(e.path, &by_tail);
			KnownTrack* known = file > 0 ? track_of(shelves.tracks(file), e.title) : nullptr;
			if (!known || (by_tail && !same_song(*known, e))) {
				++report.entries_left_out;
				continue;
			}
			PlaylistAddition a;
			a.track = known->id;
			list.entries.push_back(std::move(a));
		}
		report.playlists.emplace_back(list.name, (int)list.entries.size());
		lists.push_back(std::move(list));
	}

	if (!write) return report;
	Together change(*this);
	Statement rate = db_.prepare("UPDATE tracks SET rating = ? WHERE id = ? AND rating IS NULL");
	Statement counts = db_.prepare("UPDATE tracks SET play_count = play_count + ?, skip_count = skip_count + ? WHERE id = ?");
	Statement last = db_.prepare("UPDATE tracks SET last_played = ? WHERE id = ? AND (last_played IS NULL OR last_played < ?)");
	Statement note = db_.prepare("INSERT INTO imported (source, track, plays, skips) VALUES (?, ?, ?, ?)"
	                             " ON CONFLICT (source, track) DO UPDATE SET plays = excluded.plays, skips = excluded.skips");
	for (const Change& c : changes) {
		if (c.rating > 0) rate.bind(1, (int64_t)std::min(c.rating, 10)).bind(2, c.track).run();
		if (c.plays > 0 || c.skips > 0) counts.bind(1, c.plays).bind(2, c.skips).bind(3, c.track).run();
		if (c.last_played > 0) last.bind(1, c.last_played).bind(2, c.track).bind(3, c.last_played).run();
		if (c.noted_plays > 0 || c.noted_skips > 0) note.bind(1, record.kind).bind(2, c.track).bind(3, c.noted_plays).bind(4, c.noted_skips).run();
	}
	for (const NewList& l : lists) {
		const int64_t id = add_playlist(l.name);
		add_to_playlist(id, l.entries);
	}
	change.done();
	return report;
}

}  // namespace arietta
