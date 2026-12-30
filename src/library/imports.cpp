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
	Library::FileSaid said;            // title and artist, folded
	int rating = 0;
	int64_t plays = 0, skips = 0, last_played = 0;
};

// Every file of the library, found by its path in three ways: as it is, folded, and by its end.
class Shelves {
public:
	explicit Shelves(Db& db) {
		Statement s = db.prepare("SELECT f.id, r.path, f.path, t.id, t.title, COALESCE(t.rating, 0), t.play_count, t.skip_count, COALESCE(t.last_played, 0), t.artist, f.missing_since IS NOT NULL"
		                         " FROM tracks t JOIN files f ON f.id = t.file JOIN roots r ON r.id = f.root WHERE t.aside = 0 OR f.problem IS NOT NULL ORDER BY f.id, t.id");
		int64_t last_file = 0;
		while (s.step()) {
			const int64_t file = s.integer(0);
			if (file != last_file) {
				last_file = file;
				std::string root = s.text(1);
				if (!root.empty() && root.back() == '/') root.pop_back();
				// (What is gone counts where nothing that is there fits: an album that was moved is not two.)
				Shelf& shelf = s.integer(10) != 0 ? gone_ : there_;
				const std::string inside = Library::place_before(s.text(2)), path = root + "/" + inside;
				shelf.exact[path].push_back(file);
				std::string all = folded_path(path);
				shelf.folded[all].push_back(file);
				paths_[file] = std::move(all);
				const std::string folded = folded_path(inside);
				const std::vector<std::string_view> parts = parts_of(folded);
				for (size_t n = kShortestTail; n <= kLongestTail && n <= parts.size(); ++n) shelf.tails[tail(parts, n)].push_back(file);
			}
			KnownTrack t;
			t.id = s.integer(3);
			t.said.title = fold(s.text(4));
			t.rating = (int)s.integer(5);
			t.plays = s.integer(6);
			t.skips = s.integer(7);
			t.last_played = s.integer(8);
			t.said.artist = fold(s.text(9));
			tracks_[file].push_back(std::move(t));
		}
	}

	// (At the very path first one that is called the same, though it is gone: another song may lie there now.)
	// The track an entry of the record means; null if none, and then whether there were some that could be it (`unclear`). The very path counts
	// before one that is spelt alike, and that before one that ends alike (a record from another computer); each among what is there, and then
	// among what is gone (an album that was moved is not two). One the record calls something else is passed over at each step.
	KnownTrack* find(const ImportedTrack& t, bool& unclear) {
		unclear = false;
		const std::string folded = folded_path(t.path);
		const std::vector<std::string_view> parts = parts_of(folded);
		std::vector<std::pair<Way, std::string>> ways = {{Way::Named, t.path}, {Way::Exact, t.path}, {Way::Folded, folded}};
		for (size_t n = std::min(kLongestTail, parts.size()); n >= kShortestTail; --n) ways.emplace_back(Way::Tail, tail(parts, n));
		for (const auto& [way, key] : ways)
			for (const Shelf* shelf : {&there_, &gone_}) {
				const auto& by = way == Way::Named || way == Way::Exact ? shelf->exact : way == Way::Folded ? shelf->folded : shelf->tails;
				const auto at = by.find(key);
				if (at == by.end()) continue;
				KnownTrack* found = nullptr;
				int fit = 0;
				for (const int64_t file : at->second)
					if (KnownTrack* known = track_of(tracks_[file], t.title); known && may_be(way, file, *known, t)) found = known, ++fit;
				if (fit == 1) return found;
				unclear = true;
				if (fit > 1) return nullptr;
			}
		return nullptr;
	}

private:
	enum class Way { Named, Exact, Folded, Tail };
	// The track of a file that an entry means: its only one, or the one of the same title.
	static KnownTrack* track_of(std::vector<KnownTrack>& tracks, const std::string& title) {
		if (tracks.size() == 1) return &tracks[0];
		if (title.empty()) return nullptr;
		const std::string folded = fold(title);
		KnownTrack* found = nullptr;
		for (KnownTrack& t : tracks)
			if (t.said.title == folded) {
				if (found) return nullptr;
				found = &t;
			}
		return found;
	}
	bool may_be(Way way, int64_t file, const KnownTrack& known, const ImportedTrack& t) const {
		Library::FileSaid title, artist, its_title, its_artist;
		title.title = fold(t.title), its_title.title = known.said.title;
		artist.artist = fold(t.artist), its_artist.artist = known.said.artist;
		const bool other_title = title.called_otherwise(its_title), other_artist = artist.called_otherwise(its_artist);
		// (Names put right since are no other song at the very same path; both of them others are.)
		if (way == Way::Exact) return !(other_title && other_artist);
		if (way == Way::Named || way == Way::Folded) return !other_title && !other_artist;
		// "Greatest Hits/01 Intro.mp3" of an album the library does not hold is not the library's song of that folder and name, if the record calls
		// it something else. What the record leaves empty says nothing. (One that names neither title nor artist goes by its whole path.)
		if (t.title.empty() && t.artist.empty()) return one_ends_the_other(file, t.path);
		return (t.title.empty() || title.title == known.said.title) && (t.artist.empty() || known.said.artist.empty() || artist.artist == known.said.artist);
	}
	// Whether one of the two whole paths is the end of the other, as a path inside a player's own folder
	// is. "Greatest Hits/01 Track.mp3" is the end of many bands' files.
	bool one_ends_the_other(int64_t file, const std::string& path) const {
		const auto known = paths_.find(file);
		if (known == paths_.end()) return false;
		const std::string a = "/" + known->second, b = "/" + folded_path(path);
		return a.size() >= b.size() ? a.ends_with(b) : b.ends_with(a);
	}

	struct Shelf {
		std::unordered_map<std::string, std::vector<int64_t>> exact, folded, tails;
	};
	Shelf there_, gone_;
	std::unordered_map<int64_t, std::string> paths_;      // folded
	std::unordered_map<int64_t, std::vector<KnownTrack>> tracks_;
};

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
		bool unclear = false;
		const KnownTrack* const known = shelves.find(t, unclear);
		if (!known) {
			++(unclear ? report.unclear : report.unmatched);
			if (report.unmatched_examples.size() < 5) report.unmatched_examples.push_back(t.path);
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
	// Its lists may name their songs by their files alone, and what those are called is beside them.
	std::unordered_map<std::string, const ImportedTrack*> named;
	for (const ImportedTrack& t : record.tracks)
		if (!t.title.empty() || !t.artist.empty()) named.emplace(t.path, &t);
	for (const ImportedPlaylist& p : record.playlists) {
		if (find_playlist(p.name, true) != 0 || std::any_of(lists.begin(), lists.end(), [&](const NewList& l) { return fold_keeping_signs(l.name) == fold_keeping_signs(p.name); })) {
			report.playlists_there.push_back(p.name);
			continue;
		}
		NewList list;
		list.name = p.name;
		for (const ImportedTrack& entry : p.entries) {
			const auto same = entry.title.empty() && entry.artist.empty() ? named.find(entry.path) : named.end();
			const ImportedTrack& e = same == named.end() ? entry : *same->second;
			bool unclear = false;
			const KnownTrack* const known = shelves.find(e, unclear);
			if (!known) {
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
